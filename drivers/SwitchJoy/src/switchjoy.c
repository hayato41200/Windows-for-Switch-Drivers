/*
 * Joy-Con on the rails of the Nintendo Switch, KMDF. 0.2.2: the HID gamepad only with
 * HidGamepad=1, so that programs do not see two controllers. 0.2.1: vibration from XInput, and the
 * rail power goes off only after the battery has read full for 30 s. 0.2.0: XInput.
 * 0.1.1: the answer to the report rate comes late, so it is waited for once and not needed.
 *
 * The right Joy-Con is on UART-B (0x70006040), the left one on UART-C (0x70006200). The
 * device is the old ACPI node of UART-B (ACPI\NVDA0100); UART-C, the clocks, pins and GPIOs
 * are mapped here, so no new UEFI is needed. No interrupts: one thread asks each Joy-Con for
 * its state. The UART holds the sender back with RTS (hardware), so nothing is lost when the
 * thread is late.
 *
 * The rail protocol and the set-up sequence are ported from hekate, bdk/input/joycon.c
 * (Copyright (c) 2019-2026 CTCaer, GPL-2.0), https://github.com/CTCaer/hekate
 * The stick calibration layout is from the notes of dekuNukem/Nintendo_Switch_Reverse_Engineering.
 *
 * Both Joy-Cons together are one XInput controller, present while at least one is attached.
 * Parameters\HidGamepad = 1 adds the same as a HID gamepad (VHF) for programs without XInput.
 *
 * Safety: BootPending is set when the thread starts and cleared after 30 s. If it is still
 * set at the next start, the driver stays idle (SafeMode=1) until Joy.ps1 -Mode Retry.
 */
#include <ntddk.h>
#include <ntstrsafe.h>
#include <wdf.h>
#include <vhf.h>

#define SWJOY_VERSION       0x00000603u         /* 0.6.3: the pads of the right Joy-Con's power switch (PK3) are set to 1.8 V as hekate does; only hekate's menu did it, so after a plain start they stayed at 3.3 V. 0.6.2: a silent Joy-Con is called in three ways in turn and gets longer power cuts (2, 10, 30, 60 s) with the signal pins off too; what woke it and how it was lost is recorded. 0.6.1: rail power stays on in standby (charging). 0.6.0: only the quick menu gets the input while it is open (SWJOY_HOLD). 0.5.0: a wireless Joy-Con (fed by switchjoysvc) is part of the same gamepad */
#define PARAMS              L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\switchjoy\\Parameters"

/* Tegra210 blocks. */
#define PA_GPIO             0x6000D000u         /* 8 banks, 0x100 each */
#define PA_CAR              0x60006000u
#define PA_PINMUX           0x70003000u
#define PA_UART             0x70006000u         /* A, B 0x40, C 0x200 */
#define PA_PMC              0x7000E000u         /* the block starts at +0x400 */
#define PMC_NO_IOPOWER      0x444u
#define PMC_PWR_DET         0x448u
#define PMC_PWR_DET_VAL     0x4E4u              /* set: the group is supplied with 3.3 V */
#define PMC_GROUP_GPIO      (1u << 21)

/* Clock and reset. */
#define CAR_RST_L_SET       0x300u
#define CAR_RST_L_CLR       0x304u
#define CAR_RST_H_SET       0x308u
#define CAR_RST_H_CLR       0x30Cu
#define CAR_ENB_L_SET       0x320u
#define CAR_ENB_H_SET       0x328u
#define CAR_SRC_UARTB       0x17Cu
#define CAR_SRC_UARTC       0x1A0u
#define BIT_UARTB           (1u << 7)           /* L */
#define BIT_UARTC           (1u << 23)          /* H */
#define SRC_DIV_EN          (1u << 24)          /* the CAR clock is the 16x baud clock */

/* Pins (offsets in the pinmux block). */
#define PIN_SATA_LED        0x04Cu              /* PA5: 5 V from the battery (fan and rails) */
#define PIN_UART_TX(x)      (0x0E4u + 0x10u * (x))
#define PIN_UART_RX(x)      (0x0E8u + 0x10u * (x))
#define PIN_UART_RTS(x)     (0x0ECu + 0x10u * (x))
#define PIN_UART_CTS(x)     (0x0F0u + 0x10u * (x))
#define PIN_SPDIF_IN        0x1A4u              /* PCC3: 5 V to the left Joy-Con */
#define PIN_PE6             0x248u              /* left Joy-Con attached (on the TX line) */
#define PIN_PH6             0x250u              /* right Joy-Con attached */
#define PIN_PK3             0x260u              /* 5 V to the right Joy-Con */
#define PIN_INPUT           (1u << 6)
#define PIN_TRISTATE        (1u << 4)
#define PIN_PULL_DOWN       (1u << 2)
#define PIN_DRIVE_4X        (3u << 13)

/* GPIO: port number and pin. */
#define PORT_A              0u
#define PORT_D              3u
#define PORT_E              4u
#define PORT_G              6u
#define PORT_H              7u
#define PORT_K              10u
#define PORT_CC             28u
#define GPIO_CNF            0x00u
#define GPIO_OE             0x10u
#define GPIO_OUT            0x20u
#define GPIO_IN             0x30u
#define GPIO_MASKED         0x80u               /* mask in bits 15:8: no read-modify-write */

/* UART, in ULONG units. */
#define UART_THR            (0x00 / 4)
#define UART_IER            (0x04 / 4)
#define UART_FCR            (0x08 / 4)
#define UART_LCR            (0x0C / 4)
#define UART_MCR            (0x10 / 4)
#define UART_LSR            (0x14 / 4)
#define UART_MSR            (0x18 / 4)
#define UART_SPR            (0x1C / 4)
#define UART_IRDA_CSR       (0x20 / 4)
#define LSR_DR              0x01u
#define LSR_ERRORS          0x1Eu
#define LSR_THRE            0x20u
#define LSR_TMTY            0x40u
#define MCR_RTS             0x02u               /* set: do not send (hekate sets it except while it reads) */
#define MCR_RTS_EN          0x40u               /* RTS follows the receive FIFO */
#define INVERT_TXD          0x02u
#define INVERT_RTS          0x08u

/* Joy-Con. */
#define JC_HDR              12u                 /* 19 xx 03, size (2), cmd, subcmd, payload size (2), status, 2 crc */
#define JC_CMD_REPLY        0x94u
#define JC_CMD_HID          0x92u
#define JC_CMD_HANDSHAKE    0xA5u
#define JC_INFO             0x01u
#define JC_HID_CONNECT      0x10u
#define JC_HID_DISCONNECT   0x11u
#define JC_HID_RATE         0x12u
#define JC_BAUD             0x20u
#define JC_TYPE_L           0x01u
#define JC_TYPE_R           0x02u
#define JC_TYPE_HORI        0x20u
#define SUB_PAIR            0x01u               /* 1 + host address (last byte first), 2 get the key, 3 save */
#define SUB_POWER_STATE     0x06u
#define SUB_SPI_READ        0x10u
#define SUB_VIBRATION       0x48u
#define SUB_CHARGE          0x51u
#define CAL_FACTORY         0x603Du             /* left 9 bytes, right 9 bytes */
/* Bluetooth pairing: 95 22, checksum (2), host address (6, first byte first), key (16), ... Read only. */
#define PAIR_INFO           0x2000u             /* first byte 95 = in use, 00 = replaced */
#define COLOR_INFO          0x6050u             /* body RGB, buttons RGB */
#define PAIR_SIZE           0x26u               /* one place; the next one is used after it was replaced */
#define PAIR_PLACES         4u
#define PAIR_TAIL           0x1Au               /* 12 bytes: zeros, then what the host is: 68 Switch, 08 PC */
#define CAL_DONE            (2u + 2u * PAIR_PLACES)
#define PAIR_READ           0x1Au
#define CAL_USER            0x8010u             /* B2 A1 + left 9, B2 A1 + right 9 */

enum { ST_START, ST_HANDSHAKE, ST_INFO, ST_BAUD, ST_HID_OFF, ST_HID_ON, ST_READY };
enum { CHARGE_NONE, CHARGE_OFF, CHARGE_SUPPLY, CHARGE_SLOW };

typedef struct _JOY_CAL {
    USHORT Min[2], Center[2], Max[2];
    BOOLEAN Known;
} JOY_CAL;

typedef struct _JOY {
    BOOLEAN Left;
    ULONG Index;                                /* UART number: B = 1, C = 2 */
    volatile ULONG *Uart;
    BOOLEAN Detected, Connected, Powered, ChargeWaiting;
    UCHAR State, Type, PacketId, Battery, ChargeMode;
    UCHAR Mac[6];
    ULONG Buttons;                              /* 24 bits as in the report */
    USHORT Stick[2];
    JOY_CAL Cal;
    UCHAR ColorTries, Color[6];
    BOOLEAN ColorKnown;
    UCHAR CalStep, CalTries;                    /* steps 2..: the pairing places, two reads each */
    UCHAR PairStep, PairTries;                  /* 1..3 = the request being sent, 0 = none */
    BOOLEAN PairedNow;                          /* paired by us: the key of Windows is replaced */
    ULONG PairStatus;                           /* 1 done, 2 no radio address, 0x10n no answer to step n */
    BOOLEAN LinkWanted;                         /* "Link" = 1: give the key to Windows if it has none */
    ULONG KeyCheck, LinkStatus;                 /* 1 Windows has none, 2 same, 3 same reversed, 4 different */
    BOOLEAN PairRead[PAIR_PLACES], PairKeySet[PAIR_PLACES];               /* the key itself is not kept: it is a secret */
    UCHAR PairMagic[PAIR_PLACES][2], PairHost[PAIR_PLACES][6], PairHostKind[PAIR_PLACES];
    BOOLEAN VibrationOn, KeepPower;
    UCHAR FullCount, RumbleStop;
    ULONG RumbleSent;
    LONGLONG UpSince;
    ULONG WirelessSleeps;                       /* for this attachment, at most 3 */
    ULONG ShortLives, Sleeps;                   /* connections that ended within 6 s, in a row */
    /* 0.6.2: starts in a row that did not get through, and what is done about it */
    ULONG Silent, Cuts, PowerCycles, CutMs;     /* Cuts, CutMs: in this silence; PowerCycles: all */
    BOOLEAN ManualRts, Dark;                    /* Dark: power and signal pins are off */
    ULONG Msr, Answers3M;
    ULONG Lost, LostTime, LostSeconds, LostState;       /* state: battery, charge mode, KeepPower */
    ULONG Wokes, WokeTime, WokeHow, WokeCutMs;          /* how: way 0..2, starts before it << 8 */
    ULONG BatteryLog, BatteryTime;              /* the last 8 different levels, newest in the low digit */
    LONGLONG LastRx, NextRequest, NextDetect, NextInit, NextCharge;     /* us */
    UCHAR Rx[512];
    ULONG RxCount;
    /* record */
    ULONG Packets, Bytes, Skipped, LineErrors, TxTimeouts, Inits, Attaches, Best, ButtonsSeen, LastCmd, LsrSeen, RateWaitMs;
    USHORT StickMin[2], StickMax[2];
} JOY;

typedef struct _XPAD {
    USHORT Buttons;
    UCHAR Lt, Rt;
    SHORT Axis[4];
} XPAD;

typedef struct _JOY_DEVICE {
    WDFDEVICE Device;
    volatile UCHAR *Gpio, *Car, *Pin, *UartBase, *Pmc;
    PETHREAD Thread;
    KEVENT Stop, Fed;                           /* Fed: a wireless report came in */
    PEX_TIMER Timer;
    LONGLONG Freq;
    ULONG PadFixes, PadBefore;                  /* 0.6.3 */
    JOY Joy[2];                                 /* 0 left, 1 right: on the rails */
    JOY Air[2];                                 /* the same two without the rail; only input, battery and calibration */
    struct { UCHAR Data[49], Length; BOOLEAN New, Start; } AirIn[4];    /* two waiting reports per side, under XLock */
    VHFHANDLE Vhf;
    LONGLONG GoneSince;
    UCHAR LastReport[14];
    ULONG Reports, ReportErrors;
    BOOLEAN SafeMode, UseHid;
    ULONG RateMs;
    BOOLEAN KeepRail;                           /* 0.6.1: set by D0Exit for standby (not for removal) */
    /* XInput */
    KSPIN_LOCK XLock;
    WDFQUEUE GuideQueue;
    XPAD XPad;
    ULONG XPacket;
    BOOLEAN XPresent;
    LONG XLed, XRumble, XUnknown;
    WDFFILEOBJECT volatile XRumbleFile;
    LONG XCalls[32];
    /* The quick menu has the input for itself (under XLock) */
    WDFFILEOBJECT HoldFile;
    ULONG HoldPid, Holds;
    UCHAR Hold;                                 /* 0 no, 1 while HoldFile is open, 2 closed: until its buttons are let go */
    LONG HoldBlocked;                           /* answers that hid input */
} JOY_DEVICE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(JOY_DEVICE, JoyGet)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD JoyDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE JoyPrepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE JoyRelease;
EVT_WDF_DEVICE_D0_ENTRY JoyD0Entry;
EVT_WDF_DEVICE_D0_EXIT JoyD0Exit;
KSTART_ROUTINE JoyThread;

