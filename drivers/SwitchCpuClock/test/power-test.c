/* PC test of src/swcpu-power.inc: gcc -Wall -Wextra -o power-test power-test.c && ./power-test */
#include <stdio.h>
#include <string.h>
typedef unsigned int ULONG; typedef int LONG; typedef unsigned char BOOLEAN;
#define VOID void
#define TRUE 1
#define FALSE 0
#define min(a, b) ((a) < (b) ? (a) : (b))
#include "../src/swcpu-power.inc"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { ++fails; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static SWCPU_POWER P;
static void run(int n, ULONG top, ULONG used, int online, int charging, LONG ma, ULONG pct)
{ while (n-- > 0) SwPowerStep(&P, top, used, (BOOLEAN)online, (BOOLEAN)charging, ma, pct, 80); }

/* The charger gives the system SupplyMw; the CPU at a profile and the rest take the load. */
static int sim(int supplyMw, int otherMw, ULONG top, int readings, int *changes, double startPct)
{
    static const int cpuMw[7] = { 900, 1700, 2300, 3100, 3700, 4300, 4900 };
    double pct = startPct; ULONG last; int i, late = 0;
    SwPowerReset(&P, 6); last = 6; *changes = 0;
    for (i = 0; i < readings; ++i) {
        ULONG use = min(top, P.Cap);
        LONG ma = (LONG)((supplyMw - otherMw - cpuMw[use]) / 3.9);
        if (ma > 2000) ma = 2000;
        pct += ma * (10.0 / 3600) / 4310 * 100; if (pct > 100) pct = 100; if (pct < 0) pct = 0;
        SwPowerStep(&P, top, use, 1, 1, ma, (ULONG)pct, 80);
        if (i > 0 && P.Cap != last) { ++*changes; if (i > readings / 2) ++late; }
        last = P.Cap;
    }
    printf("  supply %5d mW other %5d mW top %u: end %.0f %%, cap %u, limit %u, changes %d (%d in the second half)\n",
           supplyMw, otherMw, top, pct, P.Cap, P.Limit, *changes, late);
    return (int)pct;
}

