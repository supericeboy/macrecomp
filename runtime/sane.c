/* sane.c - Standard Apple Numerics: FP68K and Elems68K.
 *
 * The arithmetic is done here on 64-bit significands, so results are the same on every
 * host, whatever its long double is. Written from the Apple Numerics Manual, 2nd
 * edition; results were compared with a Quadra's ROM (tools/rom_check.py).
 *
 * The environment word (rounding, precision, exception flags) is the program's own, in
 * low memory. Halts are not taken. */
#include "macrecomp/toolutil.h"
#include "macrecomp/m68k.h"

#include <float.h>
#include <math.h>
#include <string.h>

enum { FPSTATE = 0xA4A };                       /* low memory: environment, halt vector */
enum { INVALID = 0x100, UNDERFLOW_ = 0x200, OVERFLOW_ = 0x400, DIVBYZERO = 0x800, INEXACT = 0x1000 };
enum { NEAREST, UPWARD, DOWNWARD, TOWARDZERO };
enum { NAN_SQRT = 1, NAN_ADD = 2, NAN_DIV = 4, NAN_MUL = 8, NAN_REM = 9, NAN_COMP = 20, NAN_TRIG = 33 };
#define TOP (1ull << 63)
#define EMAX 0x7FFF

static uint32_t env(void) { return m68k_r16(FPSTATE); }
static void signal_(uint32_t f) { m68k_w16(FPSTATE, env() | f); }
static int direction(void) { return (int)(env() >> 13 & 3); }

/* ---- 128-bit helpers ---- */
static uint64_t mul64(uint64_t a, uint64_t b, uint64_t *lo)
{
    const uint64_t al = (uint32_t)a, ah = a >> 32, bl = (uint32_t)b, bh = b >> 32;
    const uint64_t ll = al * bl, lh = al * bh, hl = ah * bl, hh = ah * bh;
    const uint64_t mid = (ll >> 32) + (uint32_t)lh + (uint32_t)hl;
    *lo = mid << 32 | (uint32_t)ll;
    return hh + (lh >> 32) + (hl >> 32) + (mid >> 32);
}

/* hi:lo shifted right by n, with everything shifted out kept as a sticky low bit. */
static void shift_right(uint64_t *hi, uint64_t *lo, int n)
{
    if (n <= 0) return;
    if (n >= 128) { *lo = (*hi | *lo) != 0; *hi = 0; return; }
    if (n >= 64) {
        const uint64_t lost = *lo | (n > 64 ? *hi << (128 - n) : 0);
        *lo = (n > 64 ? *hi >> (n - 64) : *hi) | (lost != 0);
        *hi = 0;
        return;
    }
    const uint64_t lost = *lo << (64 - n);
    *lo = *lo >> n | *hi << (64 - n) | (lost != 0);
    *hi >>= n;
}

/* ---- numbers ---- */
static int is_nan(Ext x)  { return x.e == EMAX && x.m << 1; }
static int is_inf(Ext x)  { return x.e == EMAX && !(x.m << 1); }
static int is_zero(Ext x) { return x.e != EMAX && !x.m; }
static Ext make_nan(int code) { signal_(INVALID); return (Ext){ 0, EMAX, (uint64_t)(0x4000 | code) << 48 }; }
static Ext infinity(int s) { return (Ext){ s, EMAX, 0 }; }

/* One of the operands is a NaN: that one, made quiet. */
static Ext pass_nan(Ext dst, Ext src)
{
    Ext r = is_nan(src) ? src : dst;
    if (is_nan(dst) && is_nan(src)) r = (dst.m >> 48 & 0xFF) > (src.m >> 48 & 0xFF) ? dst : src;
    if ((is_nan(dst) && !(dst.m >> 62 & 1)) || (is_nan(src) && !(src.m >> 62 & 1))) signal_(INVALID);
    r.m |= 1ull << 62;
    return r;
}

static Ext normal(Ext x)                        /* a finite nonzero number with its top bit set */
{
    while (!(x.m & TOP)) { x.m <<= 1; x.e--; }
    return x;
}

