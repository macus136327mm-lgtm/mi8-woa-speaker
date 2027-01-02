/*
 * One-shot, READ-ONLY dump of TLMM pin registers. Runs only when the DWORD
 * "BitBang" is 1 in the service key; it is cleared before any register access.
 * Addresses: 0x03400000 + tile (NORTH 0x500000, SOUTH 0x900000) + pin * 0x1000.
 */
static VOID PinDump(void)
{
    static const struct { ULONG Phys; PCWSTR Cfg, Io; } pins[] = {
        { 0x0394C000, L"P76cfg", L"P76io" },    /* amp reset: known good */
        { 0x03921000, L"P33cfg", L"P33io" },    /* a second, working I2C */
        { 0x03922000, L"P34cfg", L"P34io" },
        { 0x03D29000, L"P41cfg", L"P41io" },
        { 0x03D2A000, L"P42cfg", L"P42io" },
        { 0x03D55000, L"P85cfg", L"P85io" },    /* amp SDA */
        { 0x03D56000, L"P86cfg", L"P86io" },    /* amp SCL */
    };
    ULONG i;

    for (i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
        PHYSICAL_ADDRESS pa;
        PUCHAR regs;

        pa.QuadPart = pins[i].Phys;
        regs = MmMapIoSpaceEx(pa, 0x1000, PAGE_READONLY | PAGE_NOCACHE);
        if (!regs)
            continue;
        Diag(pins[i].Cfg, READ_REGISTER_ULONG((PULONG)regs));
        Diag(pins[i].Io, READ_REGISTER_ULONG((PULONG)(regs + 4)));
        DiagFlush();
        MmUnmapIoSpace(regs, 0x1000);
    }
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
