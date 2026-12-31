/* toolutil.c - Toolbox calls that only compute (see toolutil.h).
 *
 * Results follow a Quadra's ROM, compared call by call with tools/rom_check.py. The
 * exceptions are FracSin and FracCos, which are correctly rounded here (the ROM is off
 * by up to 600 units of 2^-30), and the colour conversions, which follow Executor's
 * (MIT, Abacus Research and Development; the ROM side could not be run). */
#include "macrecomp/toolutil.h"
#include "macrecomp/m68k.h"

#include <math.h>

#define MAXFIX 0x7FFFFFFF
#define MINFIX (-0x7FFFFFFF - 1)

static uint32_t pop16(void) { const uint32_t v = m68k_r16(SP); SP += 2; return v; }
static uint32_t pop32(void) { const uint32_t v = m68k_r32(SP); SP += 4; return v; }

/* ---- fixed point ---- */

/* a / 2^shift, halves away from zero, kept within 32 bits. */
static int32_t scaled(int64_t a, int shift)
{
    const int64_t half = (int64_t)1 << (shift - 1);
    const int64_t r = a < 0 ? -((-a + half) >> shift) : (a + half) >> shift;
    return r > MAXFIX ? MAXFIX : r < MINFIX ? MINFIX : (int32_t)r;
}

static int bits(uint64_t v) { int n = 0; while (v) { v >>= 1; n++; } return n; }

/* a * 2^shift / b, halves away from zero. Quotients that must be below one half by the
 * lengths of the operands are 0, even some that are not below it. */
static int32_t fix_divide(int32_t a, int32_t b, int shift)
{
    const int negative = (a < 0) != (b < 0);
    const uint64_t n = (uint64_t)(a < 0 ? -(int64_t)a : a), d = (uint64_t)(b < 0 ? -(int64_t)b : b);
    if (!d) return a < 0 ? MINFIX : MAXFIX;
    if (bits(d) - bits(n) > shift) return 0;
    const uint64_t q = ((n << shift) + d / 2) / d;
    if (q > MAXFIX) return negative ? MINFIX : MAXFIX;
    return negative ? -(int32_t)q : (int32_t)q;
}

static int32_t fix_ratio(int32_t n, int32_t d)
{
    if (!d) return n < 0 ? -MAXFIX : MAXFIX;
    const int64_t q = (int64_t)n * 65536 / d;       /* toward zero */
    return q > MAXFIX ? MINFIX : (int32_t)q;
}

/* The sine of a Fixed angle as a Fract. The circle is eight times 0xC910, which is what
 * pi/4 is as a Fixed, so whole turns do not drift. */
static int32_t frac_sin(uint32_t angle)
{
    enum { OCTANT = 0xC910 };
    int64_t x = (int32_t)angle % (8 * OCTANT);
    if (x < 0) x += 8 * OCTANT;
    const int octant = (int)(x / OCTANT);
    double v;
    x %= 4 * OCTANT;
    switch (octant & 3) {
    case 0:  v = sin((double)x / 65536); break;
    case 1: case 2: v = cos((double)(x - 2 * OCTANT) / 65536); break;
    default: v = sin((double)(4 * OCTANT - x) / 65536); break;
    }
    v *= 1 << 30;
    if (octant >= 4) v = -v;
    return (int32_t)(v < 0 ? v - 0.5 : v + 0.5);
}

static void long_multiply(void)
{
    const uint32_t to = pop32();
    const int32_t b = (int32_t)pop32(), a = (int32_t)pop32();
    const int64_t r = (int64_t)a * b;
    m68k_w32(to, (uint32_t)((uint64_t)r >> 32));
    m68k_w32(to + 4, (uint32_t)r);
}

/* QuickDraw's Random: the seed is 126 bytes below thePort, which (A5) points at. */
static uint32_t random_(void)
{
    const uint32_t at = m68k_r32(M.a[5]) - 126;
    uint32_t seed = m68k_r32(at);
    if (seed & 0x80000000u) seed = (seed & 0x7FFFFFFF) + 1;
    seed = (uint32_t)((uint64_t)seed * 16807 % 0x7FFFFFFF);
    m68k_w32(at, seed);
    return (seed & 0xFFFF) == 0x8000 ? 0 : seed & 0xFFFF;
}

/* ---- strings (Mac Roman) ---- */
static uint8_t without_mark(uint8_t c)
{
    static const char plain[] = "AACENOUaaaaaaceeeeiiiinooooouuuu";     /* 0x80..0x9F */
    if (c >= 0x80 && c < 0xA0) return (uint8_t)plain[c - 0x80];
    switch (c) {
    case 0xAF: case 0xCD: return 'O';
    case 0xBB: return 'a';
    case 0xBC: case 0xBF: return 'o';
    case 0xCB: case 0xCC: return 'A';
    case 0xD8: return 'y';
    default:   return c;
    }
}

