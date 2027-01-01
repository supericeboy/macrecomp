/* Regions, shapes and copies, against what a Quadra's ROM gave for the same calls
 * (tools/rom_check.py compares many more, but needs the ROM). */
#include "macrecomp/draw.h"
#include "macrecomp/region.h"
#include "macrecomp/colour.h"
#include "macrecomp/m68k.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

M68K M;
uint32_t g_watch_addr = MR_WATCH_OFF;
void mr_watch_hit(uint32_t a, uint32_t v) { (void)a; (void)v; }

static uint32_t handles = 0x1000, room = 0x10000;
uint32_t mr_handle_new(uint32_t n) { (void)n; const uint32_t h = handles; handles += 4; m68k_w32(h, room); room += 0x1000; return h; }
int mr_handle_resize(uint32_t h, uint32_t n) { return h && n <= 0x1000; }
void mr_handle_dispose(uint32_t h) { (void)h; }
uint32_t mr_handle_size(uint32_t h) { (void)h; return 8; }
uint32_t mr_palette(uint32_t window) { (void)window; return 0; }
int mr_palette_index(uint32_t palette, int entry) { (void)palette; (void)entry; return -1; }
void mr_device_changed(void) {}

enum { STACK = 0x9000, A5 = 0xA000, GLOBALS = 0xA100, PORT = 0xA200, RECT = 0xA400, BITS = 0x8000, ROW = 8 };
static int failures;

static void push16(int v) { SP -= 2; m68k_w16(SP, (uint32_t)v & 0xFFFF); }
static void push32(uint32_t v) { SP -= 4; m68k_w32(SP, v); }
static uint32_t rect(int t, int l, int b, int r)
{
    m68k_w16(RECT, (uint32_t)t); m68k_w16(RECT + 2, (uint32_t)l); m68k_w16(RECT + 4, (uint32_t)b); m68k_w16(RECT + 6, (uint32_t)r);
    return RECT;
}

static void trap(uint16_t w)
{
    if (!rg_trap(w) && !dr_trap(w)) { printf("%04x: not done\n", w); failures++; }
    if (SP != STACK) { printf("%04x: stack\n", w); failures++; SP = STACK; }
}

static void clear(void) { for (uint32_t i = 0; i < 64 * ROW; i++) m68k_w8(BITS + i, 0); }

/* What is black, as "row:from-to,from-to row:..." */
static void expect(const char *what, const char *rows)
{
    static char s[8192];
    size_t n = 0;
    s[0] = 0;
    for (int y = 0; y < 64; y++) {
        int any = 0;
        for (int x = 0; x < 64; x++) {
            const int from = x;
            while (x < 64 && m68k_r8(BITS + (uint32_t)(y * ROW + x / 8)) >> (7 - x % 8) & 1) x++;
            if (x == from) continue;
            if (any) n += (size_t)sprintf(s + n, ",%d-%d", from, x);
            else n += (size_t)sprintf(s + n, "%s%d:%d-%d", n ? " " : "", y, from, x);
            any = 1;
        }
    }
    if (strcmp(s, rows)) { printf("%s:\n  %s\nshould be\n  %s\n", what, s, rows); failures++; }
    clear();
}

int main(void)
{
    M.memsize = 1 << 20;
    M.mem = calloc(1, M.memsize);
    M.a[5] = A5;
    SP = STACK;
    m68k_w32(A5, GLOBALS);
    m68k_w32(GLOBALS, PORT);
    m68k_w32(PORT + 2, BITS); m68k_w16(PORT + 6, ROW); m68k_w16(PORT + 12, 64); m68k_w16(PORT + 14, 64);
    m68k_w16(PORT + 20, 64); m68k_w16(PORT + 22, 64);
    m68k_w32(PORT + 24, mr_handle_new(10)); m68k_w32(PORT + 28, mr_handle_new(10));
    push32(m68k_r32(PORT + 24)); push32(rect(0, 0, 64, 64)); trap(0xA8DF);
    push32(rect(-100, -100, 100, 100)); trap(0xA87B);
    m68k_w32(PORT + 52, 0x00010001); m68k_w16(PORT + 56, 8);
    for (uint32_t i = 0; i < 8; i++) m68k_w8(PORT + 58 + i, 0xFF);
    m68k_w32(PORT + 80, 33); m68k_w32(PORT + 84, 30);

    push16(10); push16(10); trap(0xA893);
    push16(20); push16(13); trap(0xA891);
    expect("a shallow line", "10:10-12 11:12-15 12:15-18 13:18-21");
    m68k_w32(PORT + 52, 0x00020003);
    push16(12); push16(17); trap(0xA893);
    push16(10); push16(10); trap(0xA891);
    expect("a steep line with a pen", "10:10-13 11:10-13 12:10-14 13:11-14 14:11-14 15:11-15 16:12-15 17:12-15 18:12-15");
    m68k_w32(PORT + 52, 0x00010001);

    push32(rect(2, 2, 10, 10)); trap(0xA8B8);
    expect("an oval", "2:4-8 3:3-9 4:2-10 5:2-10 6:2-10 7:2-10 8:3-9 9:4-8");
    push32(rect(2, 2, 12, 33)); trap(0xA8B8);
    expect("a flat oval", "2:11-24 3:6-29 4:4-31 5:3-32 6:2-33 7:2-33 8:3-32 9:4-31 10:6-29 11:11-24");

    SP -= 4; { const uint32_t sp = SP; dr_trap(0xA8CB); if (SP != sp) failures++; }
    const uint32_t poly = m68k_r32(SP); SP += 4;
    push16(5); push16(5); trap(0xA893);
    push16(25); push16(8); trap(0xA891);
    push16(12); push16(30); trap(0xA891);
    trap(0xA8CC);
    push32(poly); trap(0xA8C7);
    expect("a polygon", "5:5-8 6:6-15 7:6-22 8:6-25 9:7-24 10:7-24 11:7-23 12:7-22 13:8-22 14:8-21 15:8-21 16:8-20 17:9-19 "
           "18:9-19 19:9-18 20:10-18 21:10-17 22:10-16 23:10-16 24:11-15 25:11-15 26:11-14 27:12-13 28:12-13");

    const uint32_t a = mr_handle_new(10), b = mr_handle_new(10);
    push32(a); push16(10); push16(20); push16(30); push16(40); trap(0xA8DE);
    push32(b); push16(25); push16(30); push16(45); push16(50); trap(0xA8DE);
    push32(a); push32(b); push32(a); trap(0xA8E5);
    static const uint16_t joined[] = { 44, 20, 10, 50, 45, 20, 10, 30, 0x7FFF, 30, 30, 45, 0x7FFF, 40, 10, 25, 0x7FFF, 50, 25, 45, 0x7FFF, 0x7FFF };
    for (uint32_t i = 0; i < 22; i++) if (m68k_r16(m68k_r32(a) + 2 * i) != joined[i]) { printf("UnionRgn: word %u\n", i); failures++; break; }
    push32(a); push16(2); push16(3); trap(0xA8E1);
    push32(a); trap(0xA8D3);
    expect("an inset region", "23:12-28 24:12-28 25:12-28 26:12-28 27:12-28 28:12-28 29:12-28 30:12-28 31:12-28 32:12-28 33:12-43 "
           "34:12-43 35:12-43 36:12-43 37:27-43 38:27-43 39:27-43 40:27-43 41:27-43 42:27-43 43:27-43 44:27-43 45:27-43 46:27-43");

    puts(failures ? "draw: FAILED" : "draw: OK");
    return failures != 0;
}
