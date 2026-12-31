/* text.c - QuickDraw text with bitmap fonts (see text.h).
 *
 * The characters of a run are put together in a canvas, the styles a font does not have
 * itself are made there, and what is black is painted as a shape. Results are compared
 * with a Quadra's ROM by tools/rom_check.py. */
#include "macrecomp/text.h"
#include "macrecomp/draw.h"
#include "macrecomp/region.h"
#include "macrecomp/m68k.h"

#include <stdlib.h>
#include <string.h>

void (*tx_drawing)(int after, int count, uint32_t text);

enum { PORT_VERSION = 6, CH_EXTRA = 12, PN_FRACTION = 14, PN_LOC = 48, TX_FONT = 68, TX_FACE = 70, TX_MODE = 72, TX_SIZE = 74, SP_EXTRA = 76 };
enum { AP_FONT = 0x984, FRACT_ENABLE = 0xBF4, SYS_FONT = 0xBA6, SYS_SIZE = 0xBA8 };
enum { BOLD = 1, ITALIC = 2, UNDERLINE = 4, OUTLINE = 8, SHADOW = 16, CONDENSE = 32, EXTEND = 64 };

static uint32_t pop16(void) { const uint32_t v = m68k_r16(SP); SP += 2; return v; }
static uint32_t pop32(void) { const uint32_t v = m68k_r32(SP); SP += 4; return v; }
static int rd(uint32_t a) { return (int16_t)m68k_r16(a); }

/* ---- fonts ---- */
typedef struct {
    uint32_t at;                                /* the font record */
    int first, last, kern, height, ascent, descent, leading, widest, row;
    uint32_t bits, places, metrics;
    int face;                                   /* styles still to be made */
    int above, below;                           /* rows they add */
    int32_t extra;                              /* what the port's styles add to every character's width, a Fixed */
} Font;

/* What styles add to a character: from the family, in 4096ths of the size, or the usual. */
static int32_t style_extra(int family, int size, int face)
{
    static const int8_t usual[8] = { 0, 1, 0, 0, 1, 2, -1, 1 };
    const uint32_t fond = mr_resource(0x464F4E44, family);
    int32_t own = 0, normal = 0;
    /* Bits 12 and 13 of its flags: go by bit 13; whole pixels. (Else by FractEnable, which is off.) */
    const int fine = fond && (m68k_r16(m68k_r32(fond)) & 0x3000) == 0x1000;
    for (int i = 0; i < 8; i++) {
        const int32_t p = fond ? rd(m68k_r32(fond) + 28 + 2 * (uint32_t)i) : 0;
        if (i && !(face >> (i - 1) & 1)) continue;
        own += p * size * 16;
        normal += usual[i] * 65536;
    }
    return fine ? own : normal;
}

/* The family's strike of a size, in the wanted style if there is one. */
static uint32_t strike(int family, int size, int *face)
{
    const uint32_t fond = mr_resource(0x464F4E44, family);      /* 'FOND' */
    int found = 0, id = 0, has = 0;
    if (fond) {
        const uint32_t table = m68k_r32(fond) + 52;
        for (int i = 0; i <= rd(table); i++) {
            const uint32_t e = table + 2 + 6 * (uint32_t)i;
            const int style = rd(e + 2);
            if (rd(e) != size || (style & ~*face) || (found && style <= has)) continue;
            found = 1; id = rd(e + 4); has = style;
        }
    } else if (family < 256) { found = 1; id = family * 128 + size; }
    if (!found) return 0;
    uint32_t h = mr_resource(0x4E464E54, id);                   /* 'NFNT', 'FONT' */
    if (!h) h = mr_resource(0x464F4E54, id);
    if (h) *face &= ~has;
    return h;
}

