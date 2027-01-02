/*
 * TAS2557 mono smart amplifier, Xiaomi Mi 8 (dipper). EXPERIMENTAL.
 * Register data is read at run time from tas2557_seq.bin (see tools/).
 * Start/stop notifications come from AudFilter through CsAudioCallbackAPI
 * (protocol from sunflower2333/mix2s_tas2559_2560_win, MIT).
 */
#include <ntddk.h>
#include <wdf.h>
#include <gpio.h>
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>

#define LOG(...) DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "tas2557: " __VA_ARGS__)
#define SEQ_PATH L"\\SystemRoot\\System32\\drivers\\tas2557_seq.bin"
#define SEQ_MAX (256 * 1024)
#define TAG '7SAT'

enum { SEQ_INIT, SEQ_START, SEQ_STOP, SEQ_COUNT };

typedef struct {
    UINT32 argSz;
    UINT32 endpointType;    /* 0 DSP, 1 speaker */
    UINT32 endpointRequest; /* 0 register, 1 start, 2 stop */
    UINT8  pad[16];
} CSAUDIO_ARG;

typedef struct {
    LARGE_INTEGER I2cId, GpioId;
    BOOLEAN HaveI2c, HaveGpio, Ready;
    WDFIOTARGET I2c, Gpio;
    WDFWAITLOCK Lock;
    WDFWORKITEM Work;
    volatile LONG Request;
    PCALLBACK_OBJECT Callback;
    PVOID Registration;
    PUCHAR Data;
    PUCHAR Seq[SEQ_COUNT];
    UCHAR Book, Page;
    LARGE_INTEGER LastStart;
    ULONG DiagOffset, DiagReg;  /* operation being played */
} CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(CTX, GetCtx)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(WDFDEVICE, GetWorkDevice)

/* Readable with: reg query HKLM\SYSTEM\CurrentControlSet\Services\tas2557amp */
static VOID Diag(PCWSTR name, ULONG value)
{
    RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"tas2557amp", name, REG_DWORD,
                          &value, sizeof(value));
}

static VOID DiagFlush(void)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(
        L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\tas2557amp");
    OBJECT_ATTRIBUTES oa;
    HANDLE key;

    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&key, KEY_READ, &oa))) {
        ZwFlushKey(key);
        ZwClose(key);
    }
}

static VOID SleepMs(ULONG ms)
{
    LARGE_INTEGER t;
    t.QuadPart = -10000LL * ms;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}

static NTSTATUS Open(WDFDEVICE dev, LARGE_INTEGER id, WDFIOTARGET *target)
{
    DECLARE_UNICODE_STRING_SIZE(path, RESOURCE_HUB_PATH_SIZE);
    WDF_IO_TARGET_OPEN_PARAMS p;
    NTSTATUS status;

    RESOURCE_HUB_CREATE_PATH_FROM_ID(&path, id.LowPart, id.HighPart);
    status = WdfIoTargetCreate(dev, WDF_NO_OBJECT_ATTRIBUTES, target);
    if (!NT_SUCCESS(status))
        return status;
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&p, &path, GENERIC_READ | GENERIC_WRITE);
    p.CreateDisposition = FILE_OPEN;
    return WdfIoTargetOpen(*target, &p);
}

static NTSTATUS I2cWrite(CTX *c, PUCHAR buf, ULONG len)
{
    WDF_MEMORY_DESCRIPTOR in;
    WDF_REQUEST_SEND_OPTIONS opt;

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&in, buf, len);
    WDF_REQUEST_SEND_OPTIONS_INIT(&opt, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    opt.Timeout = WDF_REL_TIMEOUT_IN_SEC(3);
    return WdfIoTargetSendWriteSynchronously(c->I2c, NULL, &in, NULL, &opt, NULL);
}

static NTSTATUS I2cRead(CTX *c, UCHAR reg, PUCHAR value)
{
    WDF_MEMORY_DESCRIPTOR out;
    WDF_REQUEST_SEND_OPTIONS opt;
    NTSTATUS status = I2cWrite(c, &reg, 1);

    if (!NT_SUCCESS(status))
        return status;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&out, value, 1);
    WDF_REQUEST_SEND_OPTIONS_INIT(&opt, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    opt.Timeout = WDF_REL_TIMEOUT_IN_SEC(3);
    return WdfIoTargetSendReadSynchronously(c->I2c, NULL, &out, NULL, &opt, NULL);
}

