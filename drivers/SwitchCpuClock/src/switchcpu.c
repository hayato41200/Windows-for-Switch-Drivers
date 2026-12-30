/*
 * Nintendo Switch CPU clock control, KMDF.
 *
 * ACPI device CPUC (ACPI\SWOA0701):
 *   Memory32Fixed 0x60006000: CAR. Only CCLK_BURST_POLICY (0x020), PLLX_BASE
 *     (0x0E0) and PLLX_MISC (0x0E4) are touched.
 *   I2cSerialBus 0x1B on I2C5: MAX77621 VDD_CPU (VOUT 0x00, VOUT_DVC 0x01;
 *     606.25 mV + 6.25 mV x code, bit 7 = enable).
 *   I2cSerialBus 0x4C on I2C1: TMP451 (0x00 board, 0x01 SoC), thermal guard.
 * UEFI R365+ boots the CPU at PLLX 38.4 / 2 x 53 = 1017.6 MHz, 1025 mV.
 *
 * A clock change follows UEFI R365: voltage up first; CCLK parked on CLK_M
 * (never PLLP: PLLP_OUT_CPU is gated after a cold boot); PLLX re-locked with
 * the new N; CCLK back on PLLX; voltage down last. Only the fixed profile
 * table below can be selected (speedo ID 3, Linux CVB table ODN + 40 mV for
 * open-loop PLLX, never above 1227 mV).
 *
 * Thermal guard (1 s): SoC >= 80 C, or 3 failed sensor reads, drops to the
 * default profile; below 70 C the requested profile comes back.
 * User interface: \\.\SwitchCpu, see switchcpu_ioctl.h.
 *
 * v4: while the display is off (GUID_CONSOLE_DISPLAY_STATE 0: screen timeout,
 * power button, modern standby) the CPU runs at the lowest profile (614.4 MHz,
 * 893 mV): at idle that saves about 0.7 W (measured 2026-11-26). The profile
 * the user chose comes back when the display is on or dimmed again. Registry
 * Parameters\ScreenOffLowPower = 0 turns this off (read at start).
 *
 * v5: automatic mode (IOCTL_SWCPU_SET_AUTO), a load-based governor. Every
 * 100 ms the per-CPU idle time (SystemProcessorPerformanceInformation) gives
 * the load of the busiest core (all four share PLLX). Two samples in a row
 * >= 85 %: straight to the cap. Otherwise proportional: up to the lowest
 * profile that would run the last two samples at <= 70 %; down (once 5
 * samples, 0.5 s, were taken at the current clock) to the lowest profile that
 * would run their average at <= 60 %. (1.0.0.5 stepped down one profile after
 * 5 samples in a row below 30 %, which one small spike kept resetting: 4-6 s
 * to come down from 1420.8 MHz on hardware.) It runs between profile 0 and the
 * cap the user chose; the thermal guard lowers the cap to the default profile,
 * and with the display off profile 0 is held as before. Only the table
 * profiles and the same safe switch sequence are used; a change costs a few
 * ms (one or two MAX77621 writes with 2 ms settle, PLLX relock ~100s of us).
 * While automatic, per-change registry traces are replaced by a summary every
 * 10 s.
 *
 * v7: the automatic mode also looks at the battery (swcpu-power.inc): plugged in
 * but running down, or nearly empty, lowers the cap. The values come from the
 * trace of switchbattery (LastPowerState, LastAvgCurrentMa, LastCapacity, every
 * 10 s; TimerRuns counts up last). No new values for 60 s: no limit. A profile
 * chosen by hand is not touched. Parameters\PowerGuard = 0 turns this off,
 * PowerGuardPct (80) = no limit for a weak charger above this charge; both are
 * read at start and when the automatic mode is set.
 */
#include <ntddk.h>
#include <ntstrsafe.h>
#include <wdf.h>
#include <spb.h>
#include "switchcpu_ioctl.h"

#define CAR_CCLK_BURST_POLICY 0x020
#define CAR_PLLX_BASE         0x0E0
#define CAR_PLLX_MISC         0x0E4
#define PLLX_ENABLE           (1u << 30)
#define PLLX_BYPASS           (1u << 31)
#define PLLX_LOCK             (1u << 27)
#define PLLX_LOCK_ENABLE      (1u << 18)
#define PLLX_DIV_MASK         (0xFFu | (0xFFu << 8) | (0x1Fu << 20))
#define PLLX_M                2u
#define OSC_KHZ               38400u
#define CCLK_ON_PLLX          0x20008888u
#define CCLK_ON_CLKM          0x20000000u
#define MAX77621_VOUT         0x00
#define MAX77621_VOUT_DVC     0x01
#define MAX77621_ENABLE       0x80u
#define MAX77621_MIN_UV       606250u
#define MAX77621_STEP_UV      6250u
#define VDD_CPU_MAX_MV        1227u
#define TMP451_LOCAL          0x00
#define TMP451_REMOTE         0x01
#define GUARD_MS              1000
#define THROTTLE_C            80
#define RESUME_C              70
#define DEFAULT_PROFILE       1
#define SCREEN_OFF_PROFILE    0
#define AUTO_TICK_MS          100
#define AUTO_JUMP_PCT         85     /* busiest core, two samples in a row at or above: to the cap */
#define AUTO_UP_TARGET_PCT    70     /* up: lowest profile that runs the load at or below this */
#define AUTO_DOWN_TARGET_PCT  60     /* down: the same, lower target = hysteresis */
#define AUTO_WINDOW           5      /* samples at the current clock before going down (0.5 s) */
#define AUTO_RETRY_MS         1000   /* after a failed change */
#define AUTO_TRACE_MS         10000
#define AUTO_MAX_CPUS         8
#define POWER_STALE_RUNS      60     /* guard runs (1 s) without a new battery reading */
#define POWER_GUARD_PCT       80

/* SystemProcessorPerformanceInformation (class 8), one entry per CPU. */
typedef struct _SWCPU_PROC_TIMES {
    LARGE_INTEGER IdleTime;
    LARGE_INTEGER KernelTime;   /* includes IdleTime */
    LARGE_INTEGER UserTime;
    LARGE_INTEGER DpcTime;
    LARGE_INTEGER InterruptTime;
    ULONG InterruptCount;
} SWCPU_PROC_TIMES;

NTSYSAPI NTSTATUS NTAPI ZwQuerySystemInformation(ULONG SystemInformationClass, PVOID SystemInformation,
                                                 ULONG SystemInformationLength, PULONG ReturnLength);

typedef struct _CPU_PROFILE {
    ULONG N;
    ULONG Mv;
    ULONG Flags;
} CPU_PROFILE;

static const CPU_PROFILE SwCpuProfiles[] = {
    { 32,  893, 0 },                            /*  614.4 MHz, ODN  853 mV */
    { 53, 1025, SWCPU_PROFILE_DEFAULT },        /* 1017.6 MHz, ODN  985 mV */
    { 63, 1091, 0 },                            /* 1209.6 MHz, ODN 1051 mV */
    { 74, 1157, 0 },                            /* 1420.8 MHz, ODN 1117 mV */
    { 82, 1170, 0 },                            /* 1574.4 MHz, ODN 1130 mV */
    { 87, 1208, 0 },                            /* 1670.4 MHz, ODN 1168 mV (v3: stable in use, no longer experimental) */
    { 92, 1227, 0 },                            /* 1766.4 MHz, ODN 1228 mV: no margin (v3: stable in use) */
};
#define PROFILE_COUNT RTL_NUMBER_OF(SwCpuProfiles)

