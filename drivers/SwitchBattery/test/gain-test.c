/* PC test of src/swbat-gain.inc: gcc -Wall -Wextra -o gain-test gain-test.c && ./gain-test */
#include <stdio.h>
typedef int LONG; typedef long long LONGLONG; typedef unsigned short USHORT; typedef short SHORT;
#include "../src/swbat-gain.inc"
static int fails;
#define EQ(a, b) do { long x = (a), y = (b); if (x != y) { ++fails; printf("FAIL line %d: %ld, expected %ld\n", __LINE__, x, y); } } while (0)
int main(void)
{
    int r;
    /* reset gauge: as in v9..v14 (rounded instead of cut) */
    EQ(SwBatMa(1758, 0x4000), 549); EQ(SwBatMa((USHORT)-4160, 0x4000), -1300); EQ(SwBatMah(2000, 0x4000), 2000);
    EQ(SwBatQhMah((USHORT)-32768, 0x4000), -32768);
    /* set up by the original system: the values hekate shows (0x2476 = 4667 mAh) */
    EQ(SwBatMah(0x2476, 0x7FFF), 4667); EQ(SwBatMah(9414, 0x7FFF), 4707);
    EQ(SwBatMa((USHORT)-1734, 0x7FFF), -271); EQ(SwBatMah(0xFFFF, 0x7FFF), 32769);
    /* unusable gain values count as 1.0 */
    EQ(SwBatMah(100, 0), 100); EQ(SwBatMah(100, 0xFFFF), 100); EQ(SwBatMah(100, 0x0FFF), 100); EQ(SwBatMah(100, 0x1000), 400);
    /* same current, both gains: the same mA within rounding; the sign is kept */
    for (r = -16000; r <= 16000; ++r) {
        LONG a = SwBatMa((USHORT)(SHORT)r, 0x4000), b = SwBatMa((USHORT)(SHORT)(2 * r), 0x7FFF);
        if (a - b > 1 || b - a > 1 || (long)a * r < 0) { ++fails; printf("FAIL raw %d: %d %d\n", r, a, b); break; }
    }
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