/* Declared in ntifs.h only. */
NTSYSAPI NTSTATUS NTAPI ZwWaitForSingleObject(HANDLE Handle, BOOLEAN Alertable, PLARGE_INTEGER Timeout);

/* ---------------------------------------------------------------- registry */

static VOID Put(PCWSTR Name, ULONG Value)
{
    (VOID)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, PARAMS, Name, REG_DWORD, &Value, sizeof(Value));
}

static VOID PutSide(const JOY *J, PCWSTR Name, ULONG Value)
{
    WCHAR full[40];
    if (NT_SUCCESS(RtlStringCbPrintfW(full, sizeof(full), L"%c_%s", J->Left ? L'L' : L'R', Name))) Put(full, Value);
}

static ULONG Get(PCWSTR Name, ULONG Default)
{
    RTL_QUERY_REGISTRY_TABLE table[2];
    ULONG value = Default;
    RtlZeroMemory(table, sizeof(table));
    table[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    table[0].Name = (PWSTR)Name;
    table[0].EntryContext = &value;
    table[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    if (!NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, PARAMS, table, NULL, NULL))) return Default;
    return value;
}

/* Writes the values to disk now, so they survive a hang. */
static VOID Flush(VOID)
{
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    HANDLE key;
    RtlInitUnicodeString(&path, PARAMS);
    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&key, KEY_WRITE, &oa))) {
        (VOID)ZwFlushKey(key);
        ZwClose(key);
    }
}

/* ---------------------------------------------------------------- hardware access */

static ULONG Rd(volatile UCHAR *Base, ULONG Offset) { return READ_REGISTER_ULONG((volatile ULONG *)(Base + Offset)); }
static VOID Wr(volatile UCHAR *Base, ULONG Offset, ULONG Value) { WRITE_REGISTER_ULONG((volatile ULONG *)(Base + Offset), Value); }
static ULONG Ur(const JOY *J, ULONG Reg) { return READ_REGISTER_ULONG(J->Uart + Reg); }
static VOID Uw(const JOY *J, ULONG Reg, ULONG Value) { WRITE_REGISTER_ULONG(J->Uart + Reg, Value); }

static ULONG GpioAddr(ULONG Port, ULONG Reg) { return (Port >> 2) * 0x100u + Reg + (Port & 3u) * 4u; }

static VOID GpioSet(JOY_DEVICE *D, ULONG Port, ULONG Pin, ULONG Reg, ULONG Value)
{
    Wr(D->Gpio, GpioAddr(Port, Reg) + GPIO_MASKED, (1u << (Pin + 8u)) | ((Value & 1u) << Pin));
}

static ULONG GpioRead(JOY_DEVICE *D, ULONG Port, ULONG Pin)
{
    return (Rd(D->Gpio, GpioAddr(Port, GPIO_IN)) >> Pin) & 1u;
}

static VOID GpioInput(JOY_DEVICE *D, ULONG Port, ULONG Pin)
{
    GpioSet(D, Port, Pin, GPIO_OE, 0u);
    GpioSet(D, Port, Pin, GPIO_CNF, 1u);
}

static VOID GpioOutput(JOY_DEVICE *D, ULONG Port, ULONG Pin, ULONG Value)
{
    GpioSet(D, Port, Pin, GPIO_OUT, Value);
    GpioSet(D, Port, Pin, GPIO_OE, 1u);
    GpioSet(D, Port, Pin, GPIO_CNF, 1u);
}

static LONGLONG NowUs(const JOY_DEVICE *D)
{
    const LONGLONG t = KeQueryPerformanceCounter(NULL).QuadPart;
    return (t / D->Freq) * 1000000ll + (t % D->Freq) * 1000000ll / D->Freq;
}

static VOID SpinUs(const JOY_DEVICE *D, ULONG Us)
{
    const LONGLONG end = NowUs(D) + Us;
    while (NowUs(D) < end) YieldProcessor();
}

/* Sleeps without the 15.6 ms steps of the normal timer. TRUE: the driver is stopping. */
static BOOLEAN SleepUs(JOY_DEVICE *D, LONGLONG Us)
{
    PVOID objects[2];
    if (Us < 100) Us = 100;
    if (D->Timer == NULL) {
        LARGE_INTEGER t;
        t.QuadPart = -Us * 10;
        return KeWaitForSingleObject(&D->Stop, Executive, KernelMode, FALSE, &t) == STATUS_SUCCESS;
    }
    objects[0] = &D->Stop;
    objects[1] = D->Timer;
    (VOID)ExSetTimer(D->Timer, -Us * 10, 0, NULL);
    return KeWaitForMultipleObjects(2, objects, WaitAny, Executive, KernelMode, FALSE, NULL, NULL) == STATUS_WAIT_0;
}

/* The same, but a wireless report ends it early. */
static BOOLEAN SleepOrFed(JOY_DEVICE *D, LONGLONG Us)
{
    PVOID objects[3] = { &D->Stop, &D->Fed, D->Timer };
    LARGE_INTEGER t;
    if (Us < 100) Us = 100;
    t.QuadPart = -Us * 10;
    if (D->Timer != NULL) (VOID)ExSetTimer(D->Timer, t.QuadPart, 0, NULL);
    return KeWaitForMultipleObjects(D->Timer != NULL ? 3u : 2u, objects, WaitAny, Executive, KernelMode, FALSE, D->Timer != NULL ? NULL : &t, NULL) == STATUS_WAIT_0;
}

/* ---------------------------------------------------------------- UART */

static VOID UartSend(JOY_DEVICE *D, JOY *J, const UCHAR *Data, ULONG Length)
{
    const LONGLONG limit = NowUs(D) + 5000;
    ULONG i;
    for (i = 0; i < Length; ++i) {
        while (!(Ur(J, UART_LSR) & LSR_THRE))
            if (NowUs(D) > limit) { J->TxTimeouts++; return; }
        Uw(J, UART_THR, Data[i]);
    }
    while (!(Ur(J, UART_LSR) & LSR_TMTY))
        if (NowUs(D) > limit) { J->TxTimeouts++; return; }
}

/* Seconds since 1970, for the record. */
static ULONG UnixTime(VOID)
{
    LARGE_INTEGER t;
    KeQuerySystemTime(&t);
    return (ULONG)((t.QuadPart - 116444736000000000ll) / 10000000);
}

/* Moves what has arrived to Rx; ends when nothing came for IdleUs. */
static VOID UartReceive(JOY_DEVICE *D, JOY *J, ULONG IdleUs)
{
    const LONGLONG limit = NowUs(D) + 4000;
    LONGLONG idle = NowUs(D) + IdleUs;
    if (J->ManualRts) Uw(J, UART_MCR, 0u);
    while (NowUs(D) < limit) {
        const ULONG lsr = Ur(J, UART_LSR);
        if (lsr & LSR_ERRORS) { J->LineErrors++; J->LsrSeen |= lsr & LSR_ERRORS; }
        if (lsr & LSR_DR) {
            const UCHAR c = (UCHAR)Ur(J, UART_THR);
            if (J->RxCount < sizeof(J->Rx)) J->Rx[J->RxCount++] = c;
            J->Bytes++;
            idle = NowUs(D) + IdleUs;
        } else if (NowUs(D) > idle) {
            break;
        }
    }
    if (J->ManualRts) Uw(J, UART_MCR, MCR_RTS);
}

static VOID UartInit(JOY_DEVICE *D, JOY *J, ULONG Baud)
{
    const ULONG source = J->Left ? CAR_SRC_UARTC : CAR_SRC_UARTB;
    ULONG i;
    /* PLLP 408 MHz / 25.5 = 16 x 1 Mbaud, / 8.5 = 16 x 3 Mbaud; the UART's own divisor is 1. */
    Wr(D->Car, source, SRC_DIV_EN | (Baud == 3000000u ? 15u : 49u));
    (VOID)Rd(D->Car, source);
    SpinUs(D, 5);
    Uw(J, UART_IER, 0u);
    Uw(J, UART_LCR, 0x83u);
    Uw(J, UART_THR, 1u);
    Uw(J, UART_IER, 0u);
    Uw(J, UART_LCR, Baud > 1000000u ? 0x07u : 0x03u);       /* two stop bits at 3 Mbaud */
    (VOID)Ur(J, UART_SPR);
    Uw(J, UART_FCR, 1u);
    (VOID)Ur(J, UART_SPR);
    SpinUs(D, 20);
    Uw(J, UART_MCR, 0u);
    SpinUs(D, 96);
    Uw(J, UART_FCR, 7u);
    Uw(J, UART_IRDA_CSR, INVERT_TXD | INVERT_RTS);
    if (Baud != 1000000u) J->ManualRts = FALSE;
    Uw(J, UART_MCR, J->ManualRts ? MCR_RTS : MCR_RTS_EN);
    (VOID)Ur(J, UART_SPR);
    SpinUs(D, 20);
    for (i = 0; i < 64u && (Ur(J, UART_LSR) & LSR_DR); ++i) (VOID)Ur(J, UART_THR);
    J->RxCount = 0;
}

/* 0.6.3: hekate, regulator_5v_enable: the GPIO pads have their supply and it is 1.8 V. PK3 (power of the right
 * Joy-Con) and PH6 are in this group, the left one's are not. Nobody else does it on the way to Windows. */
static VOID GpioPads(JOY_DEVICE *D)
{
    const ULONG off = Rd(D->Pmc, PMC_NO_IOPOWER), v33 = Rd(D->Pmc, PMC_PWR_DET_VAL);
    if ((off & PMC_GROUP_GPIO) == 0u && (v33 & PMC_GROUP_GPIO) == 0u) return;
    if (D->PadFixes++ == 0u) D->PadBefore = v33;
    if (off & PMC_GROUP_GPIO) Wr(D->Pmc, PMC_NO_IOPOWER, off & ~PMC_GROUP_GPIO);
    Wr(D->Pmc, PMC_PWR_DET, Rd(D->Pmc, PMC_PWR_DET) | PMC_GROUP_GPIO);
    Wr(D->Pmc, PMC_PWR_DET_VAL, v33 & ~PMC_GROUP_GPIO);
    (VOID)Rd(D->Pmc, PMC_PWR_DET_VAL);
}

static VOID JoyPower(JOY_DEVICE *D, JOY *J, BOOLEAN On)
{
    if (On) GpioPads(D);
    if (J->Left) {
        if (On) Wr(D->Pin, PIN_SPDIF_IN, PIN_PULL_DOWN | 1u);
        GpioOutput(D, PORT_CC, 3u, On);
    } else {
        if (On) Wr(D->Pin, PIN_PK3, PIN_DRIVE_4X | PIN_PULL_DOWN | 2u);
        GpioOutput(D, PORT_K, 3u, On);
    }
    J->Powered = On;
}

/* 0.6.2: power off and nothing on the signal pins that could keep the Joy-Con half alive; and back. */
static VOID Dark(JOY_DEVICE *D, JOY *J, BOOLEAN On)
{
    if (On) {
        JoyPower(D, J, FALSE);
        Uw(J, UART_MCR, 0u);
        Wr(D->Pin, PIN_UART_TX(J->Index), PIN_TRISTATE | PIN_PULL_DOWN);
        Wr(D->Pin, PIN_UART_RTS(J->Index), PIN_TRISTATE | PIN_PULL_DOWN);
    } else {
        Wr(D->Pin, PIN_UART_TX(J->Index), 0u);
        Wr(D->Pin, PIN_UART_RTS(J->Index), 0u);
        JoyPower(D, J, TRUE);
    }
    J->Dark = On;
}

static VOID HwStart(JOY_DEVICE *D)
{
    const ULONG pa5 = (Rd(D->Gpio, GpioAddr(PORT_A, GPIO_OUT)) >> 5) & 1u;
    ULONG i;
    Put(L"Pa5Before", pa5);
    if (pa5 == 0u) {                            /* 5 V for the fan and the rails: UEFI has it on already (R366) */
        Wr(D->Pin, PIN_SATA_LED, 1u);
        GpioOutput(D, PORT_A, 5u, 1u);
    }
    for (i = 0; i < 2u; ++i) JoyPower(D, &D->Joy[i], TRUE);
    /* "Attached" inputs; they share the TX lines. */
    Wr(D->Pin, PIN_PE6, PIN_INPUT | PIN_TRISTATE);
    Wr(D->Pin, PIN_PH6, PIN_INPUT | PIN_TRISTATE);
    GpioInput(D, PORT_E, 6u);
    GpioInput(D, PORT_H, 6u);
    for (i = 1; i <= 2u; ++i) {
        Wr(D->Pin, PIN_UART_TX(i), 0u);
        Wr(D->Pin, PIN_UART_RX(i), PIN_INPUT | PIN_TRISTATE);
        Wr(D->Pin, PIN_UART_RTS(i), 0u);
        Wr(D->Pin, PIN_UART_CTS(i), PIN_INPUT | PIN_TRISTATE);
    }
    for (i = 0; i < 4u; ++i) {
        GpioSet(D, PORT_G, i, GPIO_CNF, 0u);        /* B: TX G0, RX G1, RTS G2, CTS G3 */
        GpioSet(D, PORT_D, i + 1u, GPIO_CNF, 0u);   /* C: TX D1, RX D2, RTS D3, CTS D4 */
    }

    /* Clocks before the first UART register: an unclocked block hangs the bus. */
    Wr(D->Car, CAR_RST_L_SET, BIT_UARTB);
    Wr(D->Car, CAR_RST_H_SET, BIT_UARTC);
    Wr(D->Car, CAR_SRC_UARTB, SRC_DIV_EN | 49u);
    Wr(D->Car, CAR_SRC_UARTC, SRC_DIV_EN | 49u);
    Wr(D->Car, CAR_ENB_L_SET, BIT_UARTB);
    Wr(D->Car, CAR_ENB_H_SET, BIT_UARTC);
    (VOID)Rd(D->Car, CAR_ENB_H_SET);
    SpinUs(D, 5);
    Wr(D->Car, CAR_RST_L_CLR, BIT_UARTB);
    Wr(D->Car, CAR_RST_H_CLR, BIT_UARTC);
    (VOID)Rd(D->Car, CAR_RST_H_CLR);
    SpinUs(D, 10);
}

