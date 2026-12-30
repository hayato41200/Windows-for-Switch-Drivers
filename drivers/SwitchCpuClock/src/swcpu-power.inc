/*
 * v7: the power guard. Pure logic, no kernel calls, so it can be tested on a PC
 * (test/power-test.c). It runs once per battery reading, about every 10 s.
 *
 * Plugged in, but the battery still runs down for 30 s: the highest profile the
 * automatic mode may use goes down by one step, not below the default profile.
 * When there is room again for 60 s it goes up by one step. If a step up
 * brings the drain back within 2 minutes, the next one waits twice as long.
 * Above GuardPct the battery is full enough and nothing is held down.
 * Battery nearly empty and running down, plugged in or not: the default profile.
 * Only the sign and the rough size of the current matter, so a gauge that lost
 * its setup (battery unplugged once) is good enough.
 */
#define PWR_FLOOR          1u     /* DEFAULT_PROFILE */
#define PWR_DRAIN_MA       (-50)  /* average at or below: running down */
#define PWR_ROOM_MA        300    /* average at or above: room for one step */
#define PWR_REST_MA        (-20)  /* charge ended: no drain counts as room */
#define PWR_DRAIN_READS    3u
#define PWR_ROOM_READS     6u
#define PWR_ROOM_READS_MAX 60u
#define PWR_RELAPSE_READS  12u
#define PWR_RELEASE_PCT    5u     /* above GuardPct: hold nothing */
#define PWR_LOW_PCT        15u
#define PWR_LOW_END_PCT    20u

#define PWR_LIMIT_NONE     0u
#define PWR_LIMIT_CHARGER  1u
#define PWR_LIMIT_LOW      2u

typedef struct _SWCPU_POWER {
    ULONG Cap;          /* highest profile allowed */
    ULONG Limit;        /* PWR_LIMIT_* */
    ULONG DrainReads;
    ULONG RoomReads;
    ULONG RoomNeeded;
    ULONG SinceRaise;   /* readings since the last step up */
    BOOLEAN Low;
} SWCPU_POWER;

static VOID SwPowerReset(SWCPU_POWER *P, ULONG Top)
{
    P->Cap = Top;
    P->Limit = PWR_LIMIT_NONE;
    P->DrainReads = P->RoomReads = 0;
    P->RoomNeeded = PWR_ROOM_READS;
    P->SinceRaise = PWR_RELAPSE_READS;
    P->Low = FALSE;
}

/* Used = highest profile that ran since the last reading: a cap above it would change nothing. */
static VOID SwPowerStep(SWCPU_POWER *P, ULONG Top, ULONG Used, BOOLEAN Online, BOOLEAN Charging,
                        LONG AvgMa, ULONG Percent, ULONG GuardPct)
{
    BOOLEAN Room = (AvgMa >= PWR_ROOM_MA) || (!Charging && AvgMa >= PWR_REST_MA);

    /* The user may have changed the automatic mode's own cap (Top). */
    P->Cap = (P->Limit == PWR_LIMIT_NONE) ? Top : min(P->Cap, Top);
    if (P->SinceRaise < PWR_RELAPSE_READS) {
        ++P->SinceRaise;
    }
    if (Percent <= PWR_LOW_PCT && AvgMa < 0) {
        P->Low = TRUE;
    } else if (Percent >= PWR_LOW_END_PCT || (Online && AvgMa >= PWR_ROOM_MA)) {
        P->Low = FALSE;
    }
    if (P->Low) {
        P->Cap = PWR_FLOOR;
        P->Limit = PWR_LIMIT_LOW;
        P->DrainReads = P->RoomReads = 0;
        return;
    }
    if (!Online || Percent >= GuardPct + PWR_RELEASE_PCT) {
        SwPowerReset(P, Top);
        return;
    }
    if (AvgMa <= PWR_DRAIN_MA && Percent < GuardPct) {
        P->RoomReads = 0;
        if (++P->DrainReads >= PWR_DRAIN_READS) {
            P->DrainReads = 0;
            if (min(P->Cap, Used) > PWR_FLOOR) {
                P->Cap = min(P->Cap, Used) - 1;
                if (P->SinceRaise < PWR_RELAPSE_READS) {
                    P->RoomNeeded = min(P->RoomNeeded * 2, PWR_ROOM_READS_MAX);
                    P->SinceRaise = PWR_RELAPSE_READS;
                }
            }
        }
    } else if (Room && P->Cap < Top) {
        P->DrainReads = 0;
        if (++P->RoomReads >= P->RoomNeeded) {
            P->RoomReads = 0;
            ++P->Cap;
            P->SinceRaise = 0;
        }
    } else {
        P->DrainReads = P->RoomReads = 0;
    }
    P->Limit = (P->Cap < Top) ? PWR_LIMIT_CHARGER : PWR_LIMIT_NONE;
}