static int rounds_up(int s, int odd, uint64_t half_and_rest)
{
    switch (direction()) {
    case NEAREST:  return half_and_rest > TOP || (half_and_rest == TOP && odd);
    case UPWARD:   return !s && half_and_rest;
    case DOWNWARD: return s && half_and_rest;
    default:       return 0;
    }
}

/* Rounds hi.lo (hi with its top bit set) to `bits` significant bits, with exponents
 * from emin (the lowest normal one) to emax. */
static Ext rounded_to(int s, int e, uint64_t hi, uint64_t lo, int bits, int emin, int emax)
{
    const int cut = 64 - bits;
    int tiny = 0;
    uint64_t rest;
    if (e < emin) { shift_right(&hi, &lo, emin - e); e = emin; tiny = 1; }
    if (cut) { rest = hi << bits | lo >> cut | (lo << bits != 0); hi = hi >> cut << cut; }
    else rest = lo;
    if (rest) {
        signal_(INEXACT | (tiny ? UNDERFLOW_ : 0));
        if (rounds_up(s, (int)(hi >> cut & 1), rest)) {
            hi += 1ull << cut;
            if (!hi) { hi = TOP; e++; }         /* carried out of the top */
        }
    }
    if (e > emax) {
        const int d = direction();
        signal_(OVERFLOW_ | INEXACT);
        if (d == TOWARDZERO || (d == UPWARD && s) || (d == DOWNWARD && !s))
            return (Ext){ s, emax, ~0ull >> cut << cut };
        return infinity(s);
    }
    return (Ext){ s, hi ? e : 0, hi };
}

static Ext rounded(int s, int e, uint64_t hi, uint64_t lo)
{
    switch (env() >> 5 & 3) {                   /* rounding precision */
    case 1:  return rounded_to(s, e, hi, lo, 53, 16383 - 1022, 16383 + 1023);
    case 2:  return rounded_to(s, e, hi, lo, 24, 16383 - 126, 16383 + 127);
    default: return rounded_to(s, e, hi, lo, 64, 0, EMAX - 1);
    }
}

Ext ext_read(uint32_t a)
{
    const uint32_t w = m68k_r16(a);
    return (Ext){ (int)(w >> 15), (int)(w & EMAX), (uint64_t)m68k_r32(a + 2) << 32 | m68k_r32(a + 6) };
}

void ext_write(uint32_t a, Ext x)
{
    m68k_w16(a, (uint32_t)(x.s << 15 | x.e));
    m68k_w32(a + 2, (uint32_t)(x.m >> 32));
    m68k_w32(a + 6, (uint32_t)x.m);
}

/* ---- arithmetic ---- */
static Ext add(Ext a, Ext b)                    /* a: destination, b: source */
{
    if (is_nan(a) || is_nan(b)) return pass_nan(a, b);
    if (is_inf(a) || is_inf(b)) {
        if (is_inf(a) && is_inf(b) && a.s != b.s) return make_nan(NAN_ADD);
        return is_inf(a) ? a : b;
    }
    if (is_zero(a) && is_zero(b)) return (Ext){ a.s == b.s ? a.s : direction() == DOWNWARD, 0, 0 };
    if (is_zero(a)) { b = normal(b); return rounded(b.s, b.e, b.m, 0); }
    if (is_zero(b)) { a = normal(a); return rounded(a.s, a.e, a.m, 0); }
    a = normal(a); b = normal(b);
    if (a.e < b.e || (a.e == b.e && a.m < b.m)) { const Ext t = a; a = b; b = t; }
    uint64_t hi = b.m, lo = 0, rh, rl;
    shift_right(&hi, &lo, a.e - b.e);
    if (a.s == b.s) {
        rl = lo; rh = a.m + hi;
        if (rh < a.m) { shift_right(&rh, &rl, 1); rh |= TOP; a.e++; }
    } else {
        rl = 0 - lo; rh = a.m - hi - (lo != 0);
        if (!rh && !rl) return (Ext){ direction() == DOWNWARD, 0, 0 };
        while (!(rh & TOP)) { rh = rh << 1 | rl >> 63; rl <<= 1; a.e--; }
    }
    return rounded(a.s, a.e, rh, rl);
}

