/*
 * One-shot diagnostic: talk to the amp by driving GPIO85 (SDA) and GPIO86 (SCL)
 * directly, bypassing the Qualcomm I2C controller. Runs only when the DWORD
 * "BitBang" is 1 in the service key; it is cleared before any register access.
 */
#define TLMM_SDA_PHYS 0x03D55000    /* 0x03400000 + SOUTH 0x900000 + 85 * 0x1000 */
#define BB_SPAN 0x2000              /* GPIO86 is the next page */
#define BB_SDA 0
#define BB_SCL 1

static PUCHAR BbRegs;
static ULONG BbCfg[2];

static PULONG BbCtl(int pin) { return (PULONG)(BbRegs + pin * 0x1000); }
static PULONG BbIo(int pin) { return (PULONG)(BbRegs + pin * 0x1000 + 4); }
static ULONG BbLevel(int pin) { return READ_REGISTER_ULONG(BbIo(pin)) & 1; }

/* Open drain: output value stays 0, output enable pulls low or releases. */
static VOID BbSet(int pin, int high)
{
    WRITE_REGISTER_ULONG(BbCtl(pin), high ? BbCfg[pin] : BbCfg[pin] | (1u << 9));
    if (high && pin == BB_SCL) {    /* allow clock stretching, bounded */
        int i;
        for (i = 0; i < 200 && !BbLevel(BB_SCL); i++)
            KeStallExecutionProcessor(5);
    }
    KeStallExecutionProcessor(5);
}

static VOID BbStart(void)
{
    BbSet(BB_SDA, 1); BbSet(BB_SCL, 1); BbSet(BB_SDA, 0); BbSet(BB_SCL, 0);
}

static VOID BbStop(void)
{
    BbSet(BB_SDA, 0); BbSet(BB_SCL, 1); BbSet(BB_SDA, 1);
}

static BOOLEAN BbSend(UCHAR b)      /* TRUE if acknowledged */
{
    int i;
    ULONG nack;

    for (i = 7; i >= 0; i--) {
        BbSet(BB_SDA, (b >> i) & 1);
        BbSet(BB_SCL, 1);
        BbSet(BB_SCL, 0);
    }
    BbSet(BB_SDA, 1);
    BbSet(BB_SCL, 1);
    nack = BbLevel(BB_SDA);
    BbSet(BB_SCL, 0);
    return !nack;
}

static UCHAR BbReceive(void)        /* one byte, followed by NACK */
{
    int i;
    UCHAR b = 0;

    BbSet(BB_SDA, 1);
    for (i = 0; i < 8; i++) {
        BbSet(BB_SCL, 1);
        b = (UCHAR)((b << 1) | BbLevel(BB_SDA));
        BbSet(BB_SCL, 0);
    }
    BbSet(BB_SCL, 1);
    BbSet(BB_SCL, 0);
    return b;
}

static BOOLEAN BbWriteReg(UCHAR addr, UCHAR reg, UCHAR value)
{
    BOOLEAN ok;

    BbStart();
    ok = BbSend((UCHAR)(addr << 1)) && BbSend(reg) && BbSend(value);
    BbStop();
    return ok;
}

static BOOLEAN BbReadReg(UCHAR addr, UCHAR reg, PUCHAR value)
{
    BOOLEAN ok;

    BbStart();
    ok = BbSend((UCHAR)(addr << 1)) && BbSend(reg);
    if (ok) {
        BbStart();
        ok = BbSend((UCHAR)((addr << 1) | 1));
    }
    if (ok)
        *value = BbReceive();
    BbStop();
    return ok;
}

static VOID BbRun(void)
{
    PHYSICAL_ADDRESS pa;
    ULONG orig[2], found = 0, first = 0;
    UCHAR addr, id = 0;
    int pin;

    pa.QuadPart = TLMM_SDA_PHYS;
    BbRegs = MmMapIoSpaceEx(pa, BB_SPAN, PAGE_READWRITE | PAGE_NOCACHE);
    if (!BbRegs) {
        Diag(L"BbMapFailed", 1);
        return;
    }
    /* State left by the Qualcomm stack, read only. */
    orig[BB_SDA] = READ_REGISTER_ULONG(BbCtl(BB_SDA));
    orig[BB_SCL] = READ_REGISTER_ULONG(BbCtl(BB_SCL));
    Diag(L"Cfg85", orig[BB_SDA]);
    Diag(L"Cfg86", orig[BB_SCL]);
    Diag(L"Io85", READ_REGISTER_ULONG(BbIo(BB_SDA)));
    Diag(L"Io86", READ_REGISTER_ULONG(BbIo(BB_SCL)));
    DiagFlush();

    for (pin = 0; pin < 2; pin++) {
        /* GPIO function, pull up, 8 mA, output value 0, output disabled */
        BbCfg[pin] = (orig[pin] & ~0x3FFu) | 3u | (3u << 6);
        WRITE_REGISTER_ULONG(BbIo(pin), 0);
        WRITE_REGISTER_ULONG(BbCtl(pin), BbCfg[pin]);
    }
    SleepMs(1);
    Diag(L"IdleSda", BbLevel(BB_SDA));
    Diag(L"IdleScl", BbLevel(BB_SCL));

    for (addr = 0x08; addr < 0x78 && BbLevel(BB_SDA) && BbLevel(BB_SCL); addr++) {
        BOOLEAN ack;
        BbStart();
        ack = BbSend((UCHAR)(addr << 1));
        BbStop();
        if (ack && !found++)
            first = addr;
    }
    Diag(L"ScanCount", found);
    Diag(L"ScanFirst", first);

    Diag(L"BbWriteAck", BbWriteReg(0x4C, 0, 0) && BbWriteReg(0x4C, 0x7f, 0));
    Diag(L"BbReadAck", BbReadReg(0x4C, 3, &id));
    Diag(L"BbId", id);

    for (pin = 0; pin < 2; pin++)
        WRITE_REGISTER_ULONG(BbCtl(pin), orig[pin]);
    MmUnmapIoSpace(BbRegs, BB_SPAN);
    DiagFlush();
}

/* Reads the one-shot flag and clears it on disk before returning. */
static BOOLEAN BbArmed(void)
{
    DECLARE_CONST_UNICODE_STRING(path,
        L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\tas2557amp");
    DECLARE_CONST_UNICODE_STRING(name, L"BitBang");
    WDFKEY key;
    ULONG value = 0;

    if (!NT_SUCCESS(WdfRegistryOpenKey(NULL, &path, KEY_ALL_ACCESS,
                                       WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return FALSE;
    if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &value)))
        value = 0;
    if (value == 1 &&
        (!NT_SUCCESS(WdfRegistryAssignULong(key, &name, 0)) ||
         !NT_SUCCESS(ZwFlushKey(WdfRegistryWdmGetHandle(key)))))
        value = 0;
    WdfRegistryClose(key);
    return value == 1;
}