static int find_font(Font *f, uint32_t port)
{
    int family = rd(port + TX_FONT), size = rd(port + TX_SIZE);
    if (m68k_r8(FRACT_ENABLE)) return 0;
    if (family == 0) family = rd(SYS_FONT); else if (family == 1) family = rd(AP_FONT);
    if (size == 0) size = rd(SYS_SIZE) ? rd(SYS_SIZE) : 12;
    f->face = (int)m68k_r8(port + TX_FACE);
    const uint32_t h = strike(family, size, &f->face);
    if (!h) return 0;
    const uint32_t at = m68k_r32(h);
    if (!at || (m68k_r16(at) & 0x000C)) return 0;               /* deeper than one bit */
    f->at = at;
    f->first = rd(at + 2); f->last = rd(at + 4); f->widest = rd(at + 6); f->kern = rd(at + 8);
    f->height = rd(at + 14); f->ascent = rd(at + 18); f->descent = rd(at + 20); f->leading = rd(at + 22);
    f->row = 2 * rd(at + 24);
    f->bits = at + 26;
    f->places = f->bits + (uint32_t)(f->row * f->height);
    f->metrics = at + 16 + 2 * m68k_r16(at + 16);
    f->extra = style_extra(family, size, f->face);
    const int level = (f->face & OUTLINE ? 1 : 0) + (f->face & SHADOW ? 2 : 0);        /* rows of shadow */
    f->above = level != 0;
    f->below = level;
    return 1;
}

/* A character's index in the font: its own, or that of the missing symbol. */
static uint32_t glyph(const Font *f, int c)
{
    const int missing = f->last - f->first + 1;
    if (c < f->first || c > f->last || m68k_r16(f->metrics + 2 * (uint32_t)(c - f->first)) == 0xFFFF) return (uint32_t)missing;
    return (uint32_t)(c - f->first);
}

/* How far a character moves the pen, as a Fixed. */
static int32_t advance(const Font *f, uint32_t port, int c)
{
    int32_t w = (int32_t)m68k_r8(f->metrics + 2 * glyph(f, c) + 1) << 16;
    if (w) w = (w + f->extra + 0x8000) & ~0xFFFF;
    if (c == ' ') w += (int32_t)m68k_r32(port + SP_EXTRA);
    return w;
}

static int width(const Font *f, uint32_t port, uint32_t text, int n)
{
    int32_t w = 0;
    for (int i = 0; i < n; i++) w += advance(f, port, (int)m68k_r8(text + (uint32_t)i));
    return w >> 16;
}

/* ---- drawing ---- */
typedef struct { int w, h, left, top; uint8_t *at; } Canvas;       /* left, top: from the pen */

static int ink(const Canvas *c, int x, int y) { return x >= 0 && y >= 0 && x < c->w && y < c->h && c->at[y * c->w + x]; }

/* Everything stays in the columns from edge[0] to edge[1], counted from the pen; leaning and
 * thickening widen them. */
static void styles(Canvas *c, uint8_t *inside, const Font *f, int edge[2])
{
    const size_t size = (size_t)(c->w * c->h);
    uint8_t *old = malloc(size);
    if (!old) return;
    const Canvas from = { c->w, c->h, c->left, c->top, old };
    const int baseline = -c->top;
    if (f->face & BOLD) {
        memcpy(old, c->at, size);
        for (int y = 0; y < c->h; y++) for (int x = 0; x < c->w; x++) c->at[y * c->w + x] = (uint8_t)(ink(&from, x, y) | ink(&from, x - 1, y));
    }
    int start = edge[0], end = edge[1] + (f->face & BOLD ? 1 : 0);
    if (f->face & ITALIC) {                     /* what leans out too far is cut off */
        end += (f->ascent - 1) / 2;
        start -= f->descent / 2;
        const int limit = end - c->left;
        memcpy(old, c->at, size);
        for (int y = 0; y < c->h; y++) {
            const int shift = (baseline + f->descent - 1 - y) / 2;
            for (int x = 0; x < c->w; x++) c->at[y * c->w + x] = (uint8_t)(x < limit && ink(&from, x - shift, y));
        }
    }
    if (f->below) { start--; end += f->below; }
    edge[0] = start;
    edge[1] = end;
    if (f->face & UNDERLINE && baseline + 1 < c->h) {           /* one below the baseline, clear of what hangs there */
        memcpy(old, c->at, size);
        for (int x = start - c->left; x < end - c->left; x++) {
            int near = 0;
            for (int i = -1; i <= 1; i++) for (int k = 0; k <= 2; k++) near |= ink(&from, x + i, baseline + k);
            if (!near && x >= 0 && x < c->w) c->at[(baseline + 1) * c->w + x] = 1;
        }
    }
    if (f->below) {             /* thickened one pixel around, more to the right and down, without itself */
        memcpy(old, c->at, size);
        memcpy(inside, c->at, size);
        for (int y = 0; y < c->h; y++) for (int x = 0; x < c->w; x++) {
            int on = 0;
            for (int i = -1; i <= f->below; i++) for (int k = -1; k <= f->below; k++) on |= ink(&from, x - i, y - k);
            c->at[y * c->w + x] = (uint8_t)(on && !ink(&from, x, y) && x >= start - c->left && x < end - c->left);
        }
    }
    free(old);
}