int main(void)
{
    int ch, pct;
    /* drain while plugged in: one step per 3 readings, never below the default profile */
    SwPowerReset(&P, 6); run(2, 6, 6, 1, 1, -500, 60); CHECK(P.Cap == 6 && !P.Limit, "too early");
    run(1, 6, 6, 1, 1, -500, 60); CHECK(P.Cap == 5 && P.Limit == 1, "cap %u limit %u", P.Cap, P.Limit);
    run(60, 6, 6, 1, 1, -500, 60); CHECK(P.Cap == 1 && P.Limit == 1, "floor: cap %u", P.Cap);
    /* the cap starts from what really ran */
    SwPowerReset(&P, 6); run(3, 6, 3, 1, 1, -500, 60); CHECK(P.Cap == 2, "used: cap %u", P.Cap);
    /* the CPU already at the default or below: nothing to take away */
    SwPowerReset(&P, 6); run(30, 6, 1, 1, 1, -500, 60); CHECK(P.Cap == 6 && !P.Limit, "idle CPU: cap %u", P.Cap);
    /* a short dip (the charger limit is lost for one reading) does nothing */
    SwPowerReset(&P, 6); run(2, 6, 6, 1, 1, -900, 60); run(1, 6, 6, 1, 1, 200, 60); run(2, 6, 6, 1, 1, -900, 60);
    CHECK(P.Cap == 6, "dip: cap %u", P.Cap);
    /* full enough: no limit; an old one goes at guard + 5 */
    SwPowerReset(&P, 6); run(30, 6, 6, 1, 1, -900, 85); CHECK(P.Cap == 6 && !P.Limit, "full: cap %u", P.Cap);
    run(3, 6, 6, 1, 1, -900, 79); CHECK(P.Cap == 5, "79 %%: cap %u", P.Cap);
    run(9, 6, 5, 1, 1, -900, 82); CHECK(P.Cap == 5 && P.Limit == 1, "82 %%: cap %u", P.Cap);
    run(1, 6, 5, 1, 1, 100, 85); CHECK(P.Cap == 6 && !P.Limit, "85 %%: cap %u", P.Cap);
    /* on battery: as before, no limit */
    SwPowerReset(&P, 6); run(3, 6, 6, 1, 1, -900, 60); run(1, 6, 5, 0, 0, -900, 60); CHECK(P.Cap == 6 && !P.Limit, "unplugged");
    run(50, 6, 6, 0, 0, -1500, 40); CHECK(P.Cap == 6 && !P.Limit, "on battery");
    /* nearly empty: default profile, plugged in or not, until 20 % or really charging */
    run(1, 6, 6, 0, 0, -1500, 15); CHECK(P.Cap == 1 && P.Limit == 2, "low: cap %u limit %u", P.Cap, P.Limit);
    run(1, 6, 1, 1, 1, 100, 16); CHECK(P.Limit == 2, "low, weak charge");
    run(1, 6, 1, 1, 1, 900, 16); CHECK(P.Limit == 1 && P.Cap == 1, "low ends: cap %u limit %u", P.Cap, P.Limit);
    run(6, 6, 1, 1, 1, 900, 17); CHECK(P.Cap == 2, "first step up: cap %u", P.Cap);
    run(40, 6, 6, 1, 1, 900, 30); CHECK(P.Cap == 6 && !P.Limit, "all the way up: cap %u", P.Cap);
    /* a step up that brings the drain back doubles the wait */
    SwPowerReset(&P, 6); run(3, 6, 6, 1, 1, -500, 60); run(6, 6, 5, 1, 1, 400, 60); CHECK(P.Cap == 6, "raise");
    run(3, 6, 6, 1, 1, -500, 60); CHECK(P.Cap == 5 && P.RoomNeeded == 12, "relapse: needed %u", P.RoomNeeded);
    run(11, 6, 5, 1, 1, 400, 60); CHECK(P.Cap == 5, "still waiting"); run(1, 6, 5, 1, 1, 400, 60); CHECK(P.Cap == 6, "raise 2");
    /* charge ended (no current) counts as room; a small charge does not */
    SwPowerReset(&P, 6); run(3, 6, 6, 1, 1, -500, 60); run(30, 6, 5, 1, 1, 100, 60); CHECK(P.Cap == 5, "small charge");
    run(6, 6, 5, 1, 0, 0, 60); CHECK(P.Cap == 6, "charge ended");
    /* the user changes the automatic mode's cap */
    SwPowerReset(&P, 6); run(1, 3, 3, 1, 1, 500, 60); CHECK(P.Cap == 3 && !P.Limit, "top 3");
    run(1, 6, 3, 1, 1, 500, 60); CHECK(P.Cap == 6 && !P.Limit, "top 6");
    run(3, 6, 6, 1, 1, -500, 60); run(1, 3, 3, 1, 1, 0, 60); CHECK(P.Cap == 3 && !P.Limit, "top below the limit: %u", P.Cap);

    printf("simulated 6 hours:\n");
    pct = sim(15000, 7000, 6, 2160, &ch, 60); CHECK(P.Cap == 6 && ch == 0, "good charger");
    pct = sim(10000, 7000, 6, 2160, &ch, 60); CHECK(pct >= 55, "weak charger: %d %%", pct); CHECK(ch < 60, "hunting: %d", ch);
    pct = sim(9000, 7000, 6, 2160, &ch, 60); CHECK(pct >= 55, "weaker charger: %d %%", pct); CHECK(ch < 60, "hunting: %d", ch);
    pct = sim(5000, 7000, 6, 2160, &ch, 60); CHECK(P.Cap == 1, "hopeless charger: cap %u", P.Cap);
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