static Ext multiply(Ext a, Ext b)
{
    const int s = a.s ^ b.s;
    if (is_nan(a) || is_nan(b)) return pass_nan(a, b);
    if (is_inf(a) || is_inf(b)) return is_zero(a) || is_zero(b) ? make_nan(NAN_MUL) : infinity(s);
    if (is_zero(a) || is_zero(b)) return (Ext){ s, 0, 0 };
    a = normal(a); b = normal(b);
    uint64_t lo, hi = mul64(a.m, b.m, &lo);
    int e = a.e + b.e - 16383 + 1;
    if (!(hi & TOP)) { hi = hi << 1 | lo >> 63; lo <<= 1; e--; }
    return rounded(s, e, hi, lo);
}

static Ext divide(Ext a, Ext b)                 /* a / b */
{
    const int s = a.s ^ b.s;
    if (is_nan(a) || is_nan(b)) return pass_nan(a, b);
    if (is_inf(a)) return is_inf(b) ? make_nan(NAN_DIV) : infinity(s);
    if (is_inf(b)) return (Ext){ s, 0, 0 };
    if (is_zero(b)) {
        if (is_zero(a)) return make_nan(NAN_DIV);
        signal_(DIVBYZERO);
        return infinity(s);
    }
    if (is_zero(a)) return (Ext){ s, 0, 0 };
    a = normal(a); b = normal(b);
    int e = a.e - b.e + 16383;
    uint64_t r = a.m, q = 0;
    int over = 0;
    if (r < b.m) { over = (int)(r >> 63); r <<= 1; e--; }
    for (int i = 0; i < 64; i++) {              /* r < 2b here; `over` is its 65th bit */
        q <<= 1;
        if (over || r >= b.m) { r -= b.m; q |= 1; }
        over = (int)(r >> 63);
        r <<= 1;
    }
    /* The remainder against half the divisor decides the rounding. */
    const int more = over || r > b.m, half = !over && r == b.m;
    return rounded(s, e, q, more ? TOP | 1 : half ? TOP : r != 0);
}

static Ext square_root(Ext a)
{
    if (is_nan(a)) return pass_nan(a, a);
    if (is_zero(a)) return a;
    if (a.s) return make_nan(NAN_SQRT);
    if (is_inf(a)) return a;
    a = normal(a);
    const int odd = (a.e - 16383) & 1;
    const int e = ((a.e - 16383 - odd) / 2) + 16383;
    /* Digit by digit on the 128-bit radicand a.m * 2^(63 + odd). */
    uint64_t hi = odd ? a.m : a.m >> 1, lo = odd ? 0 : a.m << 63, root = 0, rh = 0, rl = 0;
    for (int i = 0; i < 64; i++) {
        rh = rh << 2 | rl >> 62;
        rl = rl << 2 | hi >> 62;
        hi = hi << 2 | lo >> 62;
        lo <<= 2;
        const uint64_t th = root >> 62, tl = root << 2 | 1;
        root <<= 1;
        if (rh > th || (rh == th && rl >= tl)) {
            rh = rh - th - (rl < tl);
            rl -= tl;
            root |= 1;
        }
    }
    const int more = rh || rl > root;           /* past the middle between two roots */
    return rounded(0, e, root, more ? TOP | 1 : rl != 0);
}

/* To an integral value: in the current direction, or toward zero. */
static Ext integral(Ext a, int truncate)
{
    if (is_nan(a)) return pass_nan(a, a);
    if (is_inf(a) || is_zero(a) || a.e >= 16383 + 63) return a;
    uint64_t hi = a.m, rest = 0;
    shift_right(&hi, &rest, 16383 + 63 - a.e);
    if (rest) {
        signal_(INEXACT);
        if (!truncate && rounds_up(a.s, (int)(hi & 1), rest)) hi++;
    }
    if (!hi) return (Ext){ a.s, 0, 0 };
    return normal((Ext){ a.s, 16383 + 63, hi });
}