/* What is black in a canvas, as a shape. */
static void trace(Shape *shape, const Canvas *c, int h, int v)
{
    shape_clear(shape);
    int16_t *before = malloc(sizeof(int16_t) * (size_t)(c->w + 2) * 3), *now = before + c->w + 2, *change = now + c->w + 2;
    int nb = 0;
    for (int y = 0; before && y <= c->h; y++) {
        int k = 0, m = 0, i = 0, j = 0;
        for (int x = 0; y < c->h && x <= c->w; x++) if (ink(c, x, y) != ink(c, x - 1, y)) now[k++] = (int16_t)(h + c->left + x);
        while (i < nb || j < k) {
            if (j >= k || (i < nb && before[i] < now[j])) change[m++] = before[i++];
            else if (i >= nb || now[j] < before[i]) change[m++] = now[j++];
            else { i++; j++; }
        }
        shape_row(shape, v + c->top + y, change, m);
        memcpy(before, now, sizeof(int16_t) * (size_t)k);
        nb = k;
    }
    free(before);
}

static void draw(Font *f, uint32_t port, uint32_t text, int n)
{
    static Shape shape, filled;
    const int v = rd(port + PN_LOC), h = rd(port + PN_LOC + 2), colour = (m68k_r16(port + PORT_VERSION) & 0xC000) == 0xC000,
        total = width(f, port, text, n), margin = f->height + 8;
    Canvas c = { total + f->widest + 2 * margin + 64, f->height + 12, 0, 0, NULL };
    c.left = -margin - 32;
    c.top = -f->ascent - 4;
    c.at = calloc((size_t)c.w * 2, (size_t)c.h);
    if (!c.at) return;
    uint8_t *inside = c.at + (size_t)c.w * (size_t)c.h;
    int32_t pen = colour ? (int32_t)m68k_r16(port + PN_FRACTION) : 0x8000;     /* half a pixel, unless text came before */
    int start = 0, right = 0;
    for (int i = 0; i < n; i++) {
        const int ch = (int)m68k_r8(text + (uint32_t)i);
        const uint32_t g = glyph(f, ch);
        if (!i && f->kern + (int)m68k_r8(f->metrics + 2 * g) < 0) start = f->kern + (int)m68k_r8(f->metrics + 2 * g);
        const int from = (int)m68k_r16(f->places + 2 * g), to = (int)m68k_r16(f->places + 2 * g + 2);
        const int at = (pen >> 16) + f->kern + (int)m68k_r8(f->metrics + 2 * g) - c.left;
        for (int y = 0; y < f->height; y++)
            for (int x = from; x < to; x++)
                if (m68k_r8(f->bits + (uint32_t)(y * f->row + (x >> 3))) >> (7 - (x & 7)) & 1 && at + x - from >= -c.left && at + x - from < c.w)
                    c.at[(y + 4) * c.w + at + x - from] = 1;
        right = (pen + ((int32_t)m68k_r8(f->metrics + 2 * g + 1) << 16) + (ch == ' ' ? (int32_t)m68k_r32(port + SP_EXTRA) : 0)) >> 16;
        pen += advance(f, port, ch);
    }
    int edge[2] = { start, right };
    styles(&c, inside, f, edge);
    trace(&shape, &c, h, v);
    { const Canvas in = { c.w, c.h, c.left, c.top, inside }; trace(&filled, &in, h, v); }
    free(c.at);
    if (rd(port + TX_MODE) == 0) {              /* the box around it too */
        static Shape box, rest;
        shape_rect(&box, v - f->ascent - f->above, h + edge[0], v + f->descent + (f->below ? 3 : 0), h + edge[1]);
        shape_combine(&rest, &box, &shape, DIFF);
        dr_paint(&rest, 3);
        dr_paint(&shape, 1);
    } else {
        dr_paint(&shape, rd(port + TX_MODE));
        if (!colour && f->below && rd(port + TX_MODE) != 2) dr_paint(&filled, 4 - rd(port + TX_MODE));     /* kept legible */
    }
    m68k_w16(port + PN_LOC + 2, (uint32_t)(h + (pen >> 16)) & 0xFFFF);
    if (colour) m68k_w16(port + PN_FRACTION, (uint32_t)pen & 0xFFFF);
}