#include "swcpu-power.inc"

typedef struct _SWCPU_DEVICE {
    volatile ULONG *Car;
    ULONG CarLength;
    LARGE_INTEGER PmicId;
    LARGE_INTEGER SensorId;
    WDFIOTARGET Pmic;
    WDFIOTARGET Sensor;
    WDFWAITLOCK Lock;
    WDFTIMER Timer;
    volatile BOOLEAN Stopping;
    LONG Requested;
    BOOLEAN Throttled;
    ULONG SensorFailures;
    ULONG TempSoC;
    ULONG TempBoard;
    BOOLEAN TempValid;
    ULONG Switches;
    NTSTATUS LastError;
    ULONG FanRuns;          /* fallback temperature source, see SwCpuReadFanTemps */
    ULONG FanStale;
    PVOID DisplayCallback;  /* v4 */
    BOOLEAN DisplayOff;
    BOOLEAN ScreenOffLowPower;
    ULONG ScreenOffSwitches;
    BOOLEAN Auto;           /* v5 governor */
    ULONG AutoMax;
    ULONG AutoHist[AUTO_WINDOW];    /* LoadMax samples taken at the current clock */
    ULONG AutoHistCount;
    ULONG AutoPrevLoad;     /* previous LoadMax sample */
    ULONG AutoHoldMs;       /* only after a failed change */
    ULONG AutoTraceMs;
    ULONG GuardMs;          /* time since the last thermal guard run */
    ULONG LoadMax;
    ULONG LoadAvg;
    ULONG LoadCpus;         /* 0 until a first sample is stored */
    LONGLONG PrevIdle[AUTO_MAX_CPUS];
    LONGLONG PrevTotal[AUTO_MAX_CPUS];
    ULONG TimerPeriod;      /* ms the timer was last armed with */
    BOOLEAN PowerGuard;     /* v7 */
    ULONG PowerGuardPct;
    SWCPU_POWER Power;
    BOOLEAN PowerSeen;      /* PowerRuns holds a value of this boot */
    ULONG PowerRuns;
    ULONG PowerStale;
    ULONG PowerUsed;        /* highest profile since the last battery reading */
    LONG PowerMa;
    ULONG PowerChanges;
} SWCPU_DEVICE, *PSWCPU_DEVICE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(SWCPU_DEVICE, SwCpuGetDevice)

typedef struct _SWCPU_TIMER {
    WDFDEVICE Device;
} SWCPU_TIMER, *PSWCPU_TIMER;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(SWCPU_TIMER, SwCpuGetTimer)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD SwCpuEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE SwCpuEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE SwCpuEvtReleaseHardware;
EVT_WDF_DEVICE_SELF_MANAGED_IO_INIT SwCpuEvtSelfManagedIoInit;
EVT_WDF_DEVICE_SELF_MANAGED_IO_CLEANUP SwCpuEvtSelfManagedIoCleanup;
POWER_SETTING_CALLBACK SwCpuDisplayStateCallback;

/* GUID_CONSOLE_DISPLAY_STATE: 0 off, 1 on, 2 dimmed. */
static const GUID SwCpuDisplayStateGuid =
    { 0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 } };
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL SwCpuEvtIoDeviceControl;
EVT_WDF_TIMER SwCpuEvtTimer;

static WCHAR SwCpuParamsPath[256];

static VOID SwCpuTrace(PCWSTR Name, ULONG Value)
{
    if (SwCpuParamsPath[0] != L'\0' && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        (VOID)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, SwCpuParamsPath, Name, REG_DWORD, &Value, sizeof(Value));
    }
}

/* ------------------------------------------------------------------- I2C */

static NTSTATUS SwCpuOpenTarget(WDFDEVICE Device, LARGE_INTEGER Id, WDFIOTARGET *Target)
{
    WCHAR PathBuffer[64];
    UNICODE_STRING Path;
    WDF_IO_TARGET_OPEN_PARAMS Open;
    NTSTATUS Status;

    RtlInitEmptyUnicodeString(&Path, PathBuffer, sizeof(PathBuffer));
    Status = RtlUnicodeStringPrintf(&Path, L"\\Device\\RESOURCE_HUB\\%016I64x", (ULONG64)Id.QuadPart);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }
    Status = WdfIoTargetCreate(Device, WDF_NO_OBJECT_ATTRIBUTES, Target);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&Open, &Path, GENERIC_READ | GENERIC_WRITE);
    Status = WdfIoTargetOpen(*Target, &Open);
    if (!NT_SUCCESS(Status)) {
        WdfObjectDelete(*Target);
        *Target = NULL;
    }
    return Status;
}

static NTSTATUS SwCpuReadReg(WDFIOTARGET Target, UCHAR Register, PUCHAR Value)
{
    SPB_TRANSFER_LIST_AND_ENTRIES(2) Sequence;
    PSPB_TRANSFER_LIST_ENTRY Entries = Sequence.List.Transfers;
    WDF_MEMORY_DESCRIPTOR Input;
    WDF_REQUEST_SEND_OPTIONS Options;
    ULONG_PTR Bytes = 0;
    NTSTATUS Status;

    if (Target == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    SPB_TRANSFER_LIST_INIT(&Sequence.List, 2);
    Entries[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionToDevice, 0, &Register, 1);
    Entries[1] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionFromDevice, 0, Value, 1);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&Input, &Sequence, sizeof(Sequence));
    WDF_REQUEST_SEND_OPTIONS_INIT(&Options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    Options.Timeout = WDF_REL_TIMEOUT_IN_MS(200);
    Status = WdfIoTargetSendIoctlSynchronously(Target, NULL, IOCTL_SPB_EXECUTE_SEQUENCE, &Input, NULL, &Options, &Bytes);
    if (NT_SUCCESS(Status) && Bytes != 2) {
        Status = STATUS_DEVICE_PROTOCOL_ERROR;
    }
    return Status;
}