/* An attached Joy-Con pulls the TX line low. Only while nothing is being sent. */
static VOID Detect(JOY_DEVICE *D, JOY *J)
{
    const ULONG port = J->Left ? PORT_D : PORT_G, pin = J->Left ? 1u : 0u, sense = J->Left ? PORT_E : PORT_H;
    Wr(D->Pin, PIN_UART_TX(J->Index), PIN_INPUT);
    GpioInput(D, port, pin);
    SpinUs(D, 20);
    (VOID)GpioRead(D, sense, 6u);               /* the first read returns the latched level */
    J->Detected = GpioRead(D, sense, 6u) == 0u;
    Wr(D->Pin, PIN_UART_TX(J->Index), 0u);
    GpioSet(D, port, pin, GPIO_CNF, 0u);
    SpinUs(D, 20);
}

/* ---------------------------------------------------------------- Joy-Con protocol */

static const UCHAR CmdWake[] = { 0xA1, 0xA2, 0xA3, 0xA4 };
static const UCHAR CmdHandshake[] = { 0x19, 0x01, 0x03, 0x07, 0x00, 0xA5, 0x02, 0x01, 0x7E, 0x00, 0x00, 0x00 };
static const UCHAR CmdInfo[] = { 0x19, 0x01, 0x03, 0x07, 0x00, 0x91, 0x01, 0x00, 0x00, 0x00, 0x00, 0x24 };
static const UCHAR CmdBaud3M[] = { 0x19, 0x01, 0x03, 0x0F, 0x00, 0x91, 0x20, 0x08, 0x00, 0x00, 0xBD, 0xB1,
                                   0xC0, 0xC6, 0x2D, 0x00, 0x00, 0x00, 0x00, 0x00 };
static const UCHAR CmdHidOff[] = { 0x19, 0x01, 0x03, 0x07, 0x00, 0x91, 0x11, 0x00, 0x00, 0x00, 0x00, 0x0E };
static const UCHAR CmdHidOn[] = { 0x19, 0x01, 0x03, 0x07, 0x00, 0x91, 0x10, 0x00, 0x00, 0x00, 0x00, 0x3D };
static const UCHAR CmdRate15[] = { 0x19, 0x01, 0x03, 0x0B, 0x00, 0x91, 0x12, 0x04, 0x00, 0x00, 0x12, 0xA6, 0x0F, 0x00, 0x00, 0x00 };
static const UCHAR CmdRate5[] = { 0x19, 0x01, 0x03, 0x0B, 0x00, 0x91, 0x12, 0x04, 0x00, 0x00, 0x0E, 0xD5, 0x05, 0x00, 0x00, 0x00 };
static const UCHAR CmdStatus[] = { 0x19, 0x01, 0x03, 0x08, 0x00, 0x92, 0x00, 0x01, 0x00, 0x00, 0x69, 0x2D, 0x1F };

static VOID SendSub(JOY_DEVICE *D, JOY *J, UCHAR Sub, const UCHAR *Data, ULONG Length)
{
    static const UCHAR quiet[8] = { 0x00, 0x01, 0x40, 0x40, 0x00, 0x01, 0x40, 0x40 };
    UCHAR p[JC_HDR + 11 + 38];
    const ULONG size = 11u + Length;
    if (Length > 38u) return;
    RtlZeroMemory(p, sizeof(p));
    p[0] = 0x19; p[1] = 0x01; p[2] = 0x03;
    p[3] = (UCHAR)(7u + size);
    p[5] = JC_CMD_HID;
    p[7] = (UCHAR)size;
    p[JC_HDR] = 0x01;
    p[JC_HDR + 1] = J->PacketId++ & 0x0Fu;
    RtlCopyMemory(p + JC_HDR + 2, quiet, sizeof(quiet));
    p[JC_HDR + 10] = Sub;
    if (Length != 0u) RtlCopyMemory(p + JC_HDR + 11, Data, Length);
    UartSend(D, J, p, JC_HDR + size);
}

/* One vibration band: motor speed 0..255 to the logarithmic scale 0..100 of the Joy-Con
 * (100 = amplitude 1.0, the highest safe one). */
static ULONG RumbleLevel(ULONG Speed)
{
    static const UCHAR table[9] = { 0, 17, 36, 55, 68, 78, 87, 94, 100 };
    const ULONG at = Speed * 8u, step = at / 255u, rest = at % 255u;
    if (step >= 8u) return table[8];
    return table[step] + (table[step + 1u] - table[step]) * rest / 255u;
}

/* The four bytes for one side of a Joy-Con. */
static VOID RumbleBytes(ULONG Motors, UCHAR *R)
{
    const ULONG low = RumbleLevel((Motors >> 8) & 0xFFu), high = RumbleLevel(Motors & 0xFFu);
    R[0] = 0x00;
    R[1] = (UCHAR)(0x01u + 2u * high);
    R[2] = (UCHAR)(0x40u | ((low & 1u) ? 0x80u : 0u));
    R[3] = (UCHAR)(0x40u + low / 2u);
}

/* Output report 0x10: low motor = 160 Hz band, high motor = 320 Hz band, on both Joy-Cons. */
static VOID SendRumble(JOY_DEVICE *D, JOY *J, ULONG Motors)
{
    UCHAR p[JC_HDR + 10];
    RtlZeroMemory(p, sizeof(p));
    p[0] = 0x19; p[1] = 0x01; p[2] = 0x03;
    p[3] = 7u + 10u;
    p[5] = JC_CMD_HID;
    p[7] = 10u;
    p[JC_HDR] = 0x10;
    p[JC_HDR + 1] = J->PacketId++ & 0x0Fu;
    RumbleBytes(Motors, p + JC_HDR + 2);
    RumbleBytes(Motors, p + JC_HDR + 6);
    UartSend(D, J, p, sizeof(p));
    J->RumbleSent++;
}

static VOID Stick(const UCHAR *P, USHORT *V)
{
    V[0] = (USHORT)(P[0] | ((P[1] & 0x0Fu) << 8));
    V[1] = (USHORT)((P[1] >> 4) | (P[2] << 4));
}

/* 9 bytes: left = above centre, centre, below centre; right = centre, below, above. */
static VOID TakeCalibration(JOY *J, const UCHAR *P)
{
    USHORT v[3][2];
    JOY_CAL c;
    ULONG a;
    for (a = 0; a < 3u; ++a) Stick(P + 3u * a, v[a]);
    for (a = 0; a < 2u; ++a) {
        const ULONG up = J->Left ? v[0][a] : v[2][a];
        const ULONG mid = J->Left ? v[1][a] : v[0][a];
        const ULONG down = J->Left ? v[2][a] : v[1][a];
        if (mid < 0x400u || mid > 0xC00u || up < 0x100u || up > 0xA00u || down < 0x100u || down > 0xA00u) return;
        c.Center[a] = (USHORT)mid;
        c.Max[a] = (USHORT)min(0xFFFu, mid + up);
        c.Min[a] = (USHORT)(mid > down ? mid - down : 0u);
    }
    c.Known = TRUE;
    J->Cal = c;
}

static VOID TakeInput(JOY *J, const UCHAR *P)
{
    const ULONG mask = J->Left ? 0x00FF2900u : 0x000056FFu;     /* bits that belong to this side */
    ULONG a;
    J->Battery = P[2] >> 4;
    if ((J->BatteryLog & 15u) != J->Battery || J->BatteryTime == 0u) {
        J->BatteryLog = (J->BatteryLog << 4) | J->Battery;
        J->BatteryTime = UnixTime();
    }
    J->Buttons = (P[3] | ((ULONG)P[4] << 8) | ((ULONG)P[5] << 16)) & mask;
    J->ButtonsSeen |= J->Buttons;
    Stick(P + (J->Left ? 6 : 9), J->Stick);
    for (a = 0; a < 2u; ++a) {
        J->StickMin[a] = min(J->StickMin[a], J->Stick[a]);
        J->StickMax[a] = max(J->StickMax[a], J->Stick[a]);
    }
}

/* The address switchbt gives the radio, first byte first. */
static BOOLEAN HostAddress(UCHAR *Host)
{
    RTL_QUERY_REGISTRY_TABLE table[2];
    ULONG suffix = 0xFFFFFFFFu;
    RtlZeroMemory(table, sizeof(table));
    table[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    table[0].Name = L"AddressSuffix";
    table[0].EntryContext = &suffix;
    table[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    if (!NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, L"switchbt\\Parameters", table, NULL, NULL)) ||
        suffix == 0xFFFFFFFFu) return FALSE;
    Host[0] = 0x98; Host[1] = 0xB6; Host[2] = 0xE9;
    Host[3] = (UCHAR)(suffix >> 16); Host[4] = (UCHAR)(suffix >> 8); Host[5] = (UCHAR)suffix;
    return TRUE;
}

/* The Joy-Con is paired with this Windows: compares its key with the one Windows keeps for it, and stores it
 * there when asked and Windows has none. The key is never recorded or shown. PASSIVE (the thread). */
