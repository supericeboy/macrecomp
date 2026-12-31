/* colour.c - the Color Manager's matching of colours to pixel values (see colour.h).
 *
 * A device with a colour table finds colours through an inverse table: a cube of cells,
 * 16 to a side by default, each with the entry nearest to it. It is filled outwards from
 * the entries one cell at a time; the order decides ties, and is the ROM's. Entries that
 * share a cell are told apart when a colour is looked up. */
#include "macrecomp/colour.h"
#include "macrecomp/m68k.h"

#include <stdlib.h>
#include <string.h>

enum { THE_DEVICE = 0xCC8, RESERVED = 0x4000 };
enum { PORT_VERSION = 6, FG_RGB = 36, BK_RGB = 42, FG_COLOR = 80, BK_COLOR = 84, PIC_SAVE = 92 };

static uint32_t pop32(void) { const uint32_t v = m68k_r32(SP); SP += 4; return v; }

Colour cl_read(uint32_t at)
{
    const Colour c = { (uint16_t)m68k_r16(at), (uint16_t)m68k_r16(at + 2), (uint16_t)m68k_r16(at + 4) };
    return c;
}

static void write(uint32_t at, Colour c)
{
    m68k_w16(at, c.red); m68k_w16(at + 2, c.green); m68k_w16(at + 4, c.blue);
}

/* ---- the inverse table ---- */
static struct {
    int count, bits;
    uint8_t entry[256][8];                      /* the colour table it was made from */
    Colour rgb[256];
    uint8_t cell[1 << 15], next[256];           /* next: the ring of entries in one cell */
} Inverse;

static unsigned cell_of(Colour c, int bits)
{
    const int s = 16 - bits;
    return (unsigned)(c.red >> s) << 2 * bits | (unsigned)(c.green >> s) << bits | (unsigned)c.blue >> s;
}

static void make_inverse(void)
{
    static uint16_t queue[1 << 15];
    static uint8_t filled[1 << 15];
    const int bits = Inverse.bits, side = 1 << bits, n = Inverse.count;
    int head = 0, tail = 0;
    memset(filled, 0, sizeof filled);
    memset(Inverse.cell, 0, sizeof Inverse.cell);
    for (int k = 0; k < n; k++) {               /* the first and the last, white and black, come first */
        const int i = k == 0 ? 0 : k == 1 ? n - 1 : k - 1;
        if (Inverse.entry[i][0] & (RESERVED >> 8)) continue;
        const unsigned c = cell_of(Inverse.rgb[i], bits);
        if (filled[c]) {
            const int first = Inverse.cell[c];
            Inverse.next[i] = Inverse.next[first];
            Inverse.next[first] = (uint8_t)i;
        } else {
            filled[c] = 1;
            Inverse.cell[c] = Inverse.next[i] = (uint8_t)i;
            queue[tail++] = (uint16_t)c;
        }
    }
    while (head < tail) {
        const unsigned c = queue[head++];
        for (int axis = 2; axis >= 0; axis--) {             /* red, green, blue; up, then down */
            const int at = (int)(c >> axis * bits) & (side - 1);
            for (int step = 1; step >= -1; step -= 2) {
                if (at + step < 0 || at + step >= side) continue;
                const unsigned to = c + (unsigned)step * (1u << axis * bits);
                if (filled[to]) continue;
                filled[to] = 1;
                Inverse.cell[to] = Inverse.cell[c];
                queue[tail++] = (uint16_t)to;
            }
        }
    }
}

static uint32_t device_map(void) { return m68k_r32(m68k_r32(m68k_r32(m68k_r32(THE_DEVICE)) + 22)); }

uint32_t cl_device_table(void)
{
    const uint32_t map = device_map();
    return m68k_r16(map + 32) > 8 ? 0 : m68k_r32(m68k_r32(map + 42));
}

static void need_inverse(uint32_t table)
{
    uint8_t now[256][8];
    int count = (int)m68k_r16(table + 6) + 1, bits = (int)m68k_r16(m68k_r32(m68k_r32(THE_DEVICE)) + 10);
    if (count > 256) count = 256;
    if (bits < 3 || bits > 5) bits = 4;
    for (int i = 0; i < count; i++)
        for (int k = 0; k < 8; k++) now[i][k] = (uint8_t)m68k_r8(table + 8 + 8 * (uint32_t)i + (uint32_t)k);
    if (Inverse.count == count && Inverse.bits == bits && !memcmp(Inverse.entry, now, (size_t)count * 8)) return;
    memcpy(Inverse.entry, now, (size_t)count * 8);
    Inverse.count = count;
    Inverse.bits = bits;
    for (int i = 0; i < count; i++) Inverse.rgb[i] = cl_read(table + 10 + 8 * (uint32_t)i);
    make_inverse();
}

static int far_from(Colour a, Colour b)
{
    const int r = abs(a.red - b.red), g = abs(a.green - b.green), bl = abs(a.blue - b.blue);
    return r > g ? (r > bl ? r : bl) : g > bl ? g : bl;
}