static NTSTATUS SwCpuWriteReg(WDFIOTARGET Target, UCHAR Register, UCHAR Value)
{
    UCHAR Buffer[2] = { Register, Value };
    WDF_MEMORY_DESCRIPTOR Memory;
    WDF_REQUEST_SEND_OPTIONS Options;
    ULONG_PTR Bytes = 0;
    NTSTATUS Status;

    if (Target == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&Memory, Buffer, sizeof(Buffer));
    WDF_REQUEST_SEND_OPTIONS_INIT(&Options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    Options.Timeout = WDF_REL_TIMEOUT_IN_MS(200);
    Status = WdfIoTargetSendWriteSynchronously(Target, NULL, &Memory, NULL, &Options, &Bytes);
    if (NT_SUCCESS(Status) && Bytes != sizeof(Buffer)) {
        Status = STATUS_DEVICE_PROTOCOL_ERROR;
    }
    return Status;
}

/* ------------------------------------------------------------- regulator */

static ULONG SwCpuCodeMv(UCHAR Code)
{
    return (MAX77621_MIN_UV + (ULONG)(Code & 0x7F) * MAX77621_STEP_UV) / 1000;
}

/* Smallest code at or above Mv, but never above VDD_CPU_MAX_MV. */
static UCHAR SwCpuMvCode(ULONG Mv)
{
    ULONG Code = (Mv * 1000 - MAX77621_MIN_UV + MAX77621_STEP_UV - 1) / MAX77621_STEP_UV;
    while (Code > 0 && SwCpuCodeMv((UCHAR)Code) > VDD_CPU_MAX_MV) {
        --Code;
    }
    return (UCHAR)(MAX77621_ENABLE | Code);
}

static NTSTATUS SwCpuSetVoltage(PSWCPU_DEVICE Dev, ULONG Mv)
{
    UCHAR Code = SwCpuMvCode(Mv), A = 0, B = 0;
    NTSTATUS Status;
    LARGE_INTEGER Settle;

    Status = SwCpuWriteReg(Dev->Pmic, MAX77621_VOUT_DVC, Code);
    if (NT_SUCCESS(Status)) {
        Status = SwCpuWriteReg(Dev->Pmic, MAX77621_VOUT, Code);
    }
    if (NT_SUCCESS(Status)) {
        Status = SwCpuReadReg(Dev->Pmic, MAX77621_VOUT, &A);
    }
    if (NT_SUCCESS(Status)) {
        Status = SwCpuReadReg(Dev->Pmic, MAX77621_VOUT_DVC, &B);
    }
    if (NT_SUCCESS(Status) && (A != Code || B != Code)) {
        Status = STATUS_DEVICE_DATA_ERROR;
    }
    Settle.QuadPart = -2 * 10000;      /* 2 ms for the rail to slew */
    KeDelayExecutionThread(KernelMode, FALSE, &Settle);
    return Status;
}

static ULONG SwCpuReadMv(PSWCPU_DEVICE Dev)
{
    UCHAR Code = 0;
    return NT_SUCCESS(SwCpuReadReg(Dev->Pmic, MAX77621_VOUT, &Code)) ? SwCpuCodeMv(Code) : 0;
}

/* ------------------------------------------------------------------ PLLX */

static ULONG SwCpuReadCar(PSWCPU_DEVICE Dev, ULONG Offset)
{
    return READ_REGISTER_ULONG((PULONG)&Dev->Car[Offset / 4]);
}

static VOID SwCpuWriteCar(PSWCPU_DEVICE Dev, ULONG Offset, ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)&Dev->Car[Offset / 4], Value);
}

static ULONG SwCpuPllxKhz(ULONG Base)
{
    static const ULONG PDiv[] = { 1, 2, 3, 4, 5, 6, 8, 10, 12, 16, 12, 16, 20, 24, 32, 32 };
    ULONG M = Base & 0xFF, N = (Base >> 8) & 0xFF, P = (Base >> 20) & 0x1F;
    if (M == 0 || P >= RTL_NUMBER_OF(PDiv)) {
        return 0;
    }
    return (OSC_KHZ * N) / (M * PDiv[P]);
}

static LONG SwCpuActiveProfile(PSWCPU_DEVICE Dev)
{
    ULONG Base = SwCpuReadCar(Dev, CAR_PLLX_BASE), Index;
    if ((Base & 0xFF) != PLLX_M || ((Base >> 20) & 0x1F) != 0) {
        return -1;
    }
    for (Index = 0; Index < PROFILE_COUNT; ++Index) {
        if (((Base >> 8) & 0xFF) == SwCpuProfiles[Index].N) {
            return (LONG)Index;
        }
    }
    return -1;
}

/* Re-lock PLLX at N with CCLK parked on CLK_M. DISPATCH_LEVEL, a few hundred us. */
static NTSTATUS SwCpuRelockPllx(PSWCPU_DEVICE Dev, ULONG N)
{
    ULONG OldBase = SwCpuReadCar(Dev, CAR_PLLX_BASE);
    ULONG OldPolicy = SwCpuReadCar(Dev, CAR_CCLK_BURST_POLICY);
    ULONG NewBase = (OldBase & ~PLLX_DIV_MASK & ~PLLX_LOCK) | PLLX_M | (N << 8);
    ULONG Spin;
    BOOLEAN Locked = FALSE;
    KIRQL OldIrql;

    if ((OldBase & (PLLX_ENABLE | PLLX_BYPASS)) != PLLX_ENABLE || OldPolicy != CCLK_ON_PLLX) {
        SwCpuTrace(L"UnexpectedPllxBase", OldBase);
        SwCpuTrace(L"UnexpectedCclkPolicy", OldPolicy);
        return STATUS_INVALID_DEVICE_STATE;
    }
    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    SwCpuWriteCar(Dev, CAR_CCLK_BURST_POLICY, CCLK_ON_CLKM);
    KeStallExecutionProcessor(10);
    SwCpuWriteCar(Dev, CAR_PLLX_MISC, SwCpuReadCar(Dev, CAR_PLLX_MISC) | PLLX_LOCK_ENABLE);
    SwCpuWriteCar(Dev, CAR_PLLX_BASE, NewBase & ~PLLX_ENABLE);
    KeStallExecutionProcessor(10);
    SwCpuWriteCar(Dev, CAR_PLLX_BASE, NewBase | PLLX_ENABLE);
    for (Spin = 0; Spin < 1000; ++Spin) {
        KeStallExecutionProcessor(10);
        if ((SwCpuReadCar(Dev, CAR_PLLX_BASE) & PLLX_LOCK) != 0) {
            Locked = TRUE;
            break;
        }
    }
    if (!Locked) {
        SwCpuWriteCar(Dev, CAR_PLLX_BASE, OldBase & ~PLLX_LOCK & ~PLLX_ENABLE);
        KeStallExecutionProcessor(10);
        SwCpuWriteCar(Dev, CAR_PLLX_BASE, (OldBase & ~PLLX_LOCK) | PLLX_ENABLE);
        for (Spin = 0; Spin < 1000 && (SwCpuReadCar(Dev, CAR_PLLX_BASE) & PLLX_LOCK) == 0; ++Spin) {
            KeStallExecutionProcessor(10);
        }
    }
    KeStallExecutionProcessor(50);
    SwCpuWriteCar(Dev, CAR_CCLK_BURST_POLICY, OldPolicy);
    KeStallExecutionProcessor(10);
    KeLowerIrql(OldIrql);
    if (!Dev->Auto) {
        SwCpuTrace(L"LastLockSpins", Spin);
    }
    return Locked ? STATUS_SUCCESS : STATUS_IO_TIMEOUT;
}

