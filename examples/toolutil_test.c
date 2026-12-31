/* toolutil_test.c - a few calls of each kind with answers known from a real Macintosh.
 * tools/rom_check.py compares many more, but needs a ROM. */
#include "macrecomp/m68k.h"
#include "macrecomp/toolutil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { TOP = 0x8000, A = 0x1000, B = 0x1020 };
static int failed;

static void expect(const char *what, uint32_t got, uint32_t want)
{
    if (got == want && SP == TOP) return;
    printf("%s: got %08x, want %08x, stack off by %d\n", what, got, want, (int)(SP - TOP));
    failed++;
    SP = TOP;
}
static void push16(uint32_t v) { SP -= 2; m68k_w16(SP, v); }
static void push32(uint32_t v) { SP -= 4; m68k_w32(SP, v); }
static uint32_t pop32(void) { SP += 4; return m68k_r32(SP - 4); }

static uint32_t fixed2(int trap, uint32_t a, uint32_t b) { push32(0); push32(a); push32(b); tu_trap((uint16_t)trap); return pop32(); }
static uint32_t fixed1(int trap, uint32_t a) { push32(0); push32(a); tu_trap((uint16_t)trap); return pop32(); }
static void number(uint32_t at, uint32_t e, uint32_t hi, uint32_t lo) { m68k_w16(at, e); m68k_w32(at + 2, hi); m68k_w32(at + 6, lo); }
static void fp(int op, uint32_t src, uint32_t dst) { push32(src); push32(dst); push16((uint32_t)op); tu_trap(0xA9EB); }
static void text(uint32_t at, const char *s) { m68k_w8(at, (uint32_t)strlen(s)); while (*s) m68k_w8(++at, (uint8_t)*s++); }
static int is_text(uint32_t at, const char *s)
{
    if (m68k_r8(at) != strlen(s)) return 0;
    for (; *s; s++) if (m68k_r8(++at) != (uint8_t)*s) return 0;
    return 1;
}

int main(void)
{
    M.mem = calloc(1, M.memsize = 0x10000);
    SP = TOP;
    expect("FixMul", fixed2(0xA868, 0x18000, 0x28000), 0x3C000);
    expect("FixMul half", fixed2(0xA868, 0xFFFFFFFF, 0x8000), 0xFFFFFFFF);
    expect("FixMul overflow", fixed2(0xA868, 0x80000001, 0x20000), 0x80000000);
    expect("FixDiv", fixed2(0xA84D, 0x20000, 0x30000), 0xAAAB);
    expect("FixDiv by 0", fixed2(0xA84D, 0xFFFFFFFB, 0), 0x80000000);
    expect("FixDiv short of a half", fixed2(0xA84D, 1, 0x20000), 0);
    push32(0); push16(0xFFFE); push16(3); tu_trap(0xA869);
    expect("FixRatio", pop32(), 0xFFFF5556);
    expect("FracSin", fixed1(0xA848, 0x10000), 0x35DA9F06);     /* the ROM: ...9EE6 */
    expect("FracCos", fixed1(0xA847, 0x19220), 0);
    push32(-7); push32(100000); push32(A); tu_trap(0xA867);
    expect("LongMul", m68k_r32(A + 4), 0xFFF551A0);

    m68k_w32(TOP + 0x100, 0x2000); M.a[5] = TOP + 0x100; m68k_w32(0x2000 - 126, 0x075BCD15);
    push16(0); tu_trap(0xA861); SP += 2;
    expect("Random", m68k_r32(0x2000 - 126), 0x1BF52179);

    text(A, "abC"); text(B, "aBc");
    M.a[0] = A + 1; M.a[1] = B + 1; M.d[0] = 3u << 16 | 3; tu_trap(0xA03C); expect("CmpString", M.d[0], 0);
    M.d[0] = 3u << 16 | 3; tu_trap(0xA43C); expect("CmpString, case", M.d[0], 1);
    M.a[0] = A; M.d[0] = (uint32_t)-1234567; push16(0); tu_trap(0xA9EE);
    expect("NumToString", (uint32_t)is_text(A, "-1234567"), 1);
    push16(1); tu_trap(0xA9EE); expect("StringToNum", M.d[0], (uint32_t)-1234567);
    M.a[0] = A; M.d[0] = 0xA0000000u; tu_trap(0xA9C6);
    expect("SecondsToDate", m68k_r16(A) * 100 + m68k_r16(A + 12), 198901);
    tu_trap(0xA9C7); expect("DateToSeconds", M.d[0], 0xA0000000u);

    m68k_w16(A, 8392); m68k_w16(A + 2, 0); m68k_w16(A + 4, 65535);
    push32(A); push32(B); push16(8); tu_trap(0xA82E);
    expect("RGB2HSV", m68k_r16(B) << 16 | m68k_r16(B + 2), 45089u << 16 | 65535);
    m68k_w16(A, 65535); m68k_w16(A + 2, 44718); m68k_w16(A + 4, 62781);
    push32(A); push32(B); push16(7); tu_trap(0xA82E);
    expect("HSV2RGB", m68k_r16(B + 2) << 16 | m68k_r16(B + 4), 19943u << 16 | 19947);

    number(A, 0x3FFF, 0x80000000, 0); number(B, 0x4000, 0xC0000000, 0);     /* 1 and 3 */
    fp(6, B, A); expect("1/3", m68k_r16(A) << 16 | (m68k_r32(A + 6) & 0xFFFF), 0x3FFDAAAB);
    fp(8, B, A); expect("1/3 < 3", (uint32_t)(M.c && M.x && M.n && !M.z && !M.v), 1);
    fp(4, B, A); expect("1/3 * 3", m68k_r16(A) << 16 | m68k_r32(A + 2) >> 16, 0x3FFF8000);
    push32(B); push16(0x12); tu_trap(0xA9EB); expect("sqrt 3", m68k_r32(B + 6), 0xC265539E);
    m68k_w32(B, (uint32_t)-5); fp(0x280E, B, A); expect("from -5", m68k_r16(A) << 16 | m68k_r32(A + 2) >> 16, 0xC001A000);
    fp(0x2010, A, B); expect("to integer", m68k_r16(B), 0xFFFB);

    /* the auto-pop form leaves the return address where it was */
    push32(0); push32(0x18000); push32(0x28000); push32(0x1234); tu_trap(0xAC68);
    const uint32_t ret = pop32(), product = pop32();
    expect("auto-pop", product, ret == 0x1234 ? 0x3C000 : 0);
    printf(failed ? "toolutil: %d failed\n" : "toolutil: OK\n", failed);
    return failed != 0;
}