/* ---- the traps ---- */
static int text_trap(uint16_t w)
{
    const uint32_t port = m68k_r32(m68k_r32(M.a[5]));
    Font f;
    if ((m68k_r16(port + PORT_VERSION) & 0xC000) == 0xC000 && m68k_r16(port + CH_EXTRA)) return 0;
    if (w == 0xA88B) {                                          /* GetFontInfo */
        if (!find_font(&f, port)) return 0;
        const uint32_t to = pop32();
        m68k_w16(to, (uint32_t)(f.ascent + f.above)); m68k_w16(to + 2, (uint32_t)(f.descent + f.below));
        m68k_w16(to + 4, (uint32_t)(f.widest + ((f.extra + 0x8000) >> 16))); m68k_w16(to + 6, (uint32_t)f.leading);
        return 1;
    }
    const int drawing = w >= 0xA883 && w <= 0xA885;
    if (!drawing && w != 0xA886 && w != 0xA88C && w != 0xA88D) return 0;
    if (drawing && (rd(port + TX_MODE) < 0 || rd(port + TX_MODE) > 3 || !dr_ready())) return 0;
    if (!find_font(&f, port)) return 0;

    uint32_t text;
    int n;
    if (w == 0xA883 || w == 0xA88D) { text = SP + 1; n = 1; SP += 2; }              /* DrawChar, CharWidth */
    else if (w == 0xA884 || w == 0xA88C) { text = pop32(); n = (int)m68k_r8(text++); }  /* DrawString, StringWidth */
    else { n = (int)(int16_t)pop16(); text = (uint32_t)rd(SP); SP += 2; text += pop32(); }  /* DrawText, TextWidth(buffer, first, count) */
    if (!drawing) { m68k_w16(SP, (uint32_t)width(&f, port, text, n) & 0xFFFF); return 1; }
    if (tx_drawing) tx_drawing(0, n, text);
    if (n > 0) draw(&f, port, text, n);
    if (tx_drawing) tx_drawing(1, n, text);
    return 1;
}

int tx_trap(uint16_t word)
{
    const uint16_t w = word & ~0x0400;
    const uint32_t sp = SP, ret = m68k_r32(SP);
    if (w < 0xA883 || w > 0xA88D) return 0;
    if (word & 0x0400) SP += 4;
    if (!text_trap(w)) { SP = sp; return 0; }
    if (word & 0x0400) { SP -= 4; m68k_w32(SP, ret); }
    return 1;
}