/* Switch to a table profile. Caller holds Dev->Lock, PASSIVE_LEVEL. */
static NTSTATUS SwCpuApply(PSWCPU_DEVICE Dev, ULONG Index)
{
    const CPU_PROFILE *Target = &SwCpuProfiles[Index];
    LONG Active = SwCpuActiveProfile(Dev);
    ULONG OldMv = SwCpuReadMv(Dev);
    NTSTATUS Status;

    if (Active == (LONG)Index && OldMv >= SwCpuCodeMv(SwCpuMvCode(Target->Mv))) {
        return STATUS_SUCCESS;
    }
    if (OldMv == 0) {
        Status = STATUS_DEVICE_NOT_READY;
        goto Fail;
    }
    if (Target->Mv > OldMv) {
        Status = SwCpuSetVoltage(Dev, Target->Mv);
        if (!NT_SUCCESS(Status)) {
            (VOID)SwCpuSetVoltage(Dev, OldMv);
            goto Fail;
        }
    }
    Status = SwCpuRelockPllx(Dev, Target->N);
    if (!NT_SUCCESS(Status)) {
        (VOID)SwCpuSetVoltage(Dev, OldMv);      /* the old PLLX setting is back */
        goto Fail;
    }
    if (Target->Mv < OldMv) {
        (VOID)SwCpuSetVoltage(Dev, Target->Mv);
    }
    ++Dev->Switches;
    if (!Dev->Auto) {       /* v5: the governor writes a summary every 10 s instead */
        SwCpuTrace(L"Switches", Dev->Switches);
        SwCpuTrace(L"ActiveProfile", Index);
        SwCpuTrace(L"CurrentKhz", SwCpuPllxKhz(SwCpuReadCar(Dev, CAR_PLLX_BASE)));
        SwCpuTrace(L"CurrentMv", SwCpuReadMv(Dev));
    }
    return STATUS_SUCCESS;

Fail:
    Dev->LastError = Status;
    SwCpuTrace(L"LastError", (ULONG)Status);
    return Status;
}

/* --------------------------------------------------------- thermal guard */

/* The fan driver already owns the TMP451 (opening it again fails with
 * STATUS_DEVICE_BUSY), so its trace is the fallback source: TempSoC and
 * TempBoard every 2 s, with Runs counting up. A Runs value that stops for
 * 5 s counts as a failed read. */
static NTSTATUS SwCpuReadFanTemps(PSWCPU_DEVICE Dev, PUCHAR Remote, PUCHAR Local)
{
    ULONG Soc = 0xFFFFFFFF, Board = 0xFFFFFFFF, Runs = 0;
    RTL_QUERY_REGISTRY_TABLE Table[4];
    NTSTATUS Status;

    RtlZeroMemory(Table, sizeof(Table));
    Table[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_REQUIRED | RTL_QUERY_REGISTRY_TYPECHECK;
    Table[0].Name = L"TempSoC";
    Table[0].EntryContext = &Soc;
    Table[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    Table[1] = Table[0];
    Table[1].Name = L"TempBoard";
    Table[1].EntryContext = &Board;
    Table[2] = Table[0];
    Table[2].Name = L"Runs";
    Table[2].EntryContext = &Runs;
    Status = RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, L"switchfan\\Parameters", Table, NULL, NULL);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }
    if (Runs != Dev->FanRuns) {
        Dev->FanRuns = Runs;
        Dev->FanStale = 0;
    } else if (++Dev->FanStale >= 5) {
        return STATUS_DEVICE_NOT_CONNECTED;
    }
    if (Soc > 150 || Board > 150) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    *Remote = (UCHAR)Soc;
    *Local = (UCHAR)Board;
    return STATUS_SUCCESS;
}

/* v4: the profile to run now: the user's choice, or the lowest one while the display is off. */
static BOOLEAN SwCpuScreenOffHold(PSWCPU_DEVICE Dev)
{
    return Dev->DisplayOff && Dev->ScreenOffLowPower;
}

/* v5: highest profile the governor may use now. */
static ULONG SwCpuAutoCap(PSWCPU_DEVICE Dev)
{
    ULONG Cap = min(Dev->AutoMax, Dev->Power.Cap);  /* v7: the power guard's cap is never below the default */
    return (Dev->Throttled && Cap > DEFAULT_PROFILE) ? DEFAULT_PROFILE : Cap;
}

/* v7: start without a limit and wait for a new battery reading. Caller holds Dev->Lock. */
static VOID SwCpuPowerReset(PSWCPU_DEVICE Dev)
{
    ULONG Had = Dev->Power.Limit;

    SwPowerReset(&Dev->Power, PROFILE_COUNT - 1);
    Dev->PowerSeen = FALSE;
    Dev->PowerStale = 0;
    Dev->PowerUsed = 0;
    Dev->PowerMa = 0;
    if (Had != PWR_LIMIT_NONE) {
        SwCpuTrace(L"PowerLimit", PWR_LIMIT_NONE);
        SwCpuTrace(L"PowerCap", Dev->Power.Cap);
    }
}

/* v7: once a second in automatic mode. Caller holds Dev->Lock, PASSIVE_LEVEL. */
static VOID SwCpuPowerPoll(PSWCPU_DEVICE Dev)
{
    ULONG Runs = 0, State = 0, Avg = 0, Percent = 0, OldCap = Dev->Power.Cap, OldLimit = Dev->Power.Limit, Index;
    RTL_QUERY_REGISTRY_TABLE Table[5];

    if (!Dev->PowerGuard) {
        return;
    }
    RtlZeroMemory(Table, sizeof(Table));
    Table[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_REQUIRED | RTL_QUERY_REGISTRY_TYPECHECK;
    Table[0].Name = L"TimerRuns";
    Table[0].EntryContext = &Runs;
    Table[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    for (Index = 1; Index < 4; ++Index) {
        Table[Index] = Table[0];
    }
    Table[1].Name = L"LastPowerState";
    Table[1].EntryContext = &State;
    Table[2].Name = L"LastAvgCurrentMa";
    Table[2].EntryContext = &Avg;
    Table[3].Name = L"LastCapacity";
    Table[3].EntryContext = &Percent;
    if (!NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, L"switchbattery\\Parameters", Table, NULL, NULL)) ||
        (Dev->PowerSeen && Runs == Dev->PowerRuns)) {
        if (Dev->PowerStale < POWER_STALE_RUNS && ++Dev->PowerStale == POWER_STALE_RUNS) {
            SwCpuPowerReset(Dev);
            Dev->PowerStale = POWER_STALE_RUNS;
        }
        return;
    }
    Dev->PowerStale = 0;
    Dev->PowerRuns = Runs;
    if (!Dev->PowerSeen) {
        Dev->PowerSeen = TRUE;                  /* may be left from an earlier boot: only a change counts */
        return;
    }
    Dev->PowerMa = (LONG)Avg;
    /* BATTERY_POWER_ON_LINE 1, BATTERY_CHARGING 4 */
    SwPowerStep(&Dev->Power, Dev->AutoMax, Dev->PowerUsed, (State & 1) != 0, (State & 4) != 0,
                (LONG)Avg, Percent, Dev->PowerGuardPct);
    Dev->PowerUsed = 0;
    if (Dev->Power.Cap != OldCap || Dev->Power.Limit != OldLimit) {
        SwCpuTrace(L"PowerLimit", Dev->Power.Limit);
        SwCpuTrace(L"PowerCap", Dev->Power.Cap);
        SwCpuTrace(L"PowerMa", Avg);
        SwCpuTrace(L"PowerPercent", Percent);
        SwCpuTrace(L"PowerChanges", ++Dev->PowerChanges);
    }
}

static ULONG SwCpuWanted(PSWCPU_DEVICE Dev)
{
    LONG Active;

    if (SwCpuScreenOffHold(Dev)) {
        return SCREEN_OFF_PROFILE;
    }
    if (Dev->Auto) {        /* v5: keep what the governor runs, within the cap */
        Active = SwCpuActiveProfile(Dev);
        if (Active < 0) {
            Active = DEFAULT_PROFILE;
        }
        return min((ULONG)Active, SwCpuAutoCap(Dev));
    }
    return (ULONG)Dev->Requested;
}