/* -1 less, 0 equal, 1 greater, 2 unordered: a against b */
static int compare(Ext a, Ext b)
{
    if (is_nan(a) || is_nan(b)) return 2;
    if (is_zero(a) && is_zero(b)) return 0;
    if (is_zero(a)) return b.s ? 1 : -1;
    if (is_zero(b)) return a.s ? -1 : 1;
    if (a.s != b.s) return a.s ? -1 : 1;
    int c;
    if (is_inf(a) || is_inf(b)) c = is_inf(a) - is_inf(b);
    else {
        a = normal(a); b = normal(b);
        c = a.e != b.e ? (a.e > b.e ? 1 : -1) : a.m != b.m ? (a.m > b.m ? 1 : -1) : 0;
    }
    return a.s ? -c : c;
}

/* The remainder of a / b with the quotient rounded to nearest; its low seven bits. */
static Ext remainder_(Ext a, Ext b, int *quotient)
{
    *quotient = 0;
    if (is_nan(a) || is_nan(b)) return pass_nan(a, b);
    if (is_inf(a) || is_zero(b)) return make_nan(NAN_REM);
    if (is_zero(a) || is_inf(b)) return a;
    const int s = a.s, sign = a.s ^ b.s;
    a = normal(a); b = normal(b);
    unsigned q = 0;
    uint64_t r = a.m;
    int over = 0, e = a.e;
    if (e < b.e - 1) return a;
    for (; e >= b.e; e--) {
        q <<= 1;
        if (over || r >= b.m) { r -= b.m; q |= 1; }
        if (e > b.e) { over = (int)(r >> 63); r <<= 1; }
    }
    int neg = 0;
    if (a.e >= b.e) {                           /* r < b at b's scale: nearer to the next multiple? */
        const uint64_t left = b.m - r;
        if (r > left || (r == left && (q & 1))) { r = left; neg = 1; q++; }
        e = b.e;
    } else {                                    /* a is between b/4 and b, one place lower */
        if (r > b.m) { r = b.m + (b.m - r); neg = 1; q = 1; }
        e = a.e;
    }
    *quotient = sign ? -(int)(q & 127) : (int)(q & 127);
    if (!r) return (Ext){ s, 0, 0 };
    return normal((Ext){ s ^ neg, e, r });      /* always exact */
}

/* ---- formats: extended, double, single, -, integer, longint, comp ---- */
enum { F_EXT, F_DOUBLE, F_SINGLE, F_INT = 4, F_LONG, F_COMP };

static Ext from_integer(int64_t v)
{
    if (!v) return (Ext){ 0, 0, 0 };
    return normal((Ext){ v < 0, 16383 + 63, v < 0 ? 0 - (uint64_t)v : (uint64_t)v });
}

static Ext from_ieee(uint64_t bits, int width, int frac, int bias)
{
    const int s = (int)(bits >> (width - 1) & 1), top = (1 << (width - 1 - frac)) - 1;
    const int e = (int)(bits >> frac) & top;
    const uint64_t f = (bits & ((1ull << frac) - 1)) << (63 - frac);
    if (e == top) return (Ext){ s, EMAX, f };
    if (!e) return f ? normal((Ext){ s, 16383 - bias + 1, f }) : (Ext){ s, 0, 0 };
    return (Ext){ s, e - bias + 16383, f | TOP };
}

static uint64_t to_ieee(Ext x, int width, int frac, int bias)
{
    const uint64_t s = (uint64_t)x.s << (width - 1), top = ((1ull << (width - 1 - frac)) - 1) << frac;
    if (is_nan(x)) { x = pass_nan(x, x); return s | top | (x.m & ~TOP) >> (63 - frac); }
    if (!is_inf(x) && !is_zero(x)) {
        x = normal(x);
        x = rounded_to(x.s, x.e, x.m, 0, frac + 1, 16383 - bias + 1, 16383 + bias);
    }
    if (is_inf(x)) return s | top;
    if (is_zero(x)) return s;
    const uint64_t f = (x.m & ~TOP) >> (63 - frac);
    return s | (x.m & TOP ? (uint64_t)(x.e - 16383 + bias) << frac : 0) | f;
}