static uint8_t upper(uint8_t c)
{
    static const uint8_t pairs[][2] = {
        { 0x88, 0xCB }, { 0x8A, 0x80 }, { 0x8B, 0xCC }, { 0x8C, 0x81 }, { 0x8D, 0x82 }, { 0x8E, 0x83 }, { 0x96, 0x84 },
        { 0x9A, 0x85 }, { 0x9B, 0xCD }, { 0x9F, 0x86 }, { 0xBE, 0xAE }, { 0xBF, 0xAF }, { 0xCF, 0xCE } };
    if (c >= 'a' && c <= 'z') return (uint8_t)(c - 32);
    if (c >= 0x80)
        for (unsigned i = 0; i < sizeof pairs / 2; i++) if (pairs[i][0] == c) return pairs[i][1];
    return c;
}

/* The trap word's flag bits: 0x0200 ignore diacritical marks, 0x0400 case matters. */
static uint8_t folded(uint8_t c, uint16_t word)
{
    if (word & 0x0200) c = without_mark(c);
    if (!(word & 0x0400)) c = upper(c);
    return c;
}

static uint32_t compare_strings(uint16_t word)      /* 0: equal */
{
    const uint32_t n = M.d[0] & 0xFFFF;
    if (M.d[0] >> 16 != n) return 1;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t a = (uint8_t)m68k_r8(M.a[0] + i), b = (uint8_t)m68k_r8(M.a[1] + i);
        if (a == 0xCA) a = ' ';                     /* a space that does not break */
        if (b == 0xCA) b = ' ';
        if (folded(a, word) != folded(b, word)) return 1;
    }
    return 0;
}

static void upper_string(uint16_t word)
{
    for (uint32_t i = 0; i < (M.d[0] & 0xFFFF); i++) {
        const uint8_t c = (uint8_t)m68k_r8(M.a[0] + i);
        m68k_w8(M.a[0] + i, c == '`' ? 'a' : folded(c, word & 0x0200));     /* the ROM does this to ` */
    }
}

static uint32_t put(uint32_t at, uint8_t c) { m68k_w8(at, c); return at + 1; }

static uint32_t put_number(uint32_t at, uint32_t v, int width)
{
    uint8_t d[10];
    int n = 0;
    do { d[n++] = (uint8_t)('0' + v % 10); v /= 10; } while (v || n < width);
    while (n) at = put(at, d[--n]);
    return at;
}

static void number_to_string(uint32_t v, uint32_t to)
{
    uint32_t at = to + 1;
    if (v & 0x80000000u) { at = put(at, '-'); v = 0 - v; }
    at = put_number(at, v, 1);
    m68k_w8(to, at - to - 1);
}

static uint32_t string_to_number(uint32_t from)
{
    const uint32_t n = m68k_r8(from);
    uint32_t i = 1, v = 0;
    int negative = 0;
    if (n && (m68k_r8(from + 1) == '-' || m68k_r8(from + 1) == '+')) negative = m68k_r8(from + i++) == '-';
    for (; i <= n; i++) v = v * 10 + (m68k_r8(from + i) & 15);
    return negative ? 0 - v : v;
}

/* ---- dates: seconds since 1904, up to 2040 (so every fourth year is a leap year) ---- */
typedef struct { uint32_t year, month, day, hour, minute, second, weekday; } Date;
static const uint16_t month_start[13] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 365 };

static Date date_of(uint32_t secs)
{
    const uint32_t days = secs / 86400, left = secs % 86400, cycle = days % 1461;
    Date d;
    const uint32_t in_cycle = cycle < 366 ? 0 : (cycle - 1) / 365;
    uint32_t day = in_cycle ? cycle - 1 - in_cycle * 365 : cycle;           /* of the year, from 0 */
    const int leap = !in_cycle;
    d.year = 1904 + days / 1461 * 4 + in_cycle;
    d.weekday = (days + 5) % 7 + 1;
    d.month = 1;
    while (day >= (uint32_t)month_start[d.month] + (leap && d.month >= 2)) d.month++;
    d.day = day - month_start[d.month - 1] - (leap && d.month > 2) + 1;
    d.hour = left / 3600;
    d.minute = left / 60 % 60;
    d.second = left % 60;
    return d;
}