/* v5: load of the busiest CPU and of all CPUs since the last call, percent.
 * FALSE for the first call (no baseline yet) or if the query fails. */
static BOOLEAN SwCpuSampleLoad(PSWCPU_DEVICE Dev)
{
    SWCPU_PROC_TIMES Times[AUTO_MAX_CPUS];
    ULONG Bytes = 0, Cpus, Index, Max = 0;
    LONGLONG SumBusy = 0, SumTotal = 0;
    BOOLEAN Valid;
    NTSTATUS Status;

    RtlZeroMemory(Times, sizeof(Times));
    Status = ZwQuerySystemInformation(8 /* SystemProcessorPerformanceInformation */, Times, sizeof(Times), &Bytes);
    if (!NT_SUCCESS(Status) || Bytes < sizeof(Times[0])) {
        Dev->LoadCpus = 0;
        return FALSE;
    }
    Cpus = min(Bytes / (ULONG)sizeof(Times[0]), AUTO_MAX_CPUS);
    Valid = (Dev->LoadCpus == Cpus);
    for (Index = 0; Index < Cpus; ++Index) {
        LONGLONG Idle = Times[Index].IdleTime.QuadPart;
        LONGLONG Total = Times[Index].KernelTime.QuadPart + Times[Index].UserTime.QuadPart;
        if (Valid) {
            LONGLONG DIdle = Idle - Dev->PrevIdle[Index], DTotal = Total - Dev->PrevTotal[Index], Busy;
            /* A CPU that slept through the whole window may not be charged yet: count it idle. */
            Busy = (DTotal > 0 && DIdle < DTotal) ? DTotal - max(DIdle, 0) : 0;
            if (DTotal > 0) {
                Max = max(Max, (ULONG)(Busy * 100 / DTotal));
                SumBusy += Busy;
                SumTotal += DTotal;
            }
        }
        Dev->PrevIdle[Index] = Idle;
        Dev->PrevTotal[Index] = Total;
    }
    Dev->LoadCpus = Cpus;
    if (!Valid) {
        return FALSE;
    }
    Dev->LoadMax = min(Max, 100);
    Dev->LoadAvg = SumTotal > 0 ? (ULONG)min(SumBusy * 100 / SumTotal, 100) : 0;
    return TRUE;
}

static ULONG SwCpuProfileKhz(ULONG Index)
{
    return OSC_KHZ * SwCpuProfiles[Index].N / PLLX_M;
}

/* v6: lowest profile that runs Load % at CurrentKhz at or below Target % (at most Cap). */
static ULONG SwCpuProfileFor(ULONG CurrentKhz, ULONG Load, ULONG TargetPct, ULONG Cap)
{
    ULONG Need = (ULONG)((ULONGLONG)CurrentKhz * Load / TargetPct), Index;

    for (Index = 0; Index < Cap; ++Index) {
        if (SwCpuProfileKhz(Index) >= Need) {
            break;
        }
    }
    return Index;
}

/* Forget the window: it was taken at another clock. The previous sample is
 * kept, so a load that stays busy after a step up still reaches the jump. */
static VOID SwCpuAutoReset(PSWCPU_DEVICE Dev)
{
    Dev->AutoHistCount = 0;
}

/* v5/v6: one governor step. Caller holds Dev->Lock, PASSIVE_LEVEL, Dev->Auto set. */
static VOID SwCpuGovern(PSWCPU_DEVICE Dev, ULONG ElapsedMs)
{
    ULONG Cap = SwCpuAutoCap(Dev), Current, Target, Load, Khz, Index, Sum = 0;
    LONG Active;

    if (!SwCpuSampleLoad(Dev)) {
        return;
    }
    Load = Dev->LoadMax;
    Active = SwCpuActiveProfile(Dev);
    Current = (Active < 0) ? DEFAULT_PROFILE : (ULONG)Active;
    Khz = SwCpuProfileKhz(Current);
    Target = Current;
    Dev->PowerUsed = max(Dev->PowerUsed, Current);  /* v7 */
    Dev->AutoHist[Dev->AutoHistCount % AUTO_WINDOW] = Load;
    ++Dev->AutoHistCount;
    if (Current > Cap) {
        Target = Cap;                           /* guard just engaged or the cap was lowered */
    } else if (Dev->AutoHoldMs > ElapsedMs) {
        Dev->AutoHoldMs -= ElapsedMs;           /* the last change failed */
    } else {
        Dev->AutoHoldMs = 0;
        if (Load >= AUTO_JUMP_PCT && Dev->AutoPrevLoad >= AUTO_JUMP_PCT) {
            Target = Cap;                       /* busy for about 0.2 s: no steps */
        } else {
            Target = SwCpuProfileFor(Khz, (Load + Dev->AutoPrevLoad) / 2, AUTO_UP_TARGET_PCT, Cap);
            if (Target <= Current) {
                Target = Current;
                if (Dev->AutoHistCount >= AUTO_WINDOW) {
                    for (Index = 0; Index < AUTO_WINDOW; ++Index) {
                        Sum += Dev->AutoHist[Index];
                    }
                    Target = min(Current, SwCpuProfileFor(Khz, Sum / AUTO_WINDOW, AUTO_DOWN_TARGET_PCT, Cap));
                }
            }
        }
    }
    Dev->AutoPrevLoad = Load;
    if (Target != Current || Active < 0) {
        if (NT_SUCCESS(SwCpuApply(Dev, Target))) {
            SwCpuAutoReset(Dev);
        } else {
            Dev->AutoHoldMs = AUTO_RETRY_MS;    /* do not retry every tick */
        }
    }
}

static VOID SwCpuAutoTrace(PSWCPU_DEVICE Dev)
{
    SwCpuTrace(L"Switches", Dev->Switches);
    SwCpuTrace(L"ActiveProfile", (ULONG)SwCpuActiveProfile(Dev));
    SwCpuTrace(L"CurrentKhz", SwCpuPllxKhz(SwCpuReadCar(Dev, CAR_PLLX_BASE)));
    SwCpuTrace(L"LoadMax", Dev->LoadMax);
    SwCpuTrace(L"LoadAvg", Dev->LoadAvg);
}

/* v5: the timer period: 100 ms while the governor runs, else the 1 s guard. */
static ULONG SwCpuTimerPeriod(PSWCPU_DEVICE Dev)
{
    return (Dev->Auto && !SwCpuScreenOffHold(Dev)) ? AUTO_TICK_MS : GUARD_MS;
}

static ULONG SwCpuReadParam(PCWSTR Name, ULONG Default)
{
    ULONG Value = Default;
    RTL_QUERY_REGISTRY_TABLE Table[2];

    if (SwCpuParamsPath[0] == L'\0') {
        return Default;
    }
    RtlZeroMemory(Table, sizeof(Table));
    Table[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    Table[0].Name = (PWSTR)Name;
    Table[0].EntryContext = &Value;
    Table[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    if (!NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, SwCpuParamsPath, Table, NULL, NULL))) {
        Value = Default;
    }
    return Value;
}