static Ext read_format(int f, uint32_t a)
{
    switch (f) {
    case F_DOUBLE: return from_ieee((uint64_t)m68k_r32(a) << 32 | m68k_r32(a + 4), 64, 52, 1023);
    case F_SINGLE: return from_ieee(m68k_r32(a), 32, 23, 127);
    case F_INT:    return from_integer((int16_t)m68k_r16(a));
    case F_LONG:   return from_integer((int32_t)m68k_r32(a));
    case F_COMP: {
        const uint64_t v = (uint64_t)m68k_r32(a) << 32 | m68k_r32(a + 4);
        return v == TOP ? make_nan(NAN_COMP) : from_integer((int64_t)v);
    }
    default:       return ext_read(a);
    }
}

static void write_format(int f, uint32_t a, Ext x)
{
    uint64_t v;
    switch (f) {
    case F_DOUBLE: v = to_ieee(x, 64, 52, 1023); m68k_w32(a, (uint32_t)(v >> 32)); m68k_w32(a + 4, (uint32_t)v); return;
    case F_SINGLE: m68k_w32(a, (uint32_t)to_ieee(x, 32, 23, 127)); return;
    case F_INT: case F_LONG: case F_COMP: {
        const int bits = f == F_INT ? 16 : f == F_LONG ? 32 : 64;
        const uint64_t least = 1ull << (bits - 1);          /* what an overflow gives */
        const uint32_t before = env();
        if (x.e != EMAX) x = integral(x, 0);
        if (x.e == EMAX || x.e > 16383 + 63) v = ~0ull;
        else v = x.m >> (16383 + 63 - x.e);
        if (x.e == EMAX || v > least || (v == least && (!x.s || f == F_COMP))) {
            m68k_w16(FPSTATE, before);
            signal_(INVALID);
            v = least;
        } else if (x.s) v = 0 - v;
        if (f == F_INT) m68k_w16(a, (uint32_t)v & 0xFFFF);
        else if (f == F_LONG) m68k_w32(a, (uint32_t)v);
        else { m68k_w32(a, (uint32_t)(v >> 32)); m68k_w32(a + 4, (uint32_t)v); }
        return;
    }
    default:
        if (is_nan(x)) x = pass_nan(x, x);
        ext_write(a, x);                        /* not rounded, whatever the precision */
    }
}

Ext ext_from_double(double v)
{
    uint64_t b;
    memcpy(&b, &v, 8);
    return from_ieee(b, 64, 52, 1023);
}

double ext_to_double(Ext x)
{
    const uint32_t e = env();
    const uint64_t b = to_ieee(x, 64, 52, 1023);
    double v;
    m68k_w16(FPSTATE, e);
    memcpy(&v, &b, 8);
    return v;
}

int sane_operands(int elems, int op)
{
    if (elems) return op & 0x4000 ? 3 : op & 0x8000 ? 2 : 1;
    switch (op & 0xFF) {
    case 0x01: case 0x03: case 0x05: case 0x07: case 0x0D: case 0x0F: case 0x12: case 0x14: case 0x16:
    case 0x15: case 0x17: case 0x19: case 0x1A: case 0x1B: return 1;
    case 0x09: case 0x0B: return 3;
    default:   return 2;
    }
}