static VOID CheckKey(JOY *J, const UCHAR *Host, const UCHAR *Key16)
{
    WCHAR path[128], name[16];
    UNICODE_STRING pathString, nameString;
    OBJECT_ATTRIBUTES oa;
    HANDLE key;
    ULONG got = 0, i;
    NTSTATUS status;
    struct { KEY_VALUE_PARTIAL_INFORMATION Info; UCHAR More[32]; } value;
    const BOOLEAN store = J->LinkWanted;
    UCHAR reversed[16], own[6];

    if (!HostAddress(own) || !RtlEqualMemory(own, Host, sizeof(own))) return;               /* another console */

    J->LinkWanted = FALSE;
    (VOID)RtlStringCbPrintfW(path, sizeof(path),
        L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\BTHPORT\\Parameters\\Keys\\%02x%02x%02x%02x%02x%02x",
        own[0], own[1], own[2], own[3], own[4], own[5]);
    (VOID)RtlStringCbPrintfW(name, sizeof(name), L"%02x%02x%02x%02x%02x%02x",
        J->Mac[0], J->Mac[1], J->Mac[2], J->Mac[3], J->Mac[4], J->Mac[5]);
    RtlInitUnicodeString(&pathString, path);
    RtlInitUnicodeString(&nameString, name);
    InitializeObjectAttributes(&oa, &pathString, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    status = ZwOpenKey(&key, store ? KEY_READ | KEY_WRITE : KEY_READ, &oa);
    if (!NT_SUCCESS(status)) {
        J->KeyCheck = 1u;
        if (store) J->LinkStatus = (ULONG)status;
        return;
    }
    for (i = 0; i < 16u; ++i) reversed[i] = Key16[15u - i];
    RtlZeroMemory(&value, sizeof(value));
    status = ZwQueryValueKey(key, &nameString, KeyValuePartialInformation, &value, sizeof(value), &got);
    if (!NT_SUCCESS(status) || value.Info.DataLength != 16u || (store && J->PairedNow)) {
        J->KeyCheck = 1u;
        if (store && (status == STATUS_OBJECT_NAME_NOT_FOUND || J->PairedNow)) {
            /* the order seen on this machine by the comparison; without one, reversed */
            status = ZwSetValueKey(key, &nameString, 0, REG_BINARY, Get(L"KeyOrder", 3u) == 2u ? (PVOID)Key16 : reversed, 16u);
            J->LinkStatus = NT_SUCCESS(status) ? 1u : (ULONG)status;
            if (NT_SUCCESS(status)) J->PairedNow = FALSE;
            (VOID)ZwFlushKey(key);
        } else if (store) {
            J->LinkStatus = NT_SUCCESS(status) ? (ULONG)STATUS_OBJECT_TYPE_MISMATCH : (ULONG)status;
        }
    } else {
        J->KeyCheck = RtlEqualMemory(value.Info.Data, Key16, 16) ? 2u : RtlEqualMemory(value.Info.Data, reversed, 16) ? 3u : 4u;
        if (J->KeyCheck != 4u) Put(L"KeyOrder", J->KeyCheck);
        if (store) J->LinkStatus = 2u;          /* Windows has a key already: left alone */
    }
    RtlSecureZeroMemory(&value, sizeof(value));
    RtlSecureZeroMemory(reversed, sizeof(reversed));
    ZwClose(key);
}

static VOID TakeHid(JOY *J, const UCHAR *H, ULONG Length)
{
    ULONG addr;
    if (Length < 12u || (H[0] != 0x30u && H[0] != 0x21u)) return;
    TakeInput(J, H);
    if (J->State == ST_HID_ON) {                /* input without an answer to the report rate */
        J->State = ST_READY;
        J->Connected = TRUE;
    }
    if (H[0] != 0x21u || Length < 15u) return;
    if (H[14] == SUB_CHARGE) J->ChargeWaiting = FALSE;
    if (H[14] == SUB_PAIR && (H[13] & 0x80u) != 0u && J->PairStep != 0u && J->PairTries != 0u && (J->PairStep == 3u || H[15] == J->PairStep)) {
        J->PairTries = 0;                       /* the key is read from its memory below, like after any pairing */
        if (++J->PairStep > 3u) {
            J->PairStep = 0;
            J->PairStatus = 1u;
            J->PairedNow = J->LinkWanted = TRUE;
            J->NextRequest += 1000000;          /* let it finish writing before the read */
            J->CalStep = 2;
            J->CalTries = 0;
        }
    }
    if (H[14] != SUB_SPI_READ || Length < 20u) return;
    addr = H[15] | ((ULONG)H[16] << 8) | ((ULONG)H[17] << 16) | ((ULONG)H[18] << 24);
    if (addr == COLOR_INFO && Length >= 26u) {
        RtlCopyMemory(J->Color, H + 20, sizeof(J->Color));
        J->ColorKnown = TRUE;
    } else if (addr == CAL_FACTORY && Length >= 38u && J->CalStep == 0u) {
        TakeCalibration(J, H + 20 + (J->Left ? 0 : 9));
        J->CalStep = 1;
        J->CalTries = 0;
    } else if (addr == CAL_USER && Length >= 42u && J->CalStep == 1u) {
        const UCHAR *c = H + 20 + (J->Left ? 0 : 11);
        if (c[0] == 0xB2u && c[1] == 0xA1u) TakeCalibration(J, c + 2);
        J->CalStep = 2;
        J->CalTries = 0;
    } else if (J->CalStep >= 2u && J->CalStep < CAL_DONE && ((J->CalStep - 2u) & 1u) != 0u) {
        const ULONG k = (J->CalStep - 2u) / 2u;
        if (addr != PAIR_INFO + PAIR_SIZE * k + PAIR_TAIL || Length < 32u) return;
        J->PairHostKind[k] = H[20 + 10];
        J->CalStep++;
        J->CalTries = 0;
    } else if (J->CalStep >= 2u && J->CalStep < CAL_DONE && Length >= 20u + PAIR_READ &&
               addr == PAIR_INFO + PAIR_SIZE * ((J->CalStep - 2u) / 2u)) {
        const UCHAR *c = H + 20;
        const ULONG k = (J->CalStep - 2u) / 2u;
        UCHAR any = 0, all = 0xFFu;
        ULONG i;
        for (i = 10; i < PAIR_READ; ++i) { any |= c[i]; all &= c[i]; }
        J->PairMagic[k][0] = c[0];
        J->PairMagic[k][1] = c[1];
        RtlCopyMemory(J->PairHost[k], c + 4, sizeof(J->PairHost[k]));
        J->PairKeySet[k] = any != 0u && all != 0xFFu;
        J->PairRead[k] = TRUE;
        if (c[0] == 0x95u && c[1] == 0x22u && J->PairKeySet[k]) CheckKey(J, c + 4, c + 10);
        if (c[0] == 0xFFu) {                    /* never written: nothing behind it either */
            for (i = k + 1u; i < PAIR_PLACES; ++i) J->PairRead[i] = FALSE;
            J->CalStep = CAL_DONE;
            return;
        }
        J->CalStep++;
        J->CalTries = 0;
    }
}

static VOID Packet(JOY_DEVICE *D, JOY *J, const UCHAR *P, ULONG Size)
{
    const UCHAR *h = P + JC_HDR;
    const ULONG n = Size - JC_HDR;
    J->Packets++;
    J->LastRx = NowUs(D);
    J->LastCmd = ((ULONG)P[5] << 16) | ((ULONG)P[6] << 8) | P[9];
    if (P[5] == JC_CMD_HANDSHAKE) {
        if (J->State == ST_START) J->State = ST_HANDSHAKE;
    } else if (P[5] == JC_CMD_HID) {
        TakeHid(J, h, n);
    } else if (P[5] == JC_CMD_REPLY) {
        if (P[6] == JC_INFO && P[9] == 0u && n >= 7u) {
            ULONG i;
            J->Type = h[0];
            for (i = 0; i < 6u; ++i) J->Mac[i] = h[6u - i];
            J->State = ST_INFO;
        } else if (P[6] == JC_BAUD && P[9] == 0u) {
            J->State = ST_BAUD;
        } else if (P[6] == JC_HID_DISCONNECT && P[9] == 0x0Fu) {
            J->State = ST_HID_OFF;
        } else if (P[6] == JC_HID_CONNECT && P[9] == 0u) {
            J->State = ST_HID_ON;
        } else if (P[6] == JC_HID_RATE) {
            J->State = ST_READY;
            J->Connected = TRUE;
        }
    }
}

/* Cuts Rx into packets (19 81 03, size) and keeps an unfinished one for the next time. */
static VOID Parse(JOY_DEVICE *D, JOY *J)
{
    ULONG at = 0;
    while (J->RxCount - at >= 5u) {
        const UCHAR *p = J->Rx + at;
        const ULONG size = 5u + p[3] + ((ULONG)p[4] << 8);
        if (p[0] != 0x19u || p[1] != 0x81u || p[2] != 0x03u || size < JC_HDR || size > 256u) {
            J->Skipped++;
            at++;
            continue;
        }
        if (J->RxCount - at < size) break;
        Packet(D, J, p, size);
        at += size;
    }
    if (at != 0u) {
        RtlMoveMemory(J->Rx, J->Rx + at, J->RxCount - at);
        J->RxCount -= at;
    }
    if (J->RxCount == sizeof(J->Rx)) J->RxCount = 0;
}

/* Sends a command and waits for the state it leads to. */
static BOOLEAN Step(JOY_DEVICE *D, JOY *J, const UCHAR *Cmd, ULONG Length, UCHAR Want, ULONG Tries, ULONG WaitMs)
{
    while (Tries-- != 0u) {
        ULONG i;
        if (Want == ST_HANDSHAKE) {
            UartSend(D, J, CmdWake, sizeof(CmdWake));
            UartReceive(D, J, 250u);
            J->RxCount = 0;
        }
        UartSend(D, J, Cmd, Length);
        for (i = 0; i < WaitMs; ++i) {
            if (SleepUs(D, 1000)) return FALSE;
            UartReceive(D, J, 60u);
            Parse(D, J);
            if (J->State >= Want) {
                J->Best = max(J->Best, J->State);
                return TRUE;
            }
        }
    }
    return FALSE;
}

static VOID Connect(JOY_DEVICE *D, JOY *J)
{
    LONGLONG sent;
    ULONG way;
    J->Inits++;
    J->State = ST_START;
    J->Connected = FALSE;
    J->Type = 0;
    J->Buttons = 0;
    J->ChargeMode = CHARGE_NONE;
    J->ChargeWaiting = FALSE;
    J->CalStep = J->CalTries = 0;
    J->KeyCheck = 0;                            /* maybe another Joy-Con than before */
    J->ColorKnown = FALSE;
    J->ColorTries = 0;
    J->PairStep = 0;
    RtlZeroMemory(J->PairRead, sizeof(J->PairRead));
    J->VibrationOn = FALSE;
    J->FullCount = J->RumbleStop = 0;
    J->Cal.Known = FALSE;
    J->ManualRts = FALSE;
    /* 0.6.2: the right Joy-Con went silent in standby and stayed so for 22 h and over restarts with the rail power
     * switched on; hekate reached it at once (2026-12-22). See GpioPads. An empty battery needs time with the power
     * on, so the power cuts are rare; between them hekate's way of handling RTS (way 1) and a look whether it
     * still listens at 3 Mbaud (way 2). */
    if (J->Dark) {
        Dark(D, J, FALSE);
        J->NextInit = NowUs(D) + 300000;
        return;
    }
    if (J->Silent >= 150u * (J->Cuts + 1u)) {   /* about every 5 minutes */
        J->CutMs = 5000u;
        J->Cuts++;
        J->PowerCycles++;
        Dark(D, J, TRUE);
        J->NextInit = NowUs(D) + (LONGLONG)J->CutMs * 1000;
        J->NextDetect = J->NextInit + 200000;   /* the test for "attached" would switch the pin on */
        return;
    }
    way = J->Silent++ % 3u;
    if (!J->Powered) JoyPower(D, J, TRUE);
    else GpioPads(D);
    if (way == 2u) {
        const ULONG packets = J->Packets;
        UartInit(D, J, 3000000u);
        (VOID)Step(D, J, CmdHidOff, sizeof(CmdHidOff), ST_HID_OFF, 5, 6);
        J->State = ST_START;
        J->Connected = FALSE;
        if (J->Packets == packets) return;
        J->Answers3M++;
        J->NextInit = NowUs(D) + 2500000;       /* now it can drop the old connection */
        return;
    }
    J->ManualRts = way == 1u;
    UartInit(D, J, 1000000u);
    if (!Step(D, J, CmdHandshake, sizeof(CmdHandshake), ST_HANDSHAKE, 10, 5)) { J->Msr = Ur(J, UART_MSR); return; }
    if (J->Silent > 3u) {
        J->Wokes++;
        J->WokeTime = UnixTime();
        J->WokeHow = way | (J->Silent << 8);
        J->WokeCutMs = J->CutMs;
    }
    if (!Step(D, J, CmdInfo, sizeof(CmdInfo), ST_INFO, 3, 4)) return;
    if ((J->Type & (JC_TYPE_L | JC_TYPE_R)) == 0u || (J->Type & JC_TYPE_HORI) != 0u) return;    /* Hori pads: later */
    if (Step(D, J, CmdBaud3M, sizeof(CmdBaud3M), ST_BAUD, 1, 4)) {
        UartInit(D, J, 3000000u);
        if (!Step(D, J, CmdHidOff, sizeof(CmdHidOff), ST_HID_OFF, 10, 6)) return;
    }
    if (!Step(D, J, CmdHidOn, sizeof(CmdHidOn), ST_HID_ON, 2, 4)) return;
    sent = NowUs(D);
    if (Step(D, J, D->RateMs == 5u ? CmdRate5 : CmdRate15, sizeof(CmdRate15), ST_READY, 1, 150))
        J->RateWaitMs = (ULONG)((NowUs(D) - sent) / 1000);
    else {
        J->RateWaitMs = 0xFFFFu;
        if (!Step(D, J, CmdStatus, sizeof(CmdStatus), ST_READY, 20, 15)) return;
    }
    J->Silent = J->Cuts = J->CutMs = 0;
    J->NextRequest = J->UpSince = NowUs(D);
    J->NextCharge = J->NextRequest + 3000000;   /* the battery level settles first */
    /* Attached while its wireless side is on, a Joy-Con answers for a moment and falls silent, again and
     * again, until it was turned off once (0.2.4 on hardware). Do that here: sleep, then a new start. */
    /* Used wirelessly until now ("Wireless", written by switchjoysvc: 1 left, 2 right) it drops the link at the
     * first words on the rail, falls silent 2 s later and calls Windows again, over and over. Sent to sleep at
     * once it starts afresh and stays on the rail. */
    if (J->ShortLives >= 1u || (J->WirelessSleeps < 3u && (Get(L"Wireless", 0u) & (J->Left ? 1u : 2u)) != 0u)) {
        J->WirelessSleeps++;
        const UCHAR sleep = 0u;
        J->ShortLives = 0;
        J->Sleeps++;
        SendSub(D, J, SUB_POWER_STATE, &sleep, 1u);
        J->Connected = FALSE;
        J->State = ST_START;
    }
}

/* hekate's rule: slow charge when low, supply only in the middle, rail power off when full. */
static BOOLEAN Charge(JOY_DEVICE *D, JOY *J, LONGLONG Now)
{
    const UCHAR level = J->Battery >> 1;
    UCHAR mode = J->ChargeMode, value;
    if (Now < J->NextCharge) return FALSE;
    J->NextCharge = Now + 5000000;
    /* An empty battery can read "full" for a moment after the power came on (0.2.0 on hardware). */
    if (level < 4u) J->FullCount = 0;
    else if (J->FullCount < 6u) J->FullCount++;
    if (mode == CHARGE_NONE) {
        mode = level <= 2u ? CHARGE_SLOW : CHARGE_SUPPLY;
    } else if (!J->ChargeWaiting) {             /* no answer to the last one: send it again */
        if (level <= 2u) mode = CHARGE_SLOW;
        else if (level >= 4u) { if (J->FullCount >= 6u && !J->KeepPower) mode = CHARGE_OFF; }
        else if ((J->Battery & 1u) == 0u) mode = CHARGE_SUPPLY;
        if (mode == J->ChargeMode) return FALSE;
    }
    J->ChargeMode = mode;
    JoyPower(D, J, mode != CHARGE_OFF);
    value = mode == CHARGE_SLOW ? 0x04u : 0x00u;
    SendSub(D, J, SUB_CHARGE, &value, 1u);
    J->ChargeWaiting = TRUE;
    return TRUE;
}

static VOID Request(JOY_DEVICE *D, JOY *J, LONGLONG Now)
{
    if (J->CalStep < CAL_DONE && J->CalTries++ >= 20u) { J->CalStep++; J->CalTries = 0; }
    if (J->CalStep < CAL_DONE) {
        const ULONG k = J->CalStep < 2u ? 0u : (J->CalStep - 2u) / 2u;
        const BOOLEAN tail = J->CalStep >= 2u && ((J->CalStep - 2u) & 1u) != 0u;
        const ULONG addr = J->CalStep == 0u ? CAL_FACTORY : J->CalStep == 1u ? CAL_USER : PAIR_INFO + PAIR_SIZE * k + (tail ? PAIR_TAIL : 0u);
        const UCHAR size = J->CalStep == 0u ? 0x12 : J->CalStep == 1u ? 0x16 : tail ? 0x0C : PAIR_READ;
        const UCHAR read[5] = { (UCHAR)addr, (UCHAR)(addr >> 8), 0, 0, size };
        SendSub(D, J, SUB_SPI_READ, read, sizeof(read));
    } else if (!J->ColorKnown && J->ColorTries < 10u) {
        const UCHAR read[5] = { (UCHAR)COLOR_INFO, (UCHAR)(COLOR_INFO >> 8), 0, 0, 6u };
        J->ColorTries++;
        SendSub(D, J, SUB_SPI_READ, read, sizeof(read));
    } else if (J->PairStep != 0u) {
        /* as the console sends it: address, class (3), name (20), then what it is. 08 = PC: it calls the host the
         * ordinary way; as a "Switch" (68) nothing reached Windows (0.3.0 on hardware). */
        UCHAR p[32], host[6];
        ULONG i;
        if (J->PairStep == 1u && !HostAddress(host)) { J->PairStatus = 2u; J->PairStep = 0; return; }
        if (J->PairTries++ >= 10u) { J->PairStatus = 0x100u + J->PairStep; J->PairStep = 0; return; }
        RtlZeroMemory(p, sizeof(p));
        p[0] = J->PairStep;
        if (J->PairStep == 1u) {
            for (i = 0; i < 6u; ++i) p[1 + i] = host[5u - i];
            p[7] = 0x00; p[8] = 0x04; p[9] = 0x3C;
            RtlCopyMemory(p + 10, "Windows", 7);
            p[30] = 0x08;
        }
        SendSub(D, J, SUB_PAIR, p, J->PairStep == 1u ? 32u : 1u);
        J->NextRequest = Now + 150000;
        return;
    } else if (!J->VibrationOn) {
        const UCHAR on = 1u;
        SendSub(D, J, SUB_VIBRATION, &on, 1u);
        J->VibrationOn = TRUE;
    } else if (!Charge(D, J, Now)) {
        const ULONG motors = (ULONG)D->XRumble & 0xFFFFu;
        if (motors != 0u) J->RumbleStop = 3u;
        if (motors != 0u || J->RumbleStop != 0u) {
            SendRumble(D, J, motors);
            if (motors == 0u) J->RumbleStop--;
        }
        UartSend(D, J, CmdStatus, sizeof(CmdStatus));
    }
    J->NextRequest = Now + D->RateMs * 1000;
}

static VOID Gone(JOY *J)
{
    if (J->Connected && J->Detected) {          /* fell silent on the rail */
        J->Lost++;
        J->LostTime = UnixTime();
        J->LostSeconds = (ULONG)((J->LastRx - J->UpSince) / 1000000);
        J->LostState = J->Battery | ((ULONG)J->ChargeMode << 8) | ((ULONG)J->KeepPower << 16);
    }
    if (!J->Detected) J->Silent = J->Cuts = J->CutMs = 0;
    if (!J->Detected || J->LastRx - J->UpSince > 6000000) J->ShortLives = 0;
    else if (J->Connected) J->ShortLives++;
    /* Still attached but silent after the power was cut: its battery cannot carry it. */
    if (!J->Detected) J->KeepPower = FALSE;
    else if (J->ChargeMode == CHARGE_OFF) J->KeepPower = TRUE;
    J->Connected = FALSE;
    J->State = ST_START;
    J->Buttons = 0;
    J->Battery = 0;
    J->RxCount = 0;
}

/* ---------------------------------------------------------------- wireless */

/* Where the input of a side comes from: the rail first. */
static const JOY *From(const JOY_DEVICE *D, ULONG Side)
{
    return !D->Joy[Side].Connected && D->Air[Side].Connected ? &D->Air[Side] : &D->Joy[Side];
}

/* What switchjoysvc delivered since the last time (thread only). The reports are the same as on the rail. */
static VOID TakeAir(JOY_DEVICE *D)
{
    ULONG i;
    for (i = 0; i < 4u; ++i) {
        JOY *a = &D->Air[i >> 1];
        UCHAR data[49], length = 0;
        BOOLEAN start = FALSE;
        KIRQL irql;
        KeAcquireSpinLock(&D->XLock, &irql);
        if (D->AirIn[i].New) {
            length = D->AirIn[i].Length;
            start = D->AirIn[i].Start;
            RtlCopyMemory(data, D->AirIn[i].Data, sizeof(data));
            D->AirIn[i].New = FALSE;
        }
        KeReleaseSpinLock(&D->XLock, irql);
        if (length == 0u) continue;
        if (start) {
            const ULONG packets = a->Packets, attaches = a->Attaches;
            RtlZeroMemory(a, sizeof(*a));
            a->Left = i < 2u;
            a->Packets = packets;
            a->Attaches = attaches + 1u;
            a->StickMin[0] = a->StickMin[1] = 0xFFFu;
            a->Cal = D->Joy[i >> 1].Cal;        /* until it is read */
        }
        TakeHid(a, data, length);
        if (a->CalStep >= 2u) a->CalStep = CAL_DONE;        /* the pairing is not read here */
        a->Connected = TRUE;
        a->Packets++;
        a->LastRx = NowUs(D);
    }
    for (i = 0; i < 2u; ++i) {
        JOY *a = &D->Air[i];
        if (a->Connected && NowUs(D) - a->LastRx > 1000000) { a->Connected = FALSE; a->Buttons = 0; }
    }
}

/* ---------------------------------------------------------------- HID gamepad */

static UCHAR GamepadDescriptor[] = {
    0x05, 0x01, 0x09, 0x05, 0xA1, 0x01,                     /* Generic Desktop, Game Pad, Application */
    0x85, 0x01,                                             /*   report 1 */
    0x09, 0x01, 0xA1, 0x00,                                 /*   Pointer, Physical */
    0x09, 0x30, 0x09, 0x31, 0x09, 0x33, 0x09, 0x34,         /*     X, Y, Rx, Ry */
    0x15, 0x00, 0x27, 0xFF, 0xFF, 0x00, 0x00,               /*     0..65535 */
    0x75, 0x10, 0x95, 0x04, 0x81, 0x02, 0xC0,
    0x09, 0x32, 0x09, 0x35, 0x26, 0xFF, 0x00,               /*   Z, Rz 0..255 */
    0x75, 0x08, 0x95, 0x02, 0x81, 0x02,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x10, 0x15, 0x00, 0x25, 0x01,     /* 16 buttons */
    0x75, 0x01, 0x95, 0x10, 0x81, 0x02,
    0x05, 0x01, 0x09, 0x39, 0x15, 0x01, 0x25, 0x08,         /*   hat 1..8, 0 = released */
    0x35, 0x00, 0x46, 0x3B, 0x01, 0x65, 0x14,
    0x75, 0x04, 0x95, 0x01, 0x81, 0x42,
    0x75, 0x04, 0x95, 0x01, 0x81, 0x03,                     /*   padding */
    0xC0
};

static USHORT Axis(const JOY *J, ULONG A, BOOLEAN Invert)
{
    const LONG dead = 0x0A0, v = J->Stick[A];
    LONG lo = 0x250, mid = 0x800, hi = 0xDB0, out = 32768;
    if (!J->Connected) return 0x8000u;
    if (J->Cal.Known) { lo = J->Cal.Min[A]; mid = J->Cal.Center[A]; hi = J->Cal.Max[A]; }
    if (v > mid + dead) out = 32768 + (v - mid - dead) * 32767 / max(1, hi - mid - dead);
    else if (v < mid - dead) out = 32768 - (mid - dead - v) * 32768 / max(1, mid - dead - lo);
    out = min(65535, max(0, out));
    return (USHORT)(Invert ? 65535 - out : out);
}

static VOID BuildReport(const JOY_DEVICE *D, UCHAR *R)
{
    static const UCHAR hats[16] = { 0, 1, 5, 0, 7, 8, 6, 7, 3, 2, 4, 3, 0, 1, 5, 0 };   /* bits: up, down, left, right */
    static const UCHAR bits[16] = {     /* report bit of HID buttons 1..16 */
        2, 3, 0, 1,                     /* B, A, Y, X by position: bottom, right, left, top */
        22, 6, 8, 9,                    /* L, R, minus, plus */
        11, 10, 12, 13,                 /* left stick, right stick, HOME, capture */
        23, 7, 21, 20 };                /* ZL, ZR, left SL, left SR */
    const JOY *l = From(D, 0), *r = From(D, 1);
    const ULONG b = l->Buttons | r->Buttons;
    const USHORT axes[4] = { Axis(l, 0, FALSE), Axis(l, 1, TRUE), Axis(r, 0, FALSE), Axis(r, 1, TRUE) };
    ULONG i, out = 0;
    R[0] = 1;
    RtlCopyMemory(R + 1, axes, sizeof(axes));
    R[9] = (b & (1u << 23)) ? 0xFFu : 0u;
    R[10] = (b & (1u << 7)) ? 0xFFu : 0u;
    for (i = 0; i < 16u; ++i) if (b & (1u << bits[i])) out |= 1u << i;
    R[11] = (UCHAR)out;
    R[12] = (UCHAR)(out >> 8);
    R[13] = hats[((b >> 17) & 1u) | (((b >> 16) & 1u) << 1) | (((b >> 19) & 1u) << 2) | (((b >> 18) & 1u) << 3)];
}

static VOID GamepadRemove(JOY_DEVICE *D)
{
    if (D->Vhf == NULL) return;
    VhfDelete(D->Vhf, TRUE);
    D->Vhf = NULL;
    Put(L"Gamepad", 0u);
}

static BOOLEAN GamepadCreate(JOY_DEVICE *D)
{
    VHF_CONFIG config;
    NTSTATUS status;
    VHF_CONFIG_INIT(&config, WdfDeviceWdmGetDeviceObject(D->Device), sizeof(GamepadDescriptor), GamepadDescriptor);
    config.VendorID = 0x057Eu;
    config.ProductID = 0x200Eu;                 /* a pair of Joy-Cons (charging grip) */
    config.VersionNumber = 0x0100u;
    status = VhfCreate(&config, &D->Vhf);
    if (NT_SUCCESS(status)) {
        status = VhfStart(D->Vhf);
        if (!NT_SUCCESS(status)) VhfDelete(D->Vhf, TRUE);
    }
    if (!NT_SUCCESS(status)) D->Vhf = NULL;
    Put(L"VhfStatus", (ULONG)status);
    Put(L"Gamepad", D->Vhf != NULL);
    RtlZeroMemory(D->LastReport, sizeof(D->LastReport));
    return D->Vhf != NULL;
}

/* ---------------------------------------------------------------- XInput */

/*
 * xinput1_4.dll looks for devices with this interface and talks to them with the requests
 * below. Layouts from OpenXinput (https://github.com/Nemirtingas/OpenXinput).
 * Version 1.2: state, capabilities, LED (player number), battery, HOME button.
 */
static const GUID GuidXusb = { 0xEC87F1E3, 0xC13B, 0x4100, { 0xB5, 0xF7, 0x8B, 0x84, 0xD5, 0x42, 0x60, 0xCB } };
#define XUSB_VERSION        0x0102u
#define XUSB_GET_INFO       0x80006000u
#define XUSB_GET_CAPS       0x8000E004u
#define XUSB_GET_LED        0x8000E008u
#define XUSB_GET_STATE      0x8000E00Cu
#define XUSB_SET_STATE      0x8000A010u
#define XUSB_WAIT_GUIDE     0x8000A014u
#define XUSB_GET_BATTERY    0x8000E018u
#define XUSB_POWER_DOWN     0x8000A01Cu
#define XUSB_GET_AUDIO      0x8000E020u
#define XPAD_GUIDE          0x0400u

#pragma pack(push, 1)
typedef struct { USHORT Version; UCHAR Index; } XUSB_REQUEST;
typedef struct { USHORT Version; UCHAR Count, Unk1, Flags, Unk3; USHORT Unk4, Vid, Pid; } XUSB_INFO;
typedef struct {
    USHORT Version; UCHAR Connected, Unk2, InputId; ULONG Packet; UCHAR Unk4[2];
    USHORT Buttons; UCHAR Lt, Rt; SHORT Axis[4]; UCHAR Unk6[5], Extra;
} XUSB_STATE;
typedef struct { USHORT Version; UCHAR Type, SubType; USHORT Buttons; UCHAR Lt, Rt; SHORT Axis[4]; UCHAR Unk[6], Left, Right; } XUSB_CAPS1;
typedef struct {
    USHORT Version; UCHAR Type, SubType; USHORT Flags, Vid, Pid, Product; ULONG Unk3;
    USHORT Buttons; UCHAR Lt, Rt; SHORT Axis[4]; ULONG Unk4; UCHAR Unk5[2], Left, Right;
} XUSB_CAPS2;
typedef struct { UCHAR Index, Led, Left, Right, Flags; } XUSB_SET;
typedef struct { USHORT Version; UCHAR Led; } XUSB_LED;
typedef struct { USHORT Version; UCHAR Type, Level; } XUSB_BATTERY;
typedef struct { USHORT Version, Vid, Pid; UCHAR InputId; } XUSB_AUDIO;
#pragma pack(pop)
C_ASSERT(sizeof(XUSB_INFO) == 12);
C_ASSERT(sizeof(XUSB_STATE) == 29);
C_ASSERT(sizeof(XUSB_CAPS1) == 24);
C_ASSERT(sizeof(XUSB_CAPS2) == 36);

/* Must be called with XLock held. */
static VOID XusbFill(const JOY_DEVICE *D, XUSB_STATE *S)
{
    RtlZeroMemory(S, sizeof(*S));
    S->Version = 0x0101u;
    S->Connected = D->XPresent;
    S->InputId = 0xFFu;
    S->Packet = D->XPacket;
    S->Buttons = D->XPad.Buttons;
    S->Lt = D->XPad.Lt;
    S->Rt = D->XPad.Rt;
    RtlCopyMemory(S->Axis, D->XPad.Axis, sizeof(S->Axis));
}

/* For switchjoysvc: this interface is always there, the one for XInput only with a controller. */
static const GUID GuidFeed = { 0x5C0E3A52, 0x7F0B, 0x4C5E, { 0x9A, 0x41, 0x5B, 0x2D, 0x57, 0x4A, 0x4F, 0x59 } };
#define SWJOY_FEED          0x0022A400u         /* CTL_CODE(FILE_DEVICE_UNKNOWN, 0x900, METHOD_BUFFERED, FILE_WRITE_ACCESS) */
typedef struct { UCHAR Side, Start, Length, Unused; UCHAR Report[49]; } FEED_IN;    /* a report as HID delivers it */
typedef struct { ULONG Motors; UCHAR Rumble[4]; } FEED_OUT;
C_ASSERT(sizeof(FEED_IN) == 53);

/*
 * The quick menu of the control center asks to have the input for itself: every other program then
 * sees a connected controller with nothing pressed. It ends when the handle is closed (also when the
 * program dies), and once the buttons are let go, so that the button that closed the menu does not
 * reach the game. Any program may ask, as the control center does not run as administrator.
 */
NTKERNELAPI ULONG NTAPI IoGetRequestorProcessId(PIRP Irp);     /* ntifs.h only */
#define SWJOY_HOLD          0x0022A404u         /* CTL_CODE(FILE_DEVICE_UNKNOWN, 0x901, METHOD_BUFFERED, FILE_WRITE_ACCESS) */

static VOID HoldInput(JOY_DEVICE *D, WDFREQUEST Request)
{
    const WDFFILEOBJECT file = WdfRequestGetFileObject(Request);
    const ULONG pid = IoGetRequestorProcessId(WdfRequestWdmGetIrp(Request));
    NTSTATUS status = STATUS_SUCCESS;
    KIRQL irql;
    KeAcquireSpinLock(&D->XLock, &irql);
    if (file == NULL || pid == 0u) status = STATUS_INVALID_DEVICE_REQUEST;
    else if (D->Hold == 1u && D->HoldFile != file) status = STATUS_DEVICE_BUSY;
    else {
        if (D->Hold != 1u) D->Holds++;
        D->Hold = 1u;
        D->HoldFile = file;
        D->HoldPid = pid;
        D->XPacket++;
    }
    KeReleaseSpinLock(&D->XLock, irql);
    WdfRequestComplete(Request, status);
}

/* ntifs.h only */
NTKERNELAPI BOOLEAN NTAPI SeTokenIsAdmin(PACCESS_TOKEN Token);

static BOOLEAN CallerIsAdmin(VOID)
{
    SECURITY_SUBJECT_CONTEXT subject;
    BOOLEAN yes;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return FALSE;
    SeCaptureSubjectContext(&subject);
    SeLockSubjectContext(&subject);
    yes = SeTokenIsAdmin(subject.ClientToken != NULL ? subject.ClientToken : subject.PrimaryToken);
    SeUnlockSubjectContext(&subject);
    SeReleaseSubjectContext(&subject);
    return yes;
}

static VOID Feed(JOY_DEVICE *D, WDFREQUEST Request)
{
    PVOID buffer;
    FEED_IN in;
    FEED_OUT out;
    KIRQL irql;
    ULONG slot;
    NTSTATUS status = CallerIsAdmin() ? WdfRequestRetrieveInputBuffer(Request, sizeof(in), &buffer, NULL) : STATUS_ACCESS_DENIED;
    if (NT_SUCCESS(status)) {
        RtlCopyMemory(&in, buffer, sizeof(in));
        if (in.Side > 1u || in.Length < 12u || in.Length > sizeof(in.Report)) status = STATUS_INVALID_PARAMETER;
        else status = WdfRequestRetrieveOutputBuffer(Request, sizeof(out), &buffer, NULL);
    }
    if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
    KeAcquireSpinLock(&D->XLock, &irql);
    slot = 2u * in.Side;
    if (in.Start) D->AirIn[slot].New = D->AirIn[slot + 1u].New = FALSE;
    if (D->AirIn[slot].New) {                   /* the thread is late: keep an answer (21), replace plain input */
        if (D->AirIn[slot + 1u].New && D->AirIn[slot + 1u].Data[0] == 0x21u && !D->AirIn[slot].Start) D->AirIn[slot] = D->AirIn[slot + 1u];
        slot++;
    }
    RtlCopyMemory(D->AirIn[slot].Data, in.Report, sizeof(in.Report));
    D->AirIn[slot].Length = in.Length;
    D->AirIn[slot].Start = in.Start != 0u;
    D->AirIn[slot].New = TRUE;
    KeReleaseSpinLock(&D->XLock, irql);
    KeSetEvent(&D->Fed, IO_NO_INCREMENT, FALSE);
    out.Motors = (ULONG)D->XRumble & 0xFFFFu;
    RumbleBytes(out.Motors, out.Rumble);
    RtlCopyMemory(buffer, &out, sizeof(out));
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(out));
}

EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL XusbControl;
_Use_decl_annotations_
VOID XusbControl(WDFQUEUE Queue, WDFREQUEST Request, size_t OutLength, size_t InLength, ULONG Code)
{
    JOY_DEVICE *D = JoyGet(WdfIoQueueGetDevice(Queue));
    union { XUSB_REQUEST Req; XUSB_SET Set; UCHAR Raw[8]; } in;
    union { XUSB_INFO Info; XUSB_STATE State; XUSB_CAPS1 Caps1; XUSB_CAPS2 Caps2; XUSB_LED Led; XUSB_BATTERY Battery; XUSB_AUDIO Audio; } out;
    size_t size = 0;
    NTSTATUS status = STATUS_SUCCESS;
    PVOID buffer;
    KIRQL irql;
    const ULONG slot = (Code >> 2) & 0xFFFu;

    if (Code == SWJOY_FEED) { Feed(D, Request); return; }
    if (Code == SWJOY_HOLD) { HoldInput(D, Request); return; }
    if (slot >= 0x800u && slot < 0x820u) InterlockedIncrement(&D->XCalls[slot - 0x800u]);
    else InterlockedExchange(&D->XUnknown, (LONG)Code);
    RtlZeroMemory(&in, sizeof(in));
    RtlZeroMemory(&out, sizeof(out));
    if (InLength != 0) {
        status = WdfRequestRetrieveInputBuffer(Request, 1, &buffer, NULL);
        if (!NT_SUCCESS(status)) goto done;
        RtlCopyMemory(&in, buffer, min(InLength, sizeof(in)));
    }
    if (Code == XUSB_SET_STATE ? (InLength < sizeof(XUSB_SET) || in.Set.Index != 0u)
                               : (Code != XUSB_GET_INFO && (InLength < sizeof(XUSB_REQUEST) || in.Req.Index != 0u))) {
        status = STATUS_INVALID_PARAMETER;
        goto done;
    }
    switch (Code) {
    case XUSB_GET_INFO:
        out.Info.Version = XUSB_VERSION;
        out.Info.Count = 1u;
        out.Info.Vid = 0x057Eu;
        out.Info.Pid = 0x200Eu;
        size = sizeof(out.Info);
        break;
    case XUSB_GET_STATE:
        KeAcquireSpinLock(&D->XLock, &irql);
        XusbFill(D, &out.State);
        if (D->Hold != 0u && IoGetRequestorProcessId(WdfRequestWdmGetIrp(Request)) != D->HoldPid) {
            if (out.State.Buttons != 0u || out.State.Lt != 0u || out.State.Rt != 0u) D->HoldBlocked++;
            out.State.Buttons = 0u;
            out.State.Lt = out.State.Rt = 0u;
            RtlZeroMemory(out.State.Axis, sizeof(out.State.Axis));
        }
        KeReleaseSpinLock(&D->XLock, irql);
        size = sizeof(out.State);
        break;
    case XUSB_GET_CAPS:
        if (in.Req.Version >= 0x0102u && OutLength >= sizeof(out.Caps2)) {
            out.Caps2.Version = 0x0102u;
            out.Caps2.Type = out.Caps2.SubType = 1u;        /* gamepad */
            out.Caps2.Vid = 0x057Eu;
            out.Caps2.Pid = 0x200Eu;
            out.Caps2.Product = 0x0100u;
            out.Caps2.Buttons = 0xF3FFu;
            out.Caps2.Lt = out.Caps2.Rt = 0xFFu;
            out.Caps2.Axis[0] = out.Caps2.Axis[1] = out.Caps2.Axis[2] = out.Caps2.Axis[3] = (SHORT)0xFFC0;
            size = sizeof(out.Caps2);
        } else {
            out.Caps1.Version = 0x0101u;
            out.Caps1.Type = out.Caps1.SubType = 1u;
            out.Caps1.Buttons = 0xF3FFu;
            out.Caps1.Lt = out.Caps1.Rt = 0xFFu;
            out.Caps1.Axis[0] = out.Caps1.Axis[1] = out.Caps1.Axis[2] = out.Caps1.Axis[3] = (SHORT)0xFFC0;
            size = sizeof(out.Caps1);
        }
        break;
    case XUSB_GET_LED:
        out.Led.Version = 0x0101u;
        out.Led.Led = (UCHAR)D->XLed;
        size = sizeof(out.Led);
        break;
    case XUSB_SET_STATE:
        if (in.Set.Flags & 1u) InterlockedExchange(&D->XLed, in.Set.Led);
        if (in.Set.Flags & 2u) {
            D->XRumbleFile = WdfRequestGetFileObject(Request);
            InterlockedExchange(&D->XRumble, ((LONG)in.Set.Left << 8) | in.Set.Right);
        }
        break;
    case XUSB_GET_BATTERY:
        out.Battery.Version = 0x0102u;
        if (in.Raw[3] == 0u) {                              /* the gamepad, not a headset */
            const JOY *l = From(D, 0), *r = From(D, 1);
            UCHAR level = 4u;
            if (l->Connected) level = min(level, (UCHAR)(l->Battery >> 1));
            if (r->Connected) level = min(level, (UCHAR)(r->Battery >> 1));
            out.Battery.Type = 3u;                          /* NiMH: "has a battery" */
            out.Battery.Level = level >= 4u ? 3u : (level >= 2u ? 2u : level);
        }
        size = sizeof(out.Battery);
        break;
    case XUSB_GET_AUDIO:
        out.Audio.Version = 0x0102u;
        out.Audio.Vid = 0x057Eu;
        out.Audio.Pid = 0x200Eu;
        out.Audio.InputId = 0xFFu;
        size = sizeof(out.Audio);
        break;
    case XUSB_WAIT_GUIDE:
        if (OutLength < sizeof(XUSB_STATE)) { status = STATUS_BUFFER_TOO_SMALL; break; }
        status = WdfRequestForwardToIoQueue(Request, D->GuideQueue);
        if (NT_SUCCESS(status)) return;
        break;
    case XUSB_POWER_DOWN:                                   /* they are on the rails: nothing to turn off */
        break;
    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }
    if (NT_SUCCESS(status) && size != 0) {
        status = WdfRequestRetrieveOutputBuffer(Request, size, &buffer, NULL);
        if (NT_SUCCESS(status)) RtlCopyMemory(buffer, &out, size);
    }
done:
    WdfRequestCompleteWithInformation(Request, status, NT_SUCCESS(status) ? size : 0);
}