/* v7: caller holds Dev->Lock or runs before the timer. */
static VOID SwCpuPowerParams(PSWCPU_DEVICE Dev)
{
    Dev->PowerGuard = (SwCpuReadParam(L"PowerGuard", 1) != 0);
    Dev->PowerGuardPct = min(SwCpuReadParam(L"PowerGuardPct", POWER_GUARD_PCT), 200);
}

/* v4: PASSIVE_LEVEL; called once right away at registration, then on every change. */
NTSTATUS SwCpuDisplayStateCallback(LPCGUID Setting, PVOID Value, ULONG Length, PVOID Context)
{
    PSWCPU_DEVICE Dev = (PSWCPU_DEVICE)Context;
    BOOLEAN Off;

    if (Length >= sizeof(ULONG) && IsEqualGUID(Setting, &SwCpuDisplayStateGuid)) {
        Off = (*(PULONG)Value == 0);
        WdfWaitLockAcquire(Dev->Lock, NULL);
        SwCpuTrace(L"DisplayState", *(PULONG)Value);
        if (Off != Dev->DisplayOff) {
            Dev->DisplayOff = Off;
            /* While throttled only profiles up to the default run; the guard brings the rest back. */
            if (!Dev->Stopping && Dev->Car != NULL && Dev->Pmic != NULL &&
                (!Dev->Throttled || SwCpuWanted(Dev) <= DEFAULT_PROFILE)) {
                (VOID)SwCpuApply(Dev, SwCpuWanted(Dev));
                SwCpuTrace(L"ScreenOffSwitches", ++Dev->ScreenOffSwitches);
            }
            /* v5: the governor ticks every 100 ms again once the display is back. */
            if (Dev->Auto && !Off && Dev->Timer != NULL && !Dev->Stopping) {
                Dev->TimerPeriod = AUTO_TICK_MS;
                WdfTimerStart(Dev->Timer, WDF_REL_TIMEOUT_IN_MS(AUTO_TICK_MS));
            }
        }
        WdfWaitLockRelease(Dev->Lock);
    }
    return STATUS_SUCCESS;
}

VOID SwCpuEvtTimer(WDFTIMER Timer)
{
    PSWCPU_DEVICE Dev = SwCpuGetDevice(SwCpuGetTimer(Timer)->Device);
    UCHAR Local = 0, Remote = 0;
    NTSTATUS Status;
    ULONG Elapsed, Period;

    WdfWaitLockAcquire(Dev->Lock, NULL);
    Elapsed = Dev->TimerPeriod ? Dev->TimerPeriod : GUARD_MS;
    Dev->GuardMs += Elapsed;
    if (Dev->GuardMs < GUARD_MS) {
        goto Govern;                            /* v5: the guard still runs once a second */
    }
    Dev->GuardMs = 0;
    if (Dev->Sensor != NULL) {
        Status = SwCpuReadReg(Dev->Sensor, TMP451_REMOTE, &Remote);
        if (NT_SUCCESS(Status)) {
            Status = SwCpuReadReg(Dev->Sensor, TMP451_LOCAL, &Local);
        }
    } else {
        Status = SwCpuReadFanTemps(Dev, &Remote, &Local);
    }
    if (NT_SUCCESS(Status)) {
        Dev->SensorFailures = 0;
        Dev->TempSoC = Remote;
        Dev->TempBoard = Local;
        Dev->TempValid = TRUE;
    } else {
        Dev->TempValid = FALSE;
        ++Dev->SensorFailures;
    }
    /* v5: in automatic mode the guard engages at any profile, so the governor's cap drops at once. */
    if (!Dev->Throttled && (Dev->SensorFailures >= 3 || (Dev->TempValid && Dev->TempSoC >= THROTTLE_C)) &&
        (Dev->Auto || SwCpuActiveProfile(Dev) > DEFAULT_PROFILE)) {
        Dev->Throttled = TRUE;
        SwCpuTrace(L"ThrottleTemp", Dev->TempSoC);
        if (SwCpuActiveProfile(Dev) != (LONG)min(SwCpuWanted(Dev), DEFAULT_PROFILE)) {
            (VOID)SwCpuApply(Dev, min(SwCpuWanted(Dev), DEFAULT_PROFILE));
        }
    } else if (Dev->Throttled && Dev->TempValid && Dev->TempSoC < RESUME_C) {
        Dev->Throttled = FALSE;
        if (!Dev->Auto) {                       /* the governor raises it by load */
            (VOID)SwCpuApply(Dev, SwCpuWanted(Dev));
        }
    }
    SwCpuTrace(L"Throttled", Dev->Throttled);
    if (Dev->Auto && !SwCpuScreenOffHold(Dev)) {
        SwCpuPowerPoll(Dev);                    /* v7 */
    } else if (Dev->PowerSeen || Dev->Power.Limit != PWR_LIMIT_NONE) {
        SwCpuPowerReset(Dev);
    }

Govern:
    if (Dev->Auto && !SwCpuScreenOffHold(Dev) && !Dev->Stopping && Dev->Car != NULL && Dev->Pmic != NULL) {
        SwCpuGovern(Dev, Elapsed);
        Dev->AutoTraceMs += Elapsed;
        if (Dev->AutoTraceMs >= AUTO_TRACE_MS) {
            Dev->AutoTraceMs = 0;
            SwCpuAutoTrace(Dev);
        }
    }
    Period = SwCpuTimerPeriod(Dev);
    Dev->TimerPeriod = Period;
    WdfWaitLockRelease(Dev->Lock);
    if (!Dev->Stopping) {
        WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_MS(Period));    /* one-shot passive timer, re-armed */
    }
}

/* ------------------------------------------------------------------- I/O */

