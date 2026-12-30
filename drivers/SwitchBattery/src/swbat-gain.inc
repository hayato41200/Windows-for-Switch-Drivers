/* v15: scale of the gauge's current and capacity registers. No kernel calls: also built by test/gain-test.c.
 * With the 5 mOhm sense resistor 1 LSB is 0.3125 mA or 1 mAh at gain 1.0 (CGAIN 0x4000, the chip default). The
 * original system sets CGAIN 0x7FFF (2.0): 1 LSB is then 0.15625 mA or 0.5 mAh. A CGAIN out of range counts as 1.0. */
#define GAUGE_CGAIN_ONE 0x4000

static LONG SwBatScale(LONG Raw, LONG Mul, LONG Div, USHORT CGain)
{
    LONG Gain = (CGain < 0x1000 || CGain > 0x7FFF) ? GAUGE_CGAIN_ONE : (LONG)CGain;
    LONGLONG Num = (LONGLONG)Raw * Mul * GAUGE_CGAIN_ONE, Den = (LONGLONG)Div * Gain;

    return (LONG)((Num + (Num < 0 ? -Den / 2 : Den / 2)) / Den);
}

static LONG SwBatMa(USHORT Raw, USHORT CGain)   { return SwBatScale((SHORT)Raw, 5, 16, CGain); }   /* signed register */
static LONG SwBatQhMah(USHORT Raw, USHORT CGain) { return SwBatScale((SHORT)Raw, 1, 1, CGain); }   /* signed register */
static LONG SwBatMah(USHORT Raw, USHORT CGain)  { return SwBatScale(Raw, 1, 1, CGain); }