static uint32_t seconds_of(uint32_t rec)
{
    int32_t f[6];
    for (uint32_t i = 0; i < 6; i++) f[i] = (int16_t)m68k_r16(rec + 2 * i);
    if (f[1] < 1 || f[1] > 12) { f[0] += (f[1] - 1) / 12; f[1] = (f[1] - 1) % 12 + 1; if (f[1] < 1) { f[1] += 12; f[0]--; } }
    const int32_t y = f[0] - 1904, leap = (y & 3) == 0;
    const int64_t days = (int64_t)y * 365 + ((y + 3) >> 2) + month_start[f[1] - 1] + (leap && f[1] > 2) + f[2] - 1;
    return (uint32_t)((days * 1440 + (uint16_t)(f[3] * 60 + f[4])) * 60 + (uint16_t)f[5]);
}

/* IUTimePString with the caller's international resource (itl0). */
static void time_string(uint32_t secs, int with_seconds, uint32_t to, uint32_t itl)
{
    enum { CYCLE = 10, FORMAT = 11, MORNING = 12, EVENING = 16, SEPARATOR = 20, SUFFIX = 21 };
    const Date d = date_of(secs);
    const uint32_t cycle = m68k_r8(itl + CYCLE), format = m68k_r8(itl + FORMAT);
    const uint8_t sep = (uint8_t)m68k_r8(itl + SEPARATOR);
    uint32_t hour = d.hour, at = to + 1, mark;
    if (cycle) { hour %= 12; if (cycle == 255 && !hour) hour = 12; }
    at = put_number(at, hour, format & 0x80 ? 2 : 1);
    at = put_number(put(at, sep), d.minute, format & 0x40 ? 2 : 1);
    if (with_seconds) at = put_number(put(at, sep), d.second, format & 0x20 ? 2 : 1);
    if (cycle) mark = itl + (d.hour < 12 ? MORNING : EVENING);
    else mark = itl + SUFFIX + (d.hour < 12 ? 0 : 4);
    for (uint32_t i = 0; i < 4; i++) if (m68k_r8(mark + i)) at = put(at, (uint8_t)m68k_r8(mark + i));
    m68k_w8(to, at - to - 1);
}

/* ---- colours: SmallFract components, 65535 is 1 (after Executor's qCConv.cpp) ---- */
static uint32_t part(uint32_t a, uint32_t b) { return (uint32_t)((uint64_t)a * b / 65535); }
static uint32_t degrees(uint32_t a) { return a * 65535 / 360; }

static void rgb_to_hsv(uint32_t from, uint32_t to)
{
    const uint32_t r = m68k_r16(from), g = m68k_r16(from + 2), b = m68k_r16(from + 4);
    const uint32_t most = r > g ? (r > b ? r : b) : g > b ? g : b, least = r < g ? (r < b ? r : b) : g < b ? g : b;
    const uint32_t delta = most - least, s = most ? (uint32_t)((uint64_t)delta * 65535 / most) : 0;
    uint32_t h = 0;
    if (s) {
        uint32_t base, p, q;                        /* the hue is base, plus p's or minus q's share of 60 degrees */
        if (r == most)      { p = g; q = b; base = p >= q ? 0 : degrees(360); }
        else if (g == most) { p = b; q = r; base = degrees(120); }
        else                { p = r; q = g; base = degrees(240); }
        const uint32_t share = part((uint32_t)((uint64_t)(p > q ? p - q : q - p) * 65535 / delta), degrees(60));
        h = p >= q ? base + share : base - share;
    }
    m68k_w16(to, h);
    m68k_w16(to + 2, s);
    m68k_w16(to + 4, most);
}

static void hsv_to_rgb(uint32_t from, uint32_t to)
{
    const uint32_t h = m68k_r16(from), s = m68k_r16(from + 2), v = m68k_r16(from + 4);
    uint32_t r = v, g = v, b = v;
    if (s) {
        const uint32_t sextant = h * 6 / 65535, f = 6 * (h - degrees(sextant * 60));
        const uint32_t p = part(v, 65535 - s), q = part(v, 65535 - part(s, f)), t = part(v, 65535 - part(s, 65535 - f));
        switch (sextant) {
        case 0:  g = t; b = p; break;
        case 1:  r = q; b = p; break;
        case 2:  r = p; b = t; break;
        case 3:  r = p; g = q; break;
        case 4:  r = t; g = p; break;
        default: g = p; b = q; break;
        }
    }
    m68k_w16(to, r);
    m68k_w16(to + 2, g);
    m68k_w16(to + 4, b);
}