VOID SwCpuEvtIoDeviceControl(WDFQUEUE Queue, WDFREQUEST Request, size_t OutLength, size_t InLength, ULONG Code)
{
    PSWCPU_DEVICE Dev = SwCpuGetDevice(WdfIoQueueGetDevice(Queue));
    NTSTATUS Status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR Info = 0;
    UNREFERENCED_PARAMETER(OutLength);
    UNREFERENCED_PARAMETER(InLength);

    WdfWaitLockAcquire(Dev->Lock, NULL);
    switch (Code) {
    case IOCTL_SWCPU_GET_STATUS: {
        SWCPU_STATUS Full, *Out = &Full;
        PVOID Buffer;
        size_t Length = 0;
        /* v5: version 2 is longer; a version 1 caller's 48 bytes get the first part. */
        Status = WdfRequestRetrieveOutputBuffer(Request, SWCPU_STATUS_V1_SIZE, &Buffer, &Length);
        if (NT_SUCCESS(Status)) {
            RtlZeroMemory(Out, sizeof(*Out));
            Out->Version = 3;
            Out->CurrentKhz = SwCpuPllxKhz(SwCpuReadCar(Dev, CAR_PLLX_BASE));
            Out->CurrentMv = SwCpuReadMv(Dev);
            Out->ActiveProfile = SwCpuActiveProfile(Dev);
            Out->RequestedProfile = Dev->Requested;
            Out->Throttled = Dev->Throttled;
            Out->TempSoC = Dev->TempSoC;
            Out->TempBoard = Dev->TempBoard;
            Out->TempValid = Dev->TempValid;
            Out->ProfileCount = PROFILE_COUNT;
            Out->Switches = Dev->Switches;
            Out->LastError = (ULONG)Dev->LastError;
            Out->Auto = Dev->Auto;
            Out->AutoMax = Dev->AutoMax;
            Out->LoadMax = Dev->LoadMax;
            Out->LoadAvg = Dev->LoadAvg;
            Out->PowerLimit = Dev->Auto ? Dev->Power.Limit : 0;
            Out->PowerCap = Dev->Power.Cap;
            Out->BatteryMa = Dev->PowerMa;
            Info = min(Length, sizeof(*Out));
            RtlCopyMemory(Buffer, Out, Info);
        }
        break;
    }
    case IOCTL_SWCPU_GET_PROFILES: {
        SWCPU_PROFILES *Out;
        ULONG Index;
        Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*Out), (PVOID *)&Out, NULL);
        if (NT_SUCCESS(Status)) {
            RtlZeroMemory(Out, sizeof(*Out));
            Out->Count = PROFILE_COUNT;
            for (Index = 0; Index < PROFILE_COUNT; ++Index) {
                Out->Profiles[Index].Khz = OSC_KHZ * SwCpuProfiles[Index].N / PLLX_M;
                Out->Profiles[Index].Mv = SwCpuCodeMv(SwCpuMvCode(SwCpuProfiles[Index].Mv));
                Out->Profiles[Index].Flags = SwCpuProfiles[Index].Flags;
            }
            Info = sizeof(*Out);
        }
        break;
    }
    case IOCTL_SWCPU_SET_PROFILE: {
        SWCPU_SET_PROFILE_INPUT *In;
        Status = WdfRequestRetrieveInputBuffer(Request, sizeof(*In), (PVOID *)&In, NULL);
        if (NT_SUCCESS(Status) && In->Profile >= PROFILE_COUNT) {
            Status = STATUS_INVALID_PARAMETER;
        }
        if (NT_SUCCESS(Status)) {
            if (Dev->Auto) {
                Dev->Auto = FALSE;              /* v5: a fixed choice ends automatic mode */
                SwCpuTrace(L"Auto", 0);
            }
            Dev->Requested = (LONG)In->Profile;
            SwCpuTrace(L"RequestedProfile", In->Profile);
            /* While throttled, a faster profile waits for the guard to release it. */
            /* v4: while the display is off the lowest profile stays; the choice applies when it comes on. */
            if (!Dev->Throttled || SwCpuWanted(Dev) <= DEFAULT_PROFILE) {
                Status = SwCpuApply(Dev, SwCpuWanted(Dev));
            }
        }
        break;
    }
    case IOCTL_SWCPU_SET_AUTO: {
        SWCPU_SET_AUTO_INPUT *In;
        Status = WdfRequestRetrieveInputBuffer(Request, sizeof(*In), (PVOID *)&In, NULL);
        if (NT_SUCCESS(Status) && In->Enable && (In->MaxProfile < 1 || In->MaxProfile >= PROFILE_COUNT)) {
            Status = STATUS_INVALID_PARAMETER;
        }
        if (NT_SUCCESS(Status) && In->Enable) {
            Dev->AutoMax = In->MaxProfile;
            SwCpuPowerParams(Dev);              /* v7; a limit that is in force stays */
            if (!Dev->PowerGuard) {
                SwCpuPowerReset(Dev);
            } else if (Dev->Power.Limit == PWR_LIMIT_NONE) {
                Dev->Power.Cap = PROFILE_COUNT - 1;     /* the old cap must not hold a higher new one */
            }
            SwCpuAutoReset(Dev);
            Dev->AutoPrevLoad = 0;
            Dev->AutoHoldMs = 0;
            Dev->AutoTraceMs = 0;
            Dev->LoadCpus = 0;                  /* new baseline at the next tick */
            Dev->Auto = TRUE;
            SwCpuTrace(L"Auto", 1);
            SwCpuTrace(L"AutoMax", Dev->AutoMax);
            if (SwCpuActiveProfile(Dev) != (LONG)SwCpuWanted(Dev)) {
                Status = SwCpuApply(Dev, SwCpuWanted(Dev));     /* above the new cap: down now */
            }
            (VOID)SwCpuSampleLoad(Dev);
            if (Dev->Timer != NULL && !Dev->Stopping && !SwCpuScreenOffHold(Dev)) {
                Dev->TimerPeriod = AUTO_TICK_MS;
                WdfTimerStart(Dev->Timer, WDF_REL_TIMEOUT_IN_MS(AUTO_TICK_MS));
            }
        } else if (NT_SUCCESS(Status)) {
            if (Dev->Auto) {
                Dev->Auto = FALSE;
                SwCpuTrace(L"Auto", 0);
            }
            if (!Dev->Throttled || SwCpuWanted(Dev) <= DEFAULT_PROFILE) {
                Status = SwCpuApply(Dev, SwCpuWanted(Dev));
            }
        }
        break;
    }
    default:
        break;
    }
    WdfWaitLockRelease(Dev->Lock);
    WdfRequestCompleteWithInformation(Request, Status, Info);
}

/* ------------------------------------------------------------------- PnP */

NTSTATUS SwCpuEvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    PSWCPU_DEVICE Dev = SwCpuGetDevice(Device);
    ULONG Count = WdfCmResourceListGetCount(Translated), Index, I2cSeen = 0;
    UNREFERENCED_PARAMETER(Raw);

    for (Index = 0; Index < Count; ++Index) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc = WdfCmResourceListGetDescriptor(Translated, Index);
        if (Desc == NULL) {
            continue;
        }
        if (Desc->Type == CmResourceTypeMemory && Dev->Car == NULL) {
            if (Desc->u.Memory.Length < 0x100) {
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            }
            Dev->Car = (volatile ULONG *)MmMapIoSpaceEx(Desc->u.Memory.Start, Desc->u.Memory.Length,
                                                        PAGE_READWRITE | PAGE_NOCACHE);
            if (Dev->Car == NULL) {
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            Dev->CarLength = Desc->u.Memory.Length;
        } else if (Desc->Type == CmResourceTypeConnection &&
                   Desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
                   Desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C) {
            LARGE_INTEGER *Id = (I2cSeen == 0) ? &Dev->PmicId : &Dev->SensorId;   /* DSDT order */
            if (I2cSeen < 2) {
                Id->LowPart = Desc->u.Connection.IdLowPart;
                Id->HighPart = (LONG)Desc->u.Connection.IdHighPart;
            }
            ++I2cSeen;
        }
    }
    if (Dev->Car == NULL || I2cSeen < 2) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    SwCpuTrace(L"PllxBaseAtStart", SwCpuReadCar(Dev, CAR_PLLX_BASE));
    SwCpuTrace(L"CclkPolicyAtStart", SwCpuReadCar(Dev, CAR_CCLK_BURST_POLICY));
    return STATUS_SUCCESS;
}

NTSTATUS SwCpuEvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    PSWCPU_DEVICE Dev = SwCpuGetDevice(Device);
    UNREFERENCED_PARAMETER(Translated);
    if (Dev->Car != NULL) {
        MmUnmapIoSpace((PVOID)Dev->Car, Dev->CarLength);
        Dev->Car = NULL;
    }
    return STATUS_SUCCESS;
}