int sane_fp68k(int op, uint32_t dst, uint32_t src, uint32_t src2)
{
    const int f = op >> 11 & 7;
    (void)src2;
    if (f == 3 || f == 7) return 0;
    switch (op & 0xFF) {
    case 0x00: ext_write(dst, add(ext_read(dst), read_format(f, src))); return 1;
    case 0x02: {
        Ext b = read_format(f, src);
        if (!is_nan(b)) b.s ^= 1;
        ext_write(dst, add(ext_read(dst), b));
        return 1;
    }
    case 0x04: ext_write(dst, multiply(ext_read(dst), read_format(f, src))); return 1;
    case 0x06: ext_write(dst, divide(ext_read(dst), read_format(f, src))); return 1;
    case 0x08: case 0x0A: {                     /* compare; 0A: unordered is invalid */
        const int c = compare(ext_read(dst), read_format(f, src));
        if (c == 2 && (op & 0xFF) == 0x0A) signal_(INVALID);
        M.x = M.n = M.c = c == -1;
        M.z = c == 0;
        M.v = c == 2;
        return 1;
    }
    case 0x0C: {
        int q;
        ext_write(dst, remainder_(ext_read(dst), read_format(f, src), &q));
        SET_DW(0, (uint32_t)q);
        return 1;
    }
    case 0x0E: write_format(F_EXT, dst, read_format(f, src)); return 1;
    case 0x10: write_format(f, dst, ext_read(src)); return 1;
    case 0x12: ext_write(dst, square_root(ext_read(dst))); return 1;
    case 0x14: ext_write(dst, integral(ext_read(dst), 0)); return 1;
    case 0x16: ext_write(dst, integral(ext_read(dst), 1)); return 1;
    case 0x01: m68k_w16(FPSTATE, m68k_r16(dst)); return 1;
    case 0x03: m68k_w16(dst, env()); return 1;
    case 0x0D: m68k_w8(dst, m68k_r8(dst) ^ 0x80); return 1;
    case 0x0F: m68k_w8(dst, m68k_r8(dst) & 0x7F); return 1;
    default:   return 0;
    }
}

/* ---- elementary functions ----
 * Through the host's mathematics library, in long double where that is an extended
 * format as well. The last bits can differ from Apple's. */
#if LDBL_MANT_DIG == 64
typedef long double Real;
#define FN(name) name##l
static Real to_real(Ext x)
{
    if (is_inf(x)) return x.s ? -HUGE_VALL : HUGE_VALL;
    const Real v = ldexpl((Real)x.m, x.e - 16383 - 63);
    return x.s ? -v : v;
}
static Ext from_real(Real v)
{
    int e;
    if (v == 0) return (Ext){ signbit(v) != 0, 0, 0 };
    if (isinf(v)) return infinity(v < 0);
    const Real m = frexpl(v < 0 ? -v : v, &e);
    const uint64_t bits = (uint64_t)ldexpl(m, 64);
    return rounded(v < 0, e - 1 + 16383, bits, 0);
}
#else
typedef double Real;
#define FN(name) name
static Real to_real(Ext x) { return ext_to_double(x); }
static Ext from_real(Real v) { return ext_from_double(v); }
#endif

int sane_elems(int op, uint32_t dst, uint32_t src, uint32_t src2)
{
    const Ext a = ext_read(dst);
    Ext b = { 0, 0, 0 };
    Real x, y = 0, r;
    (void)src2;
    if (op == 0x8010) b = from_integer((int16_t)m68k_r16(src));
    else if (op == 0x8012) b = ext_read(src);
    else if (op & 0xC000) return 0;
    if (is_nan(a) || is_nan(b)) { ext_write(dst, pass_nan(a, b)); return 1; }
    x = to_real(a);
    if (op & 0x8000) y = to_real(b);
    switch (op) {
    case 0x00: r = FN(log)(x); break;
    case 0x02: r = FN(log2)(x); break;
    case 0x04: r = FN(log1p)(x); break;
    case 0x06: r = FN(log1p)(x) / FN(log)((Real)2); break;
    case 0x08: r = FN(exp)(x); break;
    case 0x0A: r = FN(exp2)(x); break;
    case 0x0C: r = FN(expm1)(x); break;
    case 0x0E: r = FN(expm1)(x * FN(log)((Real)2)); break;
    case 0x18: r = FN(sin)(x); break;
    case 0x1A: r = FN(cos)(x); break;
    case 0x1C: r = FN(tan)(x); break;
    case 0x1E: r = FN(atan)(x); break;
    case 0x8010: case 0x8012: r = FN(pow)(x, y); break;
    default: return 0;
    }
    if (isnan(r)) ext_write(dst, make_nan(op >= 0x18 && op <= 0x1E ? NAN_TRIG : 36));
    else {
        if (!is_zero(a) && r != 0 && !isinf(r)) signal_(INEXACT);
        ext_write(dst, from_real(r));
    }
    return 1;
}