/* ---- the traps ---- */
static int package(uint16_t word, uint32_t args)    /* args: past the selector */
{
    const int op = (int)m68k_r16(args - 2);
    switch (word) {
    case 0xA9EB: case 0xA9EC: {                                         /* FP68K, Elems68K */
        const int n = sane_operands(word == 0xA9EC, op);
        const uint32_t a = m68k_r32(args), b = n > 1 ? m68k_r32(args + 4) : 0, c = n > 2 ? m68k_r32(args + 8) : 0;
        if (!(word == 0xA9EC ? sane_elems(op, a, b, c) : sane_fp68k(op, a, b, c))) return 0;
        SP = args + 4u * (uint32_t)n;
        return 1;
    }
    case 0xA9EE:                                                        /* Pack7 */
        if (op == 0) number_to_string(M.d[0], M.a[0]);
        else if (op == 1) M.d[0] = string_to_number(M.a[0]);
        else return 0;
        SP = args;
        return 1;
    case 0xA9ED: {                                                      /* Pack6 */
        const uint32_t itl = m68k_r32(args);
        if (op != 0x10 || !itl) return 0;                               /* IUTimePString */
        time_string(m68k_r32(args + 10), m68k_r8(args + 8) != 0, m68k_r32(args + 4), m68k_r32(itl));
        SP = args + 14;
        return 1;
    }
    case 0xA82E:                                                        /* Pack12 */
        if (op == 7) hsv_to_rgb(m68k_r32(args + 4), m68k_r32(args));
        else if (op == 8) rgb_to_hsv(m68k_r32(args + 4), m68k_r32(args));
        else return 0;
        SP = args + 8;
        return 1;
    default: return 0;
    }
}

static int toolbox_trap(uint16_t word)
{
    int32_t a, b;
    switch (word) {
    case 0xA9EB: case 0xA9EC: case 0xA9ED: case 0xA9EE: case 0xA82E: return package(word, SP + 2);
    case 0xA84D: b = (int32_t)pop32(); a = (int32_t)pop32(); m68k_w32(SP, (uint32_t)fix_divide(a, b, 16)); return 1;
    case 0xA84B: b = (int32_t)pop32(); a = (int32_t)pop32(); m68k_w32(SP, (uint32_t)fix_divide(a, b, 30)); return 1;
    case 0xA868: b = (int32_t)pop32(); a = (int32_t)pop32(); m68k_w32(SP, (uint32_t)scaled((int64_t)a * b, 16)); return 1;
    case 0xA84A: b = (int32_t)pop32(); a = (int32_t)pop32(); m68k_w32(SP, (uint32_t)scaled((int64_t)a * b, 30)); return 1;
    case 0xA869: b = (int16_t)pop16(); a = (int16_t)pop16(); m68k_w32(SP, (uint32_t)fix_ratio(a, b)); return 1;
    case 0xA86C: a = scaled((int32_t)pop32(), 16); m68k_w16(SP, (uint32_t)(a > 32767 ? 32767 : a)); return 1;
    case 0xA848: { const uint32_t x = pop32(); m68k_w32(SP, (uint32_t)frac_sin(x)); return 1; }
    case 0xA847: { const uint32_t x = pop32(); m68k_w32(SP, (uint32_t)frac_sin(x + 2 * 0xC910)); return 1; }
    case 0xA867: long_multiply(); return 1;
    case 0xA861: m68k_w16(SP, random_()); return 1;
    case 0xA9C6: {                                                      /* SecondsToDate: registers, though a Toolbox trap */
        const Date d = date_of(M.d[0]);
        const uint32_t f[7] = { d.year, d.month, d.day, d.hour, d.minute, d.second, d.weekday };
        for (uint32_t i = 0; i < 7; i++) m68k_w16(M.a[0] + 2 * i, f[i]);
        return 1;
    }
    case 0xA9C7: M.d[0] = seconds_of(M.a[0]); return 1;
    default: return 0;
    }
}

int tu_trap(uint16_t word)
{
    if (!(word & 0x0800)) {
        switch (word & 0xF0FF) {
        case 0xA03C: M.d[0] = compare_strings(word); break;
        case 0xA054: upper_string(word); break;
        default: return 0;
        }
        fl_logic(M.d[0], 2);
        return 1;
    }
    if (word & 0x0400) {                            /* auto-pop: the return address lies on top */
        const uint32_t ret = m68k_r32(SP);
        SP += 4;
        const int done = toolbox_trap((uint16_t)(word & ~0x0400));
        SP -= 4;
        m68k_w32(SP, ret);
        return done;
    }
    return toolbox_trap(word);
}