uint32_t cl_pixel(Colour c)
{
    const uint32_t table = cl_device_table();
    if (!table) {
        if (m68k_r16(device_map() + 32) == 16) return (uint32_t)(c.red >> 11) << 10 | (uint32_t)(c.green >> 11) << 5 | c.blue >> 11;
        return (uint32_t)(c.red >> 8) << 16 | (uint32_t)(c.green >> 8) << 8 | c.blue >> 8;
    }
    need_inverse(table);
    const int first = Inverse.cell[cell_of(c, Inverse.bits)];
    int best = first, distance = far_from(Inverse.rgb[first], c);
    for (int i = Inverse.next[first]; i != first; i = Inverse.next[i]) {
        const int d = far_from(Inverse.rgb[i], c);
        if (d < distance) { distance = d; best = i; }
    }
    return (uint32_t)best;
}

Colour cl_colour(uint32_t pixel)
{
    const uint32_t table = cl_device_table();
    Colour c;
    if (table) return cl_read(table + 10 + 8 * (pixel <= m68k_r16(table + 6) ? pixel : 0));
    if (m68k_r16(device_map() + 32) == 16) {
        const uint32_t r = pixel >> 10 & 31, g = pixel >> 5 & 31, b = pixel & 31;
        c.red = (uint16_t)(r << 11 | r << 6 | r << 1 | r >> 4);
        c.green = (uint16_t)(g << 11 | g << 6 | g << 1 | g >> 4);
        c.blue = (uint16_t)(b << 11 | b << 6 | b << 1 | b >> 4);
    } else {
        c.red = (uint16_t)((pixel >> 16 & 255) * 257);
        c.green = (uint16_t)((pixel >> 8 & 255) * 257);
        c.blue = (uint16_t)((pixel & 255) * 257);
    }
    return c;
}

/* The eight colours of the first QuickDraw, as a colour port shows them. */
static Colour classic(uint32_t c)
{
    static const struct { uint16_t number; Colour rgb; } known[] = {
        { 205, { 0xDD6B, 0x08C2, 0x06A2 } }, { 341, { 0x0000, 0x8000, 0x11B0 } }, { 409, { 0x0000, 0x0000, 0xD400 } },
        { 273, { 0x0241, 0xAB54, 0xEAFF } }, { 137, { 0xF2D7, 0x0856, 0x84EC } }, { 69, { 0xFC00, 0xF37D, 0x052F } } };
    static const Colour black = { 0, 0, 0 }, white = { 0xFFFF, 0xFFFF, 0xFFFF };
    for (unsigned i = 0; i < sizeof known / sizeof *known; i++) if (known[i].number == c) return known[i].rgb;
    return c & 1 ? black : white;
}

/* ---- the traps ---- */
static int colour_trap(uint16_t w)
{
    const uint32_t port = m68k_r32(m68k_r32(M.a[5]));
    const int colour = (m68k_r16(port + PORT_VERSION) & 0xC000) == 0xC000;
    if (w == 0xAA33) {                                          /* Color2Index */
        const Colour c = cl_read(pop32());
        m68k_w32(SP, cl_pixel(c));
        return 1;
    }
    if (m68k_r32(port + PIC_SAVE)) return 0;
    if (w == 0xA862 || w == 0xA863) {                           /* ForeColor, BackColor */
        const uint32_t c = pop32();
        if (colour) write(port + (w == 0xA862 ? FG_RGB : BK_RGB), classic(c));
        m68k_w32(port + (w == 0xA862 ? FG_COLOR : BK_COLOR), colour ? cl_pixel(classic(c)) : c);
        return 1;
    }
    if (w == 0xAA19 || w == 0xAA1A) {                           /* GetForeColor, GetBackColor */
        const uint32_t to = pop32();
        write(to, colour ? cl_read(port + (w == 0xAA19 ? FG_RGB : BK_RGB)) : classic(m68k_r32(port + (w == 0xAA19 ? FG_COLOR : BK_COLOR))));
        return 1;
    }
    if (!colour) return 0;
    switch (w) {
    case 0xAA14: case 0xAA15: {                                 /* RGBForeColor, RGBBackColor */
        const Colour c = cl_read(pop32());
        write(port + (w == 0xAA14 ? FG_RGB : BK_RGB), c);
        m68k_w32(port + (w == 0xAA14 ? FG_COLOR : BK_COLOR), cl_pixel(c));
        return 1;
    }
    default: return 0;
    }
}

int cl_trap(uint16_t word)
{
    const uint16_t w = word & ~0x0400;
    const uint32_t sp = SP, ret = m68k_r32(SP);
    if ((w & 0xFB00) != 0xAA00 && w != 0xA862 && w != 0xA863) return 0;
    if (word & 0x0400) SP += 4;
    if (!colour_trap(w)) { SP = sp; return 0; }
    if (word & 0x0400) { SP -= 4; m68k_w32(SP, ret); }
    return 1;
}