NTSTATUS SwCpuEvtSelfManagedIoInit(WDFDEVICE Device)
{
    PSWCPU_DEVICE Dev = SwCpuGetDevice(Device);
    LONG Active;
    NTSTATUS Status;

    if (Dev->Pmic == NULL) {
        Status = SwCpuOpenTarget(Device, Dev->PmicId, &Dev->Pmic);
        SwCpuTrace(L"OpenPmicStatus", (ULONG)Status);
        if (!NT_SUCCESS(Status)) {
            return Status;
        }
    }
    if (Dev->Sensor == NULL) {
        Status = SwCpuOpenTarget(Device, Dev->SensorId, &Dev->Sensor);
        SwCpuTrace(L"OpenSensorStatus", (ULONG)Status);
        if (!NT_SUCCESS(Status)) {
            Dev->Sensor = NULL;     /* thermal guard reads the fan driver's trace instead */
        }
    }
    SwCpuTrace(L"TempSource", (Dev->Sensor != NULL) ? 1 : 2);
    Active = SwCpuActiveProfile(Dev);
    Dev->Requested = (Active >= 0) ? Active : DEFAULT_PROFILE;
    SwCpuTrace(L"ActiveProfile", (ULONG)Active);
    SwCpuTrace(L"CurrentKhz", SwCpuPllxKhz(SwCpuReadCar(Dev, CAR_PLLX_BASE)));
    SwCpuTrace(L"CurrentMv", SwCpuReadMv(Dev));

    if (Dev->Timer == NULL) {
        WDF_TIMER_CONFIG TimerConfig;
        WDF_OBJECT_ATTRIBUTES Attributes;
        WDF_TIMER_CONFIG_INIT(&TimerConfig, SwCpuEvtTimer);
        TimerConfig.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attributes, SWCPU_TIMER);
        Attributes.ParentObject = Device;
        Attributes.ExecutionLevel = WdfExecutionLevelPassive;
        Status = WdfTimerCreate(&TimerConfig, &Attributes, &Dev->Timer);
        SwCpuTrace(L"TimerCreateStatus", (ULONG)Status);
        if (!NT_SUCCESS(Status)) {
            Dev->Timer = NULL;
            return Status;
        }
        SwCpuGetTimer(Dev->Timer)->Device = Device;
    }
    Dev->Stopping = FALSE;
    SwCpuPowerParams(Dev);
    SwCpuPowerReset(Dev);
    Dev->TimerPeriod = GUARD_MS;
    WdfTimerStart(Dev->Timer, WDF_REL_TIMEOUT_IN_MS(GUARD_MS));

    /* v4: lowest profile while the display is off. Not under Dev->Lock: the callback takes it. */
    Dev->ScreenOffLowPower = (SwCpuReadParam(L"ScreenOffLowPower", 1) != 0);
    SwCpuTrace(L"ScreenOffLowPower", Dev->ScreenOffLowPower);
    if (Dev->DisplayCallback == NULL) {
        Status = PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(Device), &SwCpuDisplayStateGuid,
                                                SwCpuDisplayStateCallback, Dev, &Dev->DisplayCallback);
        SwCpuTrace(L"DisplayCallbackStatus", (ULONG)Status);
        if (!NT_SUCCESS(Status)) {
            Dev->DisplayCallback = NULL;
        }
    }
    return STATUS_SUCCESS;
}

VOID SwCpuEvtSelfManagedIoCleanup(WDFDEVICE Device)
{
    PSWCPU_DEVICE Dev = SwCpuGetDevice(Device);
    if (Dev->DisplayCallback != NULL) {
        (VOID)PoUnregisterPowerSettingCallback(Dev->DisplayCallback);
        Dev->DisplayCallback = NULL;
    }
    Dev->Stopping = TRUE;
    if (Dev->Timer != NULL) {
        WdfTimerStop(Dev->Timer, TRUE);
    }
    WdfWaitLockAcquire(Dev->Lock, NULL);
    Dev->Auto = FALSE;
    if (Dev->Car != NULL && Dev->Pmic != NULL && SwCpuActiveProfile(Dev) != DEFAULT_PROFILE) {
        (VOID)SwCpuApply(Dev, DEFAULT_PROFILE);    /* leave the UEFI default behind */
    }
    WdfWaitLockRelease(Dev->Lock);
    if (Dev->Pmic != NULL) {
        WdfIoTargetClose(Dev->Pmic);
        WdfObjectDelete(Dev->Pmic);
        Dev->Pmic = NULL;
    }
    if (Dev->Sensor != NULL) {
        WdfIoTargetClose(Dev->Sensor);
        WdfObjectDelete(Dev->Sensor);
        Dev->Sensor = NULL;
    }
}

NTSTATUS SwCpuEvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS Pnp;
    WDF_OBJECT_ATTRIBUTES Attributes;
    WDF_IO_QUEUE_CONFIG QueueConfig;
    DECLARE_CONST_UNICODE_STRING(DeviceName, SWCPU_DEVICE_NAME);
    DECLARE_CONST_UNICODE_STRING(LinkName, SWCPU_SYMLINK_NAME);
    PSWCPU_DEVICE Dev;
    WDFDEVICE Device;
    NTSTATUS Status;
    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&Pnp);
    Pnp.EvtDevicePrepareHardware = SwCpuEvtPrepareHardware;
    Pnp.EvtDeviceReleaseHardware = SwCpuEvtReleaseHardware;
    Pnp.EvtDeviceSelfManagedIoInit = SwCpuEvtSelfManagedIoInit;
    Pnp.EvtDeviceSelfManagedIoCleanup = SwCpuEvtSelfManagedIoCleanup;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &Pnp);
    Status = WdfDeviceInitAssignName(DeviceInit, &DeviceName);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attributes, SWCPU_DEVICE);
    Status = WdfDeviceCreate(&DeviceInit, &Attributes, &Device);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }
    Dev = SwCpuGetDevice(Device);
    Dev->Requested = DEFAULT_PROFILE;
    SwPowerReset(&Dev->Power, PROFILE_COUNT - 1);
    Status = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &Dev->Lock);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }
    Status = WdfDeviceCreateSymbolicLink(Device, &LinkName);
    SwCpuTrace(L"SymbolicLinkStatus", (ULONG)Status);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&QueueConfig, WdfIoQueueDispatchSequential);
    QueueConfig.EvtIoDeviceControl = SwCpuEvtIoDeviceControl;
    WDF_OBJECT_ATTRIBUTES_INIT(&Attributes);
    Attributes.ExecutionLevel = WdfExecutionLevelPassive;
    return WdfIoQueueCreate(Device, &QueueConfig, &Attributes, WDF_NO_HANDLE);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG Config;

    if (RegistryPath->Length / sizeof(WCHAR) + 12 < RTL_NUMBER_OF(SwCpuParamsPath)) {
        RtlCopyMemory(SwCpuParamsPath, RegistryPath->Buffer, RegistryPath->Length);
        RtlCopyMemory(&SwCpuParamsPath[RegistryPath->Length / sizeof(WCHAR)], L"\\Parameters", sizeof(L"\\Parameters"));
        (VOID)RtlCreateRegistryKey(RTL_REGISTRY_ABSOLUTE, SwCpuParamsPath);
    }
    SwCpuTrace(L"DriverVersion", 7);
    WDF_DRIVER_CONFIG_INIT(&Config, SwCpuEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &Config, WDF_NO_HANDLE);
}