/* The program that started the vibration is gone: stop it. */
EVT_WDF_FILE_CLEANUP XusbCleanup;
_Use_decl_annotations_
VOID XusbCleanup(WDFFILEOBJECT FileObject)
{
    JOY_DEVICE *D = JoyGet(WdfFileObjectGetDevice(FileObject));
    KIRQL irql;
    KeAcquireSpinLock(&D->XLock, &irql);
    if (D->Hold == 1u && D->HoldFile == FileObject) {
        D->Hold = 2u;                           /* XusbUpdate ends it */
        D->HoldFile = NULL;
    }
    KeReleaseSpinLock(&D->XLock, irql);
    if (D->XRumbleFile == FileObject) {
        D->XRumbleFile = NULL;
        InterlockedExchange(&D->XRumble, 0);
    }
}

static NTSTATUS XusbCreate(JOY_DEVICE *D)
{
    WDF_IO_QUEUE_CONFIG config;
    NTSTATUS status;
    KeInitializeSpinLock(&D->XLock);
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&config, WdfIoQueueDispatchParallel);
    config.EvtIoDeviceControl = XusbControl;
    status = WdfIoQueueCreate(D->Device, &config, WDF_NO_OBJECT_ATTRIBUTES, NULL);
    if (!NT_SUCCESS(status)) return status;
    WDF_IO_QUEUE_CONFIG_INIT(&config, WdfIoQueueDispatchManual);
    status = WdfIoQueueCreate(D->Device, &config, WDF_NO_OBJECT_ATTRIBUTES, &D->GuideQueue);
    if (!NT_SUCCESS(status)) return status;
    status = WdfDeviceCreateDeviceInterface(D->Device, &GuidFeed, NULL);
    if (!NT_SUCCESS(status)) return status;
    return WdfDeviceCreateDeviceInterface(D->Device, &GuidXusb, NULL);
}