/* One register read, recording its status and how long it took. */
static VOID Probe(CTX *c, PCWSTR statusName, PCWSTR msName, PCWSTR idName)
{
    UCHAR id = 0;
    ULONGLONG start = KeQueryInterruptTime();
    NTSTATUS status = I2cRead(c, 3, &id);   /* revision register, current page */

    Diag(msName, (ULONG)((KeQueryInterruptTime() - start) / 10000));
    Diag(statusName, (ULONG)status);
    Diag(idName, id);
}

static NTSTATUS WriteReg(CTX *c, UCHAR reg, UCHAR value)
{
    UCHAR b[2] = { reg, value };
    return I2cWrite(c, b, 2);
}

/* Books are selected through register 0x7f of page 0, pages through register 0. */
static NTSTATUS Select(CTX *c, UCHAR book, UCHAR page)
{
    NTSTATUS status = STATUS_SUCCESS;

    if (book != c->Book) {
        status = WriteReg(c, 0, 0);
        if (NT_SUCCESS(status))
            status = WriteReg(c, 0x7f, book);
        if (!NT_SUCCESS(status))
            return status;
        c->Book = book;
        c->Page = 0;
    }
    if (page != c->Page) {
        status = WriteReg(c, 0, page);
        if (NT_SUCCESS(status))
            c->Page = page;
    }
    return status;
}

/* The stream was bounds-checked by Validate() when it was loaded. */
static NTSTATUS Play(CTX *c, const UCHAR *p)
{
    NTSTATUS status = STATUS_SUCCESS;
    UCHAR buf[256], v = 0;
    const UCHAR *begin = p;

    while (*p && NT_SUCCESS(status)) {
        c->DiagOffset = (ULONG)(p - begin);
        if (*p == 1)
            c->DiagReg = (p[2] << 16) | (p[3] << 8) | p[4];
        else if (*p == 3)
            c->DiagReg = (p[1] << 16) | (p[2] << 8) | p[3];
        switch (*p) {
        case 1:
            status = Select(c, p[2], p[3]);
            buf[0] = p[4];
            RtlCopyMemory(buf + 1, p + 5, p[1]);
            if (NT_SUCCESS(status))
                status = I2cWrite(c, buf, 1 + p[1]);
            if (p[2] == 0 && p[3] == 0 && p[4] == 1) {  /* software reset */
                c->Book = c->Page = 0;
            }
            p += 5 + p[1];
            break;
        case 2:
            SleepMs((p[1] << 8) | p[2]);
            p += 3;
            break;
        default: /* 3 */
            status = Select(c, p[1], p[2]);
            if (NT_SUCCESS(status))
                status = I2cRead(c, p[3], &v);
            if (NT_SUCCESS(status))
                status = WriteReg(c, p[3], (UCHAR)((v & ~p[4]) | (p[5] & p[4])));
            p += 6;
            break;
        }
    }
    return status;
}

static BOOLEAN Validate(CTX *c, ULONG size)
{
    ULONG i = 0, n;

    for (n = 0; n < SEQ_COUNT; n++) {
        c->Seq[n] = c->Data + i;
        for (;;) {
            if (i >= size)
                return FALSE;
            if (c->Data[i] == 0)
                break;
            if (c->Data[i] == 1 && i + 5 < size && c->Data[i + 1] &&
                c->Data[i + 4] + c->Data[i + 1] <= 128)
                i += 5 + c->Data[i + 1];
            else if (c->Data[i] == 2)
                i += 3;
            else if (c->Data[i] == 3)
                i += 6;
            else
                return FALSE;
        }
        i++;
    }
    return i == size;
}

static NTSTATUS LoadSequences(CTX *c)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(SEQ_PATH);
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    FILE_STANDARD_INFORMATION info;
    HANDLE h;
    NTSTATUS status;
    ULONG size;

    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    status = ZwCreateFile(&h, GENERIC_READ, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(status))
        return status;
    status = ZwQueryInformationFile(h, &io, &info, sizeof(info), FileStandardInformation);
    if (NT_SUCCESS(status) && (info.EndOfFile.QuadPart <= 0 || info.EndOfFile.QuadPart > SEQ_MAX))
        status = STATUS_FILE_INVALID;
    if (NT_SUCCESS(status)) {
        size = info.EndOfFile.LowPart;
        c->Data = ExAllocatePool2(POOL_FLAG_PAGED, size, TAG);
        if (!c->Data)
            status = STATUS_INSUFFICIENT_RESOURCES;
        else
            status = ZwReadFile(h, NULL, NULL, NULL, &io, c->Data, size, NULL, NULL);
        if (NT_SUCCESS(status) && (io.Information != size || !Validate(c, size)))
            status = STATUS_FILE_INVALID;
    }
    ZwClose(h);
    return status;
}