/* Off and on again: programs look for a new controller when the interface arrives. */
static VOID XusbPresent(JOY_DEVICE *D, BOOLEAN On)
{
    KIRQL irql;
    if (D->XPresent == On) return;
    KeAcquireSpinLock(&D->XLock, &irql);
    D->XPresent = On;
    RtlZeroMemory(&D->XPad, sizeof(D->XPad));
    D->XPacket++;
    KeReleaseSpinLock(&D->XLock, irql);
    InterlockedExchange(&D->XLed, 0);
    InterlockedExchange(&D->XRumble, 0);
    WdfDeviceSetDeviceInterfaceState(D->Device, &GuidXusb, NULL, FALSE);
    if (On) WdfDeviceSetDeviceInterfaceState(D->Device, &GuidXusb, NULL, TRUE);
    Put(L"XInput", On);
}

static VOID XusbUpdate(JOY_DEVICE *D)
{
    static const UCHAR bits[16] = {     /* report bit of each XInput button, 0xFF: none */
        17, 16, 19, 18,                 /* up, down, left, right */
        9, 8, 11, 10,                   /* start (plus), back (minus), left stick, right stick */
        22, 6, 12, 0xFF,                /* L, R, HOME */
        2, 3, 0, 1 };                   /* A, B, X, Y by position: bottom, right, left, top */
    const JOY *l = From(D, 0), *r = From(D, 1);
    const ULONG b = l->Buttons | r->Buttons;
    XPAD pad;
    XUSB_STATE state;
    BOOLEAN guide, held;
    KIRQL irql;
    ULONG i;

    RtlZeroMemory(&pad, sizeof(pad));
    for (i = 0; i < 16u; ++i) if (bits[i] != 0xFFu && (b & (1u << bits[i]))) pad.Buttons |= (USHORT)(1u << i);
    pad.Lt = (b & (1u << 23)) ? 0xFFu : 0u;
    pad.Rt = (b & (1u << 7)) ? 0xFFu : 0u;
    pad.Axis[0] = (SHORT)((LONG)Axis(l, 0, FALSE) - 32768);
    pad.Axis[1] = (SHORT)((LONG)Axis(l, 1, FALSE) - 32768);
    pad.Axis[2] = (SHORT)((LONG)Axis(r, 0, FALSE) - 32768);
    pad.Axis[3] = (SHORT)((LONG)Axis(r, 1, FALSE) - 32768);
    KeAcquireSpinLock(&D->XLock, &irql);
    guide = (pad.Buttons & XPAD_GUIDE) != 0u && (D->XPad.Buttons & XPAD_GUIDE) == 0u;
    if (!RtlEqualMemory(&pad, &D->XPad, sizeof(pad))) {
        D->XPad = pad;
        D->XPacket++;
    }
    if (D->Hold == 2u && pad.Buttons == 0u && pad.Lt == 0u && pad.Rt == 0u) {     /* not the sticks: one may drift */
        D->Hold = 0u;
        D->HoldPid = 0u;
        D->XPacket++;
    }
    held = D->Hold != 0u;
    XusbFill(D, &state);
    KeReleaseSpinLock(&D->XLock, irql);
    if (guide && !held) {
        WDFREQUEST request;
        while (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(D->GuideQueue, &request))) {
            PVOID buffer;
            NTSTATUS status = WdfRequestRetrieveOutputBuffer(request, sizeof(state), &buffer, NULL);
            if (NT_SUCCESS(status)) RtlCopyMemory(buffer, &state, sizeof(state));
            WdfRequestCompleteWithInformation(request, status, NT_SUCCESS(status) ? sizeof(state) : 0);
        }
    }
}

static VOID Gamepad(JOY_DEVICE *D, BOOLEAN *Failed)
{
    UCHAR report[14];
    HID_XFER_PACKET packet;
    if (!From(D, 0)->Connected && !From(D, 1)->Connected) {
        /* A short loss (a new set-up) must not take the gamepad away from a game. Put on the rail after
         * wireless use it takes about 6 s. */
        const LONGLONG patience = D->Joy[0].Detected || D->Joy[1].Detected ? 12000000 : 3000000;
        if (D->Vhf == NULL && !D->XPresent) return;
        if (D->GoneSince == 0) D->GoneSince = NowUs(D);
        else if (NowUs(D) - D->GoneSince > patience) { GamepadRemove(D); XusbPresent(D, FALSE); return; }
    } else {
        D->GoneSince = 0;
        XusbPresent(D, TRUE);
    }
    XusbUpdate(D);
    if (!D->UseHid) return;
    if (D->Vhf == NULL && (*Failed || !GamepadCreate(D))) { *Failed = TRUE; return; }
    BuildReport(D, report);
    if (D->Hold != 0u) {                        /* the quick menu has the input */
        RtlZeroMemory(report + 1, sizeof(report) - 1u);
        report[2] = report[4] = report[6] = report[8] = 0x80u;      /* sticks in the middle */
    }
    if (RtlEqualMemory(report, D->LastReport, sizeof(report))) return;
    packet.reportBuffer = report;
    packet.reportBufferLen = sizeof(report);
    packet.reportId = 1;
    if (NT_SUCCESS(VhfReadReportSubmit(D->Vhf, &packet))) {
        RtlCopyMemory(D->LastReport, report, sizeof(report));
        D->Reports++;
    } else {
        D->ReportErrors++;
    }
}

/* ---------------------------------------------------------------- thread */

static VOID Record(const JOY_DEVICE *D)
{
    ULONG i;
    for (i = 0; i < 2u; ++i) {
        const JOY *j = &D->Joy[i];
        PutSide(j, L"Detected", j->Detected);
        PutSide(j, L"Connected", j->Connected);
        PutSide(j, L"State", j->State);
        PutSide(j, L"BestState", j->Best);
        PutSide(j, L"Type", j->Type);
        PutSide(j, L"Battery", j->Battery);
        PutSide(j, L"ChargeMode", j->ChargeMode);
        PutSide(j, L"Buttons", j->Buttons);
        PutSide(j, L"ButtonsSeen", j->ButtonsSeen);
        PutSide(j, L"Stick", ((ULONG)j->Stick[1] << 16) | j->Stick[0]);
        PutSide(j, L"StickMin", ((ULONG)j->StickMin[1] << 16) | j->StickMin[0]);
        PutSide(j, L"StickMax", ((ULONG)j->StickMax[1] << 16) | j->StickMax[0]);
        PutSide(j, L"CalKnown", j->Cal.Known);
        PutSide(j, L"CalCenter", ((ULONG)j->Cal.Center[1] << 16) | j->Cal.Center[0]);
        PutSide(j, L"MacHigh", ((ULONG)j->Mac[0] << 16) | ((ULONG)j->Mac[1] << 8) | j->Mac[2]);
        PutSide(j, L"MacLow", ((ULONG)j->Mac[3] << 16) | ((ULONG)j->Mac[4] << 8) | j->Mac[5]);
        {
            ULONG k;
            for (k = 0; k < PAIR_PLACES; ++k) {
                WCHAR n[24], d[2] = { k == 0u ? L'\0' : (WCHAR)(L'1' + k), L'\0' };
                const UCHAR *h = j->PairHost[k];
                (VOID)RtlStringCbPrintfW(n, sizeof(n), L"Pair%sRead", d); PutSide(j, n, j->PairRead[k]);
                (VOID)RtlStringCbPrintfW(n, sizeof(n), L"Pair%sMagic", d); PutSide(j, n, ((ULONG)j->PairMagic[k][0] << 8) | j->PairMagic[k][1]);
                (VOID)RtlStringCbPrintfW(n, sizeof(n), L"Pair%sKeySet", d); PutSide(j, n, j->PairKeySet[k]);
                (VOID)RtlStringCbPrintfW(n, sizeof(n), L"Pair%sHostKind", d); PutSide(j, n, j->PairHostKind[k]);
                (VOID)RtlStringCbPrintfW(n, sizeof(n), L"Pair%sHostHigh", d); PutSide(j, n, ((ULONG)h[0] << 16) | ((ULONG)h[1] << 8) | h[2]);
                (VOID)RtlStringCbPrintfW(n, sizeof(n), L"Pair%sHostLow", d); PutSide(j, n, ((ULONG)h[3] << 16) | ((ULONG)h[4] << 8) | h[5]);
            }
        }
        PutSide(j, L"Packets", j->Packets);
        PutSide(j, L"Bytes", j->Bytes);
        PutSide(j, L"Skipped", j->Skipped);
        PutSide(j, L"LineErrors", j->LineErrors);
        PutSide(j, L"TxTimeouts", j->TxTimeouts);
        PutSide(j, L"Inits", j->Inits);
        PutSide(j, L"Sleeps", j->Sleeps);
        PutSide(j, L"PowerCycles", j->PowerCycles);
        PutSide(j, L"Silent", j->Silent);
        PutSide(j, L"CutMs", j->Dark ? j->CutMs | 0x80000000u : j->CutMs);
        PutSide(j, L"Msr", j->Msr);
        PutSide(j, L"Answers3M", j->Answers3M);
        PutSide(j, L"BatteryLog", j->BatteryLog);
        PutSide(j, L"BatteryTime", j->BatteryTime);
        if (j->Lost != 0u) {                    /* these stay from the last time over a restart */
            PutSide(j, L"Lost", j->Lost);
            PutSide(j, L"LostTime", j->LostTime);
            PutSide(j, L"LostSeconds", j->LostSeconds);
            PutSide(j, L"LostState", j->LostState);
        }
        if (j->Wokes != 0u) {
            PutSide(j, L"Wokes", j->Wokes);
            PutSide(j, L"WokeTime", j->WokeTime);
            PutSide(j, L"WokeHow", j->WokeHow);
            PutSide(j, L"WokeCutMs", j->WokeCutMs);
        }
        PutSide(j, L"KeyCheck", j->KeyCheck);
        if (j->ColorKnown) {                    /* stays for the time without the rail */
            PutSide(j, L"ColorBody", ((ULONG)j->Color[0] << 16) | ((ULONG)j->Color[1] << 8) | j->Color[2]);
            PutSide(j, L"ColorButtons", ((ULONG)j->Color[3] << 16) | ((ULONG)j->Color[4] << 8) | j->Color[5]);
        }
        PutSide(j, L"PairingKnown", j->Connected && j->CalStep >= CAL_DONE && j->PairRead[0] && j->PairStep == 0u);
        PutSide(j, L"LinkStatus", j->LinkStatus);
        PutSide(j, L"PairStatus", j->PairStatus);
        PutSide(j, L"Attaches", j->Attaches);
        PutSide(j, L"LastCmd", j->LastCmd);
        PutSide(j, L"LsrSeen", j->LsrSeen);
        PutSide(j, L"RateWaitMs", j->RateWaitMs);
        PutSide(j, L"RumbleSent", j->RumbleSent);
        PutSide(j, L"KeepPower", j->KeepPower);
    }
    /* 0.6.2: the power pins as they really are: banks K and CC (CNF, OE, OUT, IN), pinmux, PMC */
    Put(L"PinK", (Rd(D->Gpio, GpioAddr(PORT_K, GPIO_CNF)) & 0xFFu) << 24 | (Rd(D->Gpio, GpioAddr(PORT_K, GPIO_OE)) & 0xFFu) << 16 |
        (Rd(D->Gpio, GpioAddr(PORT_K, GPIO_OUT)) & 0xFFu) << 8 | (Rd(D->Gpio, GpioAddr(PORT_K, GPIO_IN)) & 0xFFu));
    Put(L"PinCC", (Rd(D->Gpio, GpioAddr(PORT_CC, GPIO_CNF)) & 0xFFu) << 24 | (Rd(D->Gpio, GpioAddr(PORT_CC, GPIO_OE)) & 0xFFu) << 16 |
        (Rd(D->Gpio, GpioAddr(PORT_CC, GPIO_OUT)) & 0xFFu) << 8 | (Rd(D->Gpio, GpioAddr(PORT_CC, GPIO_IN)) & 0xFFu));
    Put(L"PinA", (Rd(D->Gpio, GpioAddr(PORT_A, GPIO_CNF)) & 0xFFu) << 24 | (Rd(D->Gpio, GpioAddr(PORT_A, GPIO_OE)) & 0xFFu) << 16 |
        (Rd(D->Gpio, GpioAddr(PORT_A, GPIO_OUT)) & 0xFFu) << 8 | (Rd(D->Gpio, GpioAddr(PORT_A, GPIO_IN)) & 0xFFu));
    Put(L"PinG", Rd(D->Gpio, GpioAddr(PORT_G, GPIO_IN)) & 0xFFu);
    Put(L"MuxPk3", Rd(D->Pin, PIN_PK3));
    Put(L"MuxPcc3", Rd(D->Pin, PIN_SPDIF_IN));
    Put(L"PmcNoIoPower", Rd(D->Pmc, PMC_NO_IOPOWER));
    Put(L"PmcPwrDet", Rd(D->Pmc, PMC_PWR_DET_VAL));
    Put(L"PadFixes", D->PadFixes);
    Put(L"PadBefore", D->PadBefore);
    for (i = 0; i < 2u; ++i) {
        const JOY *a = &D->Air[i];
        PutSide(a, L"AirConnected", a->Connected);
        PutSide(a, L"AirBattery", a->Battery);
        PutSide(a, L"AirPackets", a->Packets);
        PutSide(a, L"AirStarts", a->Attaches);
        PutSide(a, L"AirCalStep", a->CalStep);
        PutSide(a, L"AirButtonsSeen", a->ButtonsSeen);
        PutSide(a, L"AirStick", ((ULONG)a->Stick[1] << 16) | a->Stick[0]);
        PutSide(a, L"AirStickMin", ((ULONG)a->StickMin[1] << 16) | a->StickMin[0]);
        PutSide(a, L"AirStickMax", ((ULONG)a->StickMax[1] << 16) | a->StickMax[0]);
    }
    Put(L"Reports", D->Reports);
    Put(L"Hold", D->Hold);
    Put(L"Holds", D->Holds);
    Put(L"HoldBlocked", (ULONG)D->HoldBlocked);
    Put(L"XCallsInfo", (ULONG)D->XCalls[0]);
    Put(L"XCallsCaps", (ULONG)D->XCalls[1]);
    Put(L"XCallsState", (ULONG)D->XCalls[3]);
    Put(L"XCallsSet", (ULONG)D->XCalls[4]);
    Put(L"XCallsGuide", (ULONG)D->XCalls[5]);
    Put(L"XUnknown", (ULONG)D->XUnknown);
    Put(L"XLed", (ULONG)D->XLed);
    Put(L"XRumble", (ULONG)D->XRumble);
    Put(L"ReportErrors", D->ReportErrors);
}