static NTSTATUS SetReset(CTX *c, UCHAR level)
{
    WDF_MEMORY_DESCRIPTOR in, out;

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&in, &level, 1);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&out, &level, 1);
    return WdfIoTargetSendIoctlSynchronously(c->Gpio, NULL, IOCTL_GPIO_WRITE_PINS,
                                             &in, &out, NULL, NULL);
}

static EVT_WDF_WORKITEM OnWork;
static VOID OnWork(WDFWORKITEM work)
{
    CTX *c = GetCtx(*GetWorkDevice(work));
    LONG request = InterlockedExchange(&c->Request, 0);
    LARGE_INTEGER now;
    NTSTATUS status;

    WdfWaitLockAcquire(c->Lock, NULL);
    if (c->Ready && request == 1) {
        KeQuerySystemTime(&now);
        /* The filter reports "start" on many audio requests: limit the rate. */
        if (now.QuadPart - c->LastStart.QuadPart > 5000000LL) {
            status = Play(c, c->Seq[SEQ_START]);
            c->LastStart = now;
            if (!NT_SUCCESS(status))
                LOG("start failed 0x%x\n", status);
        }
    } else if (c->Ready && request == 2) {
        Play(c, c->Seq[SEQ_STOP]);
        c->LastStart.QuadPart = 0;
    }
    WdfWaitLockRelease(c->Lock);
}

static CALLBACK_FUNCTION OnAudio;
static VOID OnAudio(PVOID context, PVOID argument1, PVOID argument2)
{
    CTX *c = context;
    CSAUDIO_ARG *a = argument1;

    UNREFERENCED_PARAMETER(argument2);
    if (a && a->argSz >= 12 && a->endpointType == 1 &&
        (a->endpointRequest == 1 || a->endpointRequest == 2)) {
        InterlockedExchange(&c->Request, (LONG)a->endpointRequest);
        WdfWorkItemEnqueue(c->Work);
    }
}

static EVT_WDF_DEVICE_PREPARE_HARDWARE OnPrepare;
static NTSTATUS OnPrepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST res)
{
    CTX *c = GetCtx(dev);
    ULONG i;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(raw);
    for (i = 0; i < WdfCmResourceListGetCount(res); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(res, i);
        if (d->Type != CmResourceTypeConnection)
            continue;
        if (d->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
            d->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C) {
            c->I2cId.LowPart = d->u.Connection.IdLowPart;
            c->I2cId.HighPart = d->u.Connection.IdHighPart;
            c->HaveI2c = TRUE;
        } else if (d->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_GPIO &&
                   d->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_GPIO_IO) {
            c->GpioId.LowPart = d->u.Connection.IdLowPart;
            c->GpioId.HighPart = d->u.Connection.IdHighPart;
            c->HaveGpio = TRUE;
        }
    }
    if (!c->HaveI2c || !c->HaveGpio)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    status = LoadSequences(c);
    if (!NT_SUCCESS(status)) {
        LOG("cannot load sequences 0x%x\n", status);
        return status;
    }
    status = Open(dev, c->I2cId, &c->I2c);
    if (NT_SUCCESS(status))
        status = Open(dev, c->GpioId, &c->Gpio);
    return status;
}

static EVT_WDF_DEVICE_RELEASE_HARDWARE OnRelease;
static NTSTATUS OnRelease(WDFDEVICE dev, WDFCMRESLIST res)
{
    CTX *c = GetCtx(dev);

    UNREFERENCED_PARAMETER(res);
    if (c->I2c) {
        WdfObjectDelete(c->I2c);
        c->I2c = NULL;
    }
    if (c->Gpio) {
        WdfObjectDelete(c->Gpio);
        c->Gpio = NULL;
    }
    if (c->Data) {
        ExFreePoolWithTag(c->Data, TAG);
        c->Data = NULL;
    }
    return STATUS_SUCCESS;
}

#include "bitbang.h"

static EVT_WDF_DEVICE_D0_ENTRY OnD0Entry;
static NTSTATUS OnD0Entry(WDFDEVICE dev, WDF_POWER_DEVICE_STATE previous)
{
    CTX *c = GetCtx(dev);
    NTSTATUS status;

    UNREFERENCED_PARAMETER(previous);
    WdfWaitLockAcquire(c->Lock, NULL);
    Diag(L"Step", 1);               /* driving reset low */
    status = SetReset(c, 0);
    SleepMs(5);
    if (NT_SUCCESS(status))         /* chip held in reset: a healthy bus NACKs at once */
        Probe(c, L"LowStatus", L"LowMs", L"LowId");
    if (NT_SUCCESS(status)) {
        Diag(L"Step", 2);           /* releasing reset */
        status = SetReset(c, 1);
    }
    SleepMs(20);
    c->Book = c->Page = 0xff;
    Diag(L"ResetStatus", (ULONG)status);
    if (NT_SUCCESS(status) && BbArmed()) {
        UCHAR id = 0;
        Diag(L"Step", 10);
        Diag(L"CtlStatus", (ULONG)I2cRead(c, 3, &id));  /* let the controller try first */
        PinDump();
        Diag(L"Step", 11);
        status = STATUS_DEVICE_NOT_READY;               /* diagnostic run only */
    } else if (NT_SUCCESS(status)) {
        Diag(L"Step", 3);           /* reading with the chip out of reset */
        Probe(c, L"ProbeStatus", L"ProbeMs", L"ProbeId");
        Diag(L"Step", 4);           /* init sequence */
        status = Play(c, c->Seq[SEQ_INIT]);
        Diag(L"InitStatus", (ULONG)status);
        Diag(L"InitOffset", c->DiagOffset);
        Diag(L"InitReg", c->DiagReg);
    }
    c->Ready = NT_SUCCESS(status);
    c->LastStart.QuadPart = 0;
    WdfWaitLockRelease(c->Lock);
    LOG("init 0x%x\n", status);
    return status;
}

static EVT_WDF_DEVICE_D0_EXIT OnD0Exit;
static NTSTATUS OnD0Exit(WDFDEVICE dev, WDF_POWER_DEVICE_STATE target)
{
    CTX *c = GetCtx(dev);

    UNREFERENCED_PARAMETER(target);
    WdfWaitLockAcquire(c->Lock, NULL);
    if (c->Ready) {
        Play(c, c->Seq[SEQ_STOP]);
        SetReset(c, 0);
        c->Ready = FALSE;
    }
    WdfWaitLockRelease(c->Lock);
    return STATUS_SUCCESS;
}

static EVT_WDF_OBJECT_CONTEXT_CLEANUP OnCleanup;
static VOID OnCleanup(WDFOBJECT object)
{
    CTX *c = GetCtx(object);

    if (c->Registration) {
        ExUnregisterCallback(c->Registration);
        c->Registration = NULL;
    }
    if (c->Callback) {
        ObDereferenceObject(c->Callback);
        c->Callback = NULL;
    }
}

static EVT_WDF_DRIVER_DEVICE_ADD OnAdd;
static NTSTATUS OnAdd(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\CallBack\\CsAudioCallbackAPI");
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_WORKITEM_CONFIG work;
    OBJECT_ATTRIBUTES oa;
    WDFDEVICE dev;
    CTX *c;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(driver);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = OnPrepare;
    pnp.EvtDeviceReleaseHardware = OnRelease;
    pnp.EvtDeviceD0Entry = OnD0Entry;
    pnp.EvtDeviceD0Exit = OnD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, CTX);
    attr.EvtCleanupCallback = OnCleanup;
    status = WdfDeviceCreate(&init, &attr, &dev);
    if (!NT_SUCCESS(status))
        return status;
    c = GetCtx(dev);

    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = dev;
    status = WdfWaitLockCreate(&attr, &c->Lock);
    if (!NT_SUCCESS(status))
        return status;

    WDF_WORKITEM_CONFIG_INIT(&work, OnWork);
    work.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, WDFDEVICE);
    attr.ParentObject = dev;
    status = WdfWorkItemCreate(&work, &attr, &c->Work);
    if (!NT_SUCCESS(status))
        return status;
    *GetWorkDevice(c->Work) = dev;

    InitializeObjectAttributes(&oa, &name,
        OBJ_KERNEL_HANDLE | OBJ_OPENIF | OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    status = ExCreateCallback(&c->Callback, &oa, TRUE, TRUE);
    if (!NT_SUCCESS(status))
        return status;
    c->Registration = ExRegisterCallback(c->Callback, OnAudio, c);
    return c->Registration ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG config;

    WDF_DRIVER_CONFIG_INIT(&config, OnAdd);
    return WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