_Use_decl_annotations_
VOID JoyThread(PVOID Context)
{
    JOY_DEVICE *D = (JOY_DEVICE *)Context;
    const LONGLONG start = NowUs(D);
    LONGLONG nextRecord = 0;
    BOOLEAN pending = TRUE, vhfFailed = FALSE;
    ULONG i, connected = 0;
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    HwStart(D);
    Put(L"Stage", 2u);
    for (;;) {
        BOOLEAN asked = FALSE, any = FALSE;
        LONGLONG now = NowUs(D), next = now + 200000;
        for (i = 0; i < 2u; ++i) {
            JOY *j = &D->Joy[i];
            if (!j->Connected && now >= j->NextDetect) {
                const BOOLEAN was = j->Detected;
                j->NextDetect = now + 500000;
                Detect(D, j);
                if (j->Detected && !was) { j->Attaches++; j->WirelessSleeps = 0; j->NextInit = now + 100000; }
                if (!j->Detected && was) Gone(j);
            }
            if (!j->Connected && j->Detected && now >= j->NextInit) {
                const LONGLONG before = j->NextInit;
                Connect(D, j);
                now = NowUs(D);
                if (j->NextInit == before) j->NextInit = now + 1800000;   /* the Joy-Con drops its old connection after 2 s; a power cut sets its own time */
            }
            if (j->Connected && now >= j->NextRequest) {
                Request(D, j, now);
                asked = TRUE;
            }
        }
        if (asked && SleepUs(D, 2000)) break;
        for (i = 0; i < 2u; ++i) {
            JOY *j = &D->Joy[i];
            if (!j->Connected) continue;
            any = TRUE;
            UartReceive(D, j, 40u);
            Parse(D, j);
            now = NowUs(D);
            if (now - j->LastRx > 300000 && now >= j->NextDetect) {
                j->NextDetect = now + 100000;
                Detect(D, j);
                if (!j->Detected || now - j->LastRx > 1800000) { Gone(j); j->NextInit = now; }
            }
            next = min(next, j->NextRequest);
        }
        TakeAir(D);
        Gamepad(D, &vhfFailed);
        now = NowUs(D);
        {                                       /* put on or taken off: recorded at once, the notices wait for it */
            const ULONG on = (D->Joy[0].Connected ? 1u : 0u) | (D->Joy[1].Connected ? 2u : 0u) | (D->Air[0].Connected ? 4u : 0u) | (D->Air[1].Connected ? 8u : 0u);
            any = any || (on & 12u) != 0u;
            if (on != connected) { connected = on; nextRecord = now; }
        }
        if (now >= nextRecord) {
            Record(D);
            {                                   /* "Pair": 1 left, 2 right */
                const ULONG pair = Get(L"Pair", 0u);
                if (pair != 0u) Put(L"Pair", 0u);
                for (i = 0; i < 2u; ++i) {
                    JOY *j = &D->Joy[i];
                    if ((pair & (1u << i)) == 0u) continue;
                    j->PairStatus = j->LinkStatus = 0;
                    j->PairTries = 0;
                    j->PairStep = 1u;
                }
            }
            const ULONG link = Get(L"Link", 0u);    /* 1 left, 2 right: read the pairing again and hand it over */
            if (link != 0u) {
                Put(L"Link", 0u);
                for (i = 0; i < 2u; ++i) {
                    if ((link & (1u << i)) == 0u) continue;
                    D->Joy[i].LinkWanted = TRUE;
                    D->Joy[i].LinkStatus = 0;
                    if (D->Joy[i].CalStep >= CAL_DONE) { D->Joy[i].CalStep = 2; D->Joy[i].CalTries = 0; }
                }
            }
            nextRecord = now + (any ? 1000000 : 5000000);
        }
        if (pending && now - start > 30000000) {
            pending = FALSE;
            Put(L"BootPending", 0u);
            Put(L"Stage", 3u);
            Flush();
        }
        if (SleepOrFed(D, next - NowUs(D))) break;
    }
    GamepadRemove(D);
    XusbPresent(D, FALSE);
    for (i = 0; i < 2u; ++i) {
        JOY *j = &D->Joy[i];
        if (j->Connected) {
            const UCHAR sleep = 0u;
            SendSub(D, j, SUB_POWER_STATE, &sleep, 1u);
        }
        /* 0.6.1: an attached Joy-Con keeps its rail power through standby so it charges (it ran flat overnight) */
        if (!j->Detected || !D->KeepRail) JoyPower(D, j, FALSE);
        Uw(j, UART_MCR, 0u);
        j->Connected = j->Detected = FALSE;
    }
    Record(D);
    if (pending) Put(L"BootPending", 0u);       /* an orderly stop is not a hang */
    Put(L"Stage", 4u);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ---------------------------------------------------------------- PnP */

_Use_decl_annotations_
NTSTATUS JoyD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Previous)
{
    JOY_DEVICE *D = JoyGet(Device);
    HANDLE handle;
    NTSTATUS status;
    ULONG i;
    UNREFERENCED_PARAMETER(Previous);
    if (D->SafeMode && Get(L"SafeMode", 0u) == 0u) D->SafeMode = FALSE;     /* Joy.ps1 -Mode Retry */
    if (D->SafeMode || D->Thread != NULL) return STATUS_SUCCESS;
    D->RateMs = Get(L"RateMs", 15u) == 5u ? 5u : 15u;
    for (i = 0; i < 2u; ++i) {
        JOY *j = &D->Joy[i];
        RtlZeroMemory(j, sizeof(*j));
        j->Left = i == 0u;
        j->Index = i == 0u ? 2u : 1u;
        j->Uart = (volatile ULONG *)(D->UartBase + (i == 0u ? 0x200u : 0x40u));
        j->StickMin[0] = j->StickMin[1] = 0xFFFu;
    }
    RtlZeroMemory(D->Air, sizeof(D->Air));
    D->Air[0].Left = TRUE;
    D->GoneSince = 0;
    D->UseHid = Get(L"HidGamepad", 0u) != 0u;
    Put(L"Gamepad", 0u);
    Put(L"BootPending", 1u);
    Put(L"Stage", 1u);
    Flush();
    KeClearEvent(&D->Stop);
    status = PsCreateSystemThread(&handle, THREAD_ALL_ACCESS, NULL, NULL, NULL, JoyThread, D);
    Put(L"ThreadStatus", (ULONG)status);
    if (NT_SUCCESS(status)) {
        status = ObReferenceObjectByHandle(handle, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&D->Thread, NULL);
        if (!NT_SUCCESS(status)) {
            D->Thread = NULL;
            KeSetEvent(&D->Stop, IO_NO_INCREMENT, FALSE);
            (VOID)ZwWaitForSingleObject(handle, FALSE, NULL);
        }
        ZwClose(handle);
    }
    return status;
}

_Use_decl_annotations_
NTSTATUS JoyD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Target)
{
    JOY_DEVICE *D = JoyGet(Device);
    D->KeepRail = Target == WdfPowerDeviceD3 || Target == WdfPowerDeviceD2 || Target == WdfPowerDeviceD1;
    if (D->Thread != NULL) {
        KeSetEvent(&D->Stop, IO_NO_INCREMENT, FALSE);
        (VOID)KeWaitForSingleObject(D->Thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(D->Thread);
        D->Thread = NULL;
    }
    return STATUS_SUCCESS;
}

static volatile UCHAR *Map(ULONG Address)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = Address;
    return (volatile UCHAR *)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
}

static VOID Unmap(volatile UCHAR **Base)
{
    if (*Base != NULL) MmUnmapIoSpace((PVOID)*Base, 0x1000);
    *Base = NULL;
}

_Use_decl_annotations_
NTSTATUS JoyRelease(WDFDEVICE Device, WDFCMRESLIST Resources)
{
    JOY_DEVICE *D = JoyGet(Device);
    UNREFERENCED_PARAMETER(Resources);
    Unmap(&D->Gpio);
    Unmap(&D->Car);
    Unmap(&D->Pin);
    Unmap(&D->UartBase);
    Unmap(&D->Pmc);
    if (D->Timer != NULL) {
        (VOID)ExDeleteTimer(D->Timer, TRUE, TRUE, NULL);
        D->Timer = NULL;
    }
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS JoyPrepare(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    JOY_DEVICE *D = JoyGet(Device);
    LARGE_INTEGER freq;
    UNREFERENCED_PARAMETER(Raw);
    UNREFERENCED_PARAMETER(Translated);
    (VOID)KeQueryPerformanceCounter(&freq);
    D->Freq = freq.QuadPart;
    D->Gpio = Map(PA_GPIO);
    D->Car = Map(PA_CAR);
    D->Pin = Map(PA_PINMUX);
    D->UartBase = Map(PA_UART);
    D->Pmc = Map(PA_PMC);
    D->Timer = ExAllocateTimer(NULL, NULL, EX_TIMER_HIGH_RESOLUTION);
    Put(L"HighResTimer", D->Timer != NULL);
    if (D->Gpio == NULL || D->Car == NULL || D->Pin == NULL || D->UartBase == NULL || D->Pmc == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS JoyDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS power;
    WDF_FILEOBJECT_CONFIG files;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDFDEVICE device;
    JOY_DEVICE *D;
    NTSTATUS status;
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&power);
    power.EvtDevicePrepareHardware = JoyPrepare;
    power.EvtDeviceReleaseHardware = JoyRelease;
    power.EvtDeviceD0Entry = JoyD0Entry;
    power.EvtDeviceD0Exit = JoyD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &power);
    WDF_FILEOBJECT_CONFIG_INIT(&files, WDF_NO_EVENT_CALLBACK, WDF_NO_EVENT_CALLBACK, XusbCleanup);
    WdfDeviceInitSetFileObjectConfig(Init, &files, WDF_NO_OBJECT_ATTRIBUTES);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, JOY_DEVICE);
    status = WdfDeviceCreate(&Init, &attributes, &device);
    if (!NT_SUCCESS(status)) return status;
    D = JoyGet(device);
    D->Device = device;
    KeInitializeEvent(&D->Stop, NotificationEvent, FALSE);
    KeInitializeEvent(&D->Fed, SynchronizationEvent, FALSE);
    status = XusbCreate(D);
    Put(L"XusbStatus", (ULONG)status);
    if (!NT_SUCCESS(status)) return status;
    if (Get(L"SafeMode", 0u) != 0u || Get(L"BootPending", 0u) != 0u) {
        D->SafeMode = TRUE;
        Put(L"SafeMode", 1u);
        Put(L"BootPending", 0u);
    }
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    (VOID)RtlCreateRegistryKey(RTL_REGISTRY_ABSOLUTE, PARAMS);
    Put(L"Version", SWJOY_VERSION);
    Put(L"Stage", 0u);
    WDF_DRIVER_CONFIG_INIT(&config, JoyDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
