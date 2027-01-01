/* draw.c - QuickDraw's lines and shapes (see draw.h).
 *
 * Every shape is turned into a region, cut to the port's visible and clip regions and
 * filled a row at a time. Which pixels a shape covers was worked out from what a
 * Quadra's ROM draws, and is compared with it pixel by pixel by tools/rom_check.py. */
#include "macrecomp/draw.h"
#include "macrecomp/region.h"
#include "macrecomp/colour.h"
#include "macrecomp/m68k.h"

#include <stdlib.h>
#include <string.h>

void (*dr_drew)(uint32_t base, int top, int left, int bottom, int right);

static uint32_t pop16(void) { const uint32_t v = m68k_r16(SP); SP += 2; return v; }
static uint32_t pop32(void) { const uint32_t v = m68k_r32(SP); SP += 4; return v; }
static int pops(void) { return (int16_t)pop16(); }
static int rd(uint32_t a) { return (int16_t)m68k_r16(a); }
static void wr(uint32_t a, int v) { m68k_w16(a, (uint32_t)v & 0xFFFF); }

/* ---- the port ---- */
enum {      /* offsets that GrafPort and CGrafPort share, and those of either */
    PORT_BITS = 2, PORT_VERSION = 6, PORT_RECT = 16, VIS_RGN = 24, CLIP_RGN = 28, BK_PAT = 32, FILL_PAT = 40,
    FG_RGB = 36, BK_RGB = 42, PN_LOC = 48, PN_SIZE = 52, PN_MODE = 56, PN_PAT = 58, FILL_PIXPAT = 62, PN_VIS = 66, FG_COLOR = 80, BK_COLOR = 84,
    PIC_SAVE = 92, RGN_SAVE = 96, POLY_SAVE = 100, GRAF_PROCS = 104
};
enum { MAIN_DEVICE = 0x8A4, HILITE_MODE = 0x938 };
enum { FRAME, PAINT, ERASE, INVERT, FILL };

typedef struct {
    uint32_t base, row, fore, back, used;
    int depth, top, left, bottom, right;            /* the bounds */
} Target;

static uint32_t the_port(void) { return m68k_r32(m68k_r32(M.a[5])); }
static int in_colour(uint32_t port) { return (m68k_r16(port + PORT_VERSION) & 0xC000) == 0xC000; }

/* The screen's pixel map, when an old port draws on a colour screen. */
static uint32_t screen_map(uint32_t base)
{
    const uint32_t device = m68k_r32(MAIN_DEVICE);
    if (!device || device == 0xFFFFFFFF) return 0;
    const uint32_t map = m68k_r32(m68k_r32(m68k_r32(device) + 22));
    return m68k_r32(map) == base ? map : 0;
}

static int target(Target *t, uint32_t port)
{
    uint32_t map = port + PORT_BITS;
    const int colour = in_colour(port);
    if (colour) map = m68k_r32(m68k_r32(map));
    t->base = m68k_r32(map);
    t->depth = 1;
    if (colour) t->depth = rd(map + 32);
    else {
        const uint32_t screen = screen_map(t->base);
        if (screen) { map = screen; t->depth = rd(map + 32); }
    }
    t->row = m68k_r16(map + 4) & 0x3FFF;
    const uint32_t bounds = colour ? map + 6 : port + PORT_BITS + 6;
    t->top = rd(bounds); t->left = rd(bounds + 2); t->bottom = rd(bounds + 4); t->right = rd(bounds + 6);
    t->fore = m68k_r32(port + FG_COLOR);
    t->back = m68k_r32(port + BK_COLOR);
    if (!colour) {      /* planes: black is 33, white 30; on a colour screen only those two here */
        if (t->depth > 8 || (t->depth > 1 && ((t->fore != 33 && t->fore != 30) || (t->back != 33 && t->back != 30)))) return 0;
        t->fore = t->fore & 1 ? 0xFFFFFFFF : 0;
        t->back = t->back & 1 ? 0xFFFFFFFF : 0;
    }
    /* Two colours that are one pixel value on a shallow screen are kept apart. */
    if (colour && t->depth <= 2 && t->fore == t->back) {
        const uint32_t f = port + 36, b = port + 42;
        if (m68k_r32(f) != m68k_r32(b) || m68k_r16(f + 4) != m68k_r16(b + 4))
            t->fore = m68k_r32(f) || m68k_r16(f + 4) ? 0xFFFFFFFF : 0;
    }
    /* Direct pixels have a part without a colour, on top, which stays out of it. */
    t->used = t->depth == 16 ? 0x7FFF : t->depth == 32 ? 0xFFFFFF : 0xFFFFFFFF;
    return t->depth == 1 || t->depth == 2 || t->depth == 4 || t->depth == 8 || t->depth == 16 || t->depth == 32;
}

static uint32_t get_pixel(uint32_t line, int depth, int x)
{
    if (depth == 8) return m68k_r8(line + (uint32_t)x);
    if (depth == 16) return m68k_r16(line + 2 * (uint32_t)x);
    if (depth == 32) return m68k_r32(line + 4 * (uint32_t)x);
    const int bit = x * depth;
    return m68k_r8(line + (uint32_t)(bit >> 3)) >> (8 - depth - (bit & 7)) & ((1u << depth) - 1);
}

static void put_pixel(uint32_t line, int depth, int x, uint32_t v)
{
    if (depth == 8) m68k_w8(line + (uint32_t)x, v & 0xFF);
    else if (depth == 16) m68k_w16(line + 2 * (uint32_t)x, v & 0xFFFF);
    else if (depth == 32) m68k_w32(line + 4 * (uint32_t)x, v);
    else {
        const int bit = x * depth, shift = 8 - depth - (bit & 7);
        const uint32_t at = line + (uint32_t)(bit >> 3), mask = ((1u << depth) - 1) << shift;
        m68k_w8(at, (m68k_r8(at) & ~mask) | (v << shift & mask));
    }
}

/* ---- painting a shape ---- */
static const uint8_t black[8] = { 255, 255, 255, 255, 255, 255, 255, 255 };
static Shape S, T, Clip, Vis;
static const Shape *Within;             /* a picture's clip, on top of the port's */

/* Where the 8 by 8 pattern is that a port has in a field: there in an old port; in a colour
 * port behind the pixel pattern's data handle, or in the pixel pattern itself if a host
 * gives it no data. 0: a pattern in colours. */
static uint32_t pattern_at(uint32_t port, uint32_t field, uint32_t pixel_field)
{
    if (!in_colour(port)) return port + field;
    const uint32_t pat = m68k_r32(m68k_r32(port + pixel_field)), data = m68k_r32(pat + 6);
    if (m68k_r16(pat)) return 0;
    return data && mr_handle_size(data) >= 8 ? m68k_r32(data) : pat + 20;
}

static int pattern(uint8_t out[8], uint32_t from)
{
    for (uint32_t i = 0; from && i < 8; i++) out[i] = (uint8_t)m68k_r8(from + i);
    return from != 0;
}

static void paint(const Target *t, uint32_t port, const Shape *s, const uint8_t pat[8], int mode)
{
    static Walk w;
    static Shape visible, cut;
    int box[4] = { 0x7FFF, 0x7FFF, -0x8000, -0x8000 };
    if (shape_is_empty(s)) return;
    shape_read(&Vis, m68k_r32(port + VIS_RGN));
    shape_read(&Clip, m68k_r32(port + CLIP_RGN));
    shape_combine(&visible, &Vis, &Clip, SECT);
    if (Within) { shape_combine(&Vis, &visible, Within, SECT); shape_combine(&visible, &Vis, &Vis, SECT); }
    shape_rect(&Clip, t->top, t->left, t->bottom, t->right);
    shape_combine(&Vis, &visible, &Clip, SECT);
    shape_combine(&cut, s, &Vis, SECT);
    if (shape_is_empty(&cut)) return;
    const uint8_t flip = mode & 4 ? 0xFF : 0;
    walk_start(&w, &cut);
    for (int y = cut.row[0]; y != 0x7FFF;) {
        const int next = walk_to(&w, y);
        for (; w.n && y < next; y++) {
            const uint32_t line = t->base + (uint32_t)(y - t->top) * t->row;
            const uint8_t bits = pat[y & 7] ^ flip;
            for (int i = 0; i + 1 < w.n; i += 2) {
                for (int at = w.on[i]; at < w.on[i + 1]; at++) {
                    const int x = at - t->left, on = bits >> (7 - (at & 7)) & 1;
                    switch (mode & 3) {
                    case 0: put_pixel(line, t->depth, x, on ? t->fore : t->back); break;
                    case 1: if (on) put_pixel(line, t->depth, x, t->fore); break;
                    case 2: if (on) put_pixel(line, t->depth, x, get_pixel(line, t->depth, x) ^ t->used); break;
                    case 3: if (on) put_pixel(line, t->depth, x, t->back); break;
                    }
                }
            }
            if (y < box[0]) box[0] = y;
            if (y + 1 > box[2]) box[2] = y + 1;
            if (w.on[0] < box[1]) box[1] = w.on[0];
            if (w.on[w.n - 1] > box[3]) box[3] = w.on[w.n - 1];
        }
        y = next;
    }
    if (dr_drew && box[0] < box[2]) dr_drew(t->base, box[0] - t->top, box[1] - t->left, box[2] - t->top, box[3] - t->left);
}

/* ---- shapes a row at a time ---- */
typedef struct { Shape *s; int n; int16_t cols[2048]; } Rows;

static void rows_start(Rows *r, Shape *s) { r->s = s; r->n = 0; shape_clear(s); }

static void rows_add(Rows *r, int y, const int16_t *cols, int n)       /* n = 0 ends the shape above */
{
    int16_t change[4096];
    int i = 0, k = 0, c = 0;
    while (i < r->n || k < n) {
        if (k >= n || (i < r->n && r->cols[i] < cols[k])) change[c++] = r->cols[i++];
        else if (i >= r->n || cols[k] < r->cols[i]) change[c++] = cols[k++];
        else { i++; k++; }
    }
    shape_row(r->s, y, change, c);
    memcpy(r->cols, cols, (size_t)n * sizeof *cols);
    r->n = n;
}

static void rows_span(Rows *r, int y, int from, int to)
{
    const int16_t c[2] = { (int16_t)from, (int16_t)to };
    rows_add(r, y, c, from < to ? 2 : 0);
}

/* a/b as a Fixed, cut off towards zero. */
static int32_t ratio(int a, int b) { return (int32_t)((int64_t)a * 65536 / b); }

/* The line's own pixels, a run of them on every row, then the pen's size added below
 * and to the right. */
static void line_shape(Shape *s, int h1, int v1, int h2, int v2, int pw, int ph)
{
    static Rows r;
    rows_start(&r, s);
    if (v1 > v2) { int t = v1; v1 = v2; v2 = t; t = h1; h1 = h2; h2 = t; }
    const int rows = v2 - v1 + 1;
    if (rows == 1 || h1 == h2) {
        shape_rect(s, v1, h1 < h2 ? h1 : h2, v2 + ph, (h1 > h2 ? h1 : h2) + pw);
        return;
    }
    if (pw <= 0 || ph <= 0) return;             /* but a straight line above needs only one of them */
    int *left = malloc((size_t)rows * 2 * sizeof *left), *right = left + rows;
    if (!left) return;
    const int32_t slope = ratio(h2 - h1, v2 - v1);
    int64_t x = ((int64_t)h1 << 16) + 0x8000 + (slope >> 1);
    int before = h1;
    for (int i = 0; i < rows; i++, x += slope) {
        const int last = i == rows - 1, at = last ? h2 : (int)(x >> 16);
        if (slope >= 65536) { left[i] = before; right[i] = last ? at + 1 : at; }
        else if (slope < -65536) { left[i] = last ? at : at + 1; right[i] = before + 1; }
        else { left[i] = at; right[i] = at + 1; }
        before = at;
    }
    for (int y = 0; y < rows + ph - 1; y++) {
        int from = 0x7FFF, to = -0x8000;
        for (int i = y - ph + 1 < 0 ? 0 : y - ph + 1; i <= y && i < rows; i++) {
            if (left[i] < from) from = left[i];
            if (right[i] > to) to = right[i];
        }
        rows_span(&r, v1 + y, from, to + pw - 1);
    }
    rows_add(&r, v2 + ph, NULL, 0);
    free(left);
}

/* A rectangle with the quarters of an oval at its corners; the whole of it when the oval
 * is as large. With `spill` a flat oval may reach a little out of the rectangle, as the
 * ROM's does on the inside of a frame. */
static void round_shape(Shape *s, int top, int left, int bottom, int right, int ow, int oh, int spill)
{
    static Rows r;
    const int w = right - left, h = bottom - top;
    rows_start(&r, s);
    if (w <= 0 || h <= 0) return;
    if (ow > w) ow = w;
    if (oh > h) oh = h;
    if (ow < 0) ow = 0;
    if (oh < 0) oh = 0;
    const int odd = ow & 1;
    const uint64_t aspect = ow ? ((uint64_t)oh << 16) / (uint64_t)ow : 0;
    const double scale = (double)(aspect * aspect) / 4294967296.0;          /* exact: aspect has few bits */
    int n = odd;                    /* pixels right of the middle, with a middle one */
    for (int y = 0; y < h; y++) {
        const int k = y < oh / 2 ? y : h - y <= (oh + 1) / 2 ? oh - (h - y) : -1;
        if (k >= 0 && ow) {         /* distances doubled, so that they are whole */
            const double off = 2.0 * k + 1 - oh, limit = (double)oh * oh - off * off;
            for (;; n++) {
                const double x = 2.0 * n + 1 - odd, inner = x > 1 ? x - 1 : 0;
                if (!(scale * x * x < limit + 1 && scale * inner * inner < limit)) break;
            }
            for (; n > odd; n--) {
                const double x = 2.0 * n - 1 - odd;
                if (scale * x * x < limit + 1) break;
            }
        }
        int cut = odd ? (n ? (ow + 1 - 2 * n) / 2 : (ow + 1) / 2) : ow / 2 - n;
        if (cut < 0 && !spill) cut = 0;
        rows_span(&r, top + y, left + cut, right - cut);
    }
    rows_add(&r, bottom, NULL, 0);
}

void dr_round(uint32_t region, int top, int left, int bottom, int right, int width, int height)
{
    static Shape s;
    round_shape(&s, top, left, bottom, right, width, height, 0);
    shape_write(&s, region);
}

static int ascending(const void *a, const void *b) { return *(const int16_t *)a - *(const int16_t *)b; }

static void poly_shape(Shape *s, uint32_t at)
{
    typedef struct { int top, bottom; int32_t slope; int64_t x; } Edge;
    static Rows r;
    const int points = (rd(at) - 10) / 4;
    int top = 0x7FFF, bottom = -0x8000, edges = 0;
    rows_start(&r, s);
    if (points < 2) return;
    Edge *e = malloc((size_t)points * sizeof *e);
    if (!e) return;
    at += 10;
    for (int i = 0; i < points; i++) {
        const uint32_t p = at + 4 * (uint32_t)i, q = at + 4 * (uint32_t)((i + 1) % points);
        int v1 = rd(p), h1 = rd(p + 2), v2 = rd(q), h2 = rd(q + 2);
        if (v1 == v2) continue;
        if (v1 > v2) { int t = v1; v1 = v2; v2 = t; t = h1; h1 = h2; h2 = t; }
        const int32_t slope = ratio(h2 - h1, v2 - v1);
        e[edges++] = (Edge){ v1, v2, slope, ((int64_t)h1 << 16) + 0x8000 + (slope >> 1) + (slope > 0 && slope < 65536 ? slope : slope < -65536 ? 65536 : 0) };
        if (v1 < top) top = v1;
        if (v2 > bottom) bottom = v2;
    }
    for (int y = top; y < bottom; y++) {
        int16_t c[2048], joined[2048];
        int n = 0, m = 0;
        for (int i = 0; i < edges; i++)
            if (y >= e[i].top && y < e[i].bottom) {
                if (n < 2048) c[n++] = (int16_t)(e[i].x >> 16);
                e[i].x += e[i].slope;
            }
        qsort(c, (size_t)n, sizeof *c, ascending);
        for (int i = 0; i < n; i++) if (m && joined[m - 1] == c[i]) m--; else joined[m++] = c[i];
        rows_add(&r, y, joined, m);
    }
    rows_add(&r, bottom, NULL, 0);
    free(e);
}

/* ---- drawing calls ---- */
static int recording(uint32_t port) { return m68k_r32(port + PIC_SAVE) || m68k_r32(port + RGN_SAVE); }

/* What a verb paints with. 0: something not done here. */
static int brush(uint32_t port, int verb, uint32_t fill, uint8_t pat[8], int *mode)
{
    *mode = 0;
    switch (verb) {
    case FRAME: case PAINT:
        *mode = rd(port + PN_MODE);
        if (*mode < 8 || *mode > 15) return 0;
        *mode -= 8;
        return pattern(pat, pattern_at(port, PN_PAT, PN_PAT));
    case ERASE: return pattern(pat, pattern_at(port, BK_PAT, BK_PAT));
    case INVERT:
        if (!(m68k_r8(HILITE_MODE) & 0x80)) return 0;
        memcpy(pat, black, 8);
        *mode = 2;
        return 1;
    default:
        return pattern(pat, fill) && pattern_at(port, FILL_PAT, FILL_PIXPAT);
    }
}

/* A fill leaves its pattern in the port. */
static void keep_fill(uint32_t port, const uint8_t pat[8])
{
    const uint32_t to = pattern_at(port, FILL_PAT, FILL_PIXPAT);
    for (uint32_t i = 0; i < 8; i++) m68k_w8(to + i, pat[i]);
}

/* Text leaves the pen between pixels in a colour port; moving it puts it in the middle. */
static void centre_pen(uint32_t port) { if (in_colour(port)) m68k_w16(port + 14, 0x8000); }

static void line_to(uint32_t port, const Target *t, const uint8_t pat[8], int mode, int v, int h)
{
    const int v0 = rd(port + PN_LOC), h0 = rd(port + PN_LOC + 2);
    const uint32_t poly = m68k_r32(port + POLY_SAVE);
    wr(port + PN_LOC, v); wr(port + PN_LOC + 2, h);
    centre_pen(port);
    if (poly) {
        uint32_t at = m68k_r32(poly);
        const uint32_t size = m68k_r16(at);
        const int first = size == 10;
        if (!mr_handle_resize(poly, size + (first ? 8 : 4))) return;
        at = m68k_r32(poly);
        m68k_w16(at, size + (first ? 8 : 4));
        at += size;
        if (first) { wr(at, v0); wr(at + 2, h0); at += 4; }
        wr(at, v); wr(at + 2, h);
    }
    if (rd(port + PN_VIS) < 0) return;
    line_shape(&S, h0, v0, h, v, rd(port + PN_SIZE + 2), rd(port + PN_SIZE));
    paint(t, port, &S, pat, mode);
}

static int line_trap(uint16_t w)
{
    const uint32_t port = the_port();
    Target t;
    uint8_t pat[8];
    int mode;
    if (recording(port) || m68k_r32(port + GRAF_PROCS) || !target(&t, port) || !brush(port, PAINT, 0, pat, &mode)) return 0;
    int v = pops(), h = pops();
    if (w == 0xA892) { v += rd(port + PN_LOC); h += rd(port + PN_LOC + 2); }
    line_to(port, &t, pat, mode, (int16_t)v, (int16_t)h);
    return 1;
}

/* The arguments of a shape: the pattern of a fill on top, a round rectangle's oval, the
 * shape itself. */
static int shape_trap(uint16_t w)
{
    enum { RECT, ROUND, OVAL, POLY, REGION } kind;
    int verb;
    if (w >= 0xA8A1 && w <= 0xA8A5) { kind = RECT; verb = w - 0xA8A1; }
    else if (w >= 0xA8B0 && w <= 0xA8B4) { kind = ROUND; verb = w - 0xA8B0; }
    else if (w >= 0xA8B7 && w <= 0xA8BB) { kind = OVAL; verb = w - 0xA8B7; }
    else if (w >= 0xA8C6 && w <= 0xA8CA) { kind = POLY; verb = w - 0xA8C6; }
    else if (w >= 0xA8D2 && w <= 0xA8D6) { kind = REGION; verb = w - 0xA8D2; }
    else return 0;

    const uint32_t port = the_port(), args = SP;
    Target t;
    uint8_t pat[8];
    int mode, ow = 0, oh = 0;
    if (recording(port) || m68k_r32(port + GRAF_PROCS) || !target(&t, port)) return 0;
    if (!brush(port, verb, verb == FILL ? m68k_r32(args) : 0, pat, &mode)) return 0;
    if (verb == FILL) { SP += 4; keep_fill(port, pat); }
    if (kind == ROUND) { oh = pops(); ow = pops(); }
    const uint32_t what = pop32();
    const int ph = rd(port + PN_SIZE), pw = rd(port + PN_SIZE + 2);
    if (verb == FRAME && kind == POLY) {        /* leaves the pen at the last point */
        const uint32_t at = m68k_r32(what), n = (m68k_r16(at) - 10) / 4;
        if (n) { m68k_w32(port + PN_LOC, m68k_r32(at + 10)); centre_pen(port); }
        for (uint32_t i = 1; i < n; i++) line_to(port, &t, pat, mode, rd(at + 10 + 4 * i), rd(at + 12 + 4 * i));
        return 1;
    }
    if (rd(port + PN_VIS) < 0) return 1;

    if (kind == POLY) {
        poly_shape(&S, m68k_r32(what));
    } else if (kind == REGION) {
        shape_read(&S, what);
        if (verb == FRAME) { shape_inset(&T, &S, pw, ph); shape_combine(&Clip, &S, &T, DIFF); shape_combine(&S, &Clip, &Clip, SECT); }
    } else {
        const int top = rd(what), left = rd(what + 2), bottom = rd(what + 4), right = rd(what + 6);
        if (kind == OVAL) { ow = right - left; oh = bottom - top; }
        if (kind == RECT) shape_rect(&S, top, left, bottom, right);
        else round_shape(&S, top, left, bottom, right, ow, oh, 0);
        if (verb == FRAME) {
            if (kind == RECT) shape_rect(&T, top + ph, left + pw, bottom - ph, right - pw);
            else round_shape(&T, top + ph, left + pw, bottom - ph, right - pw, ow - 2 * pw, oh - 2 * ph, 1);
            shape_combine(&Clip, &S, &T, DIFF);
            shape_combine(&S, &Clip, &Clip, SECT);
        }
    }
    paint(&t, port, &S, pat, mode);
    return 1;
}

/* ---- for text.c ---- */
int dr_ready(void)
{
    const uint32_t port = the_port();
    Target t;
    return !recording(port) && !m68k_r32(port + GRAF_PROCS) && target(&t, port);
}

void dr_paint(const Shape *s, int mode)
{
    const uint32_t port = the_port();
    Target t;
    if (rd(port + PN_VIS) >= 0 && target(&t, port)) paint(&t, port, s, black, mode);
}

/* ---- the port's own state ---- */
static uint32_t bounds_at(uint32_t port) { return in_colour(port) ? m68k_r32(m68k_r32(port + PORT_BITS)) + 6 : port + PORT_BITS + 6; }

static void offset_rect(uint32_t at, int dh, int dv)
{
    wr(at, rd(at) + dv); wr(at + 2, rd(at + 2) + dh);
    wr(at + 4, rd(at + 4) + dv); wr(at + 6, rd(at + 6) + dh);
}

/* Patterns of 8 by 8 bits; a port that has one in colours at present is left to the host. */
static int set_pattern(uint32_t port, uint32_t field, uint32_t from)
{
    const uint32_t to = pattern_at(port, field, field);
    if (!to) return 0;
    for (uint32_t i = 0; i < 8; i++) m68k_w8(to + i, m68k_r8(from + i));
    return 1;
}

static int state_trap(uint16_t w)
{
    if (w == 0xA873) { m68k_w32(m68k_r32(M.a[5]), pop32()); return 1; }             /* SetPort */
    if (w == 0xA874) { const uint32_t to = pop32(); m68k_w32(to, the_port()); return 1; }   /* GetPort */

    const uint32_t port = the_port();
    if (m68k_r32(port + PIC_SAVE)) return 0;
    switch (w) {
    case 0xA870: case 0xA871: {                                 /* LocalToGlobal, GlobalToLocal */
        const uint32_t at = pop32(), b = bounds_at(port);
        const int sign = w == 0xA870 ? -1 : 1;
        wr(at, rd(at) + sign * rd(b)); wr(at + 2, rd(at + 2) + sign * rd(b + 2));
        return 1;
    }
    case 0xA876: {                                              /* PortSize(width, height) */
        const int h = pops(), width = pops();
        wr(port + PORT_RECT + 4, rd(port + PORT_RECT) + h); wr(port + PORT_RECT + 6, rd(port + PORT_RECT + 2) + width);
        return 1;
    }
    case 0xA877: {                                              /* MovePortTo(left, top), from the bitmap's corner */
        const uint32_t b = bounds_at(port);
        const int v = pops(), h = pops();
        offset_rect(b, rd(port + PORT_RECT + 2) - h - rd(b + 2), rd(port + PORT_RECT) - v - rd(b));
        return 1;
    }
    case 0xA878: {                                              /* SetOrigin(h, v) */
        const int v = pops(), h = pops(), dv = (int16_t)(v - rd(port + PORT_RECT)), dh = (int16_t)(h - rd(port + PORT_RECT + 2));
        if (!dv && !dh) return 1;
        offset_rect(bounds_at(port), dh, dv);
        offset_rect(port + PORT_RECT, dh, dv);
        rg_offset(m68k_r32(port + VIS_RGN), dh, dv);
        return 1;
    }
    case 0xA879: rg_copy(pop32(), m68k_r32(port + CLIP_RGN)); return 1;         /* SetClip */
    case 0xA87A: rg_copy(m68k_r32(port + CLIP_RGN), pop32()); return 1;         /* GetClip */
    case 0xA87B: {                                              /* ClipRect */
        const uint32_t r = pop32();
        shape_rect(&S, rd(r), rd(r + 2), rd(r + 4), rd(r + 6));
        shape_write(&S, m68k_r32(port + CLIP_RGN));
        return 1;
    }
    case 0xA893: m68k_w32(port + PN_LOC, pop32()); centre_pen(port); return 1;      /* MoveTo */
    case 0xA894: {                                              /* Move */
        const int v = pops(), h = pops();
        wr(port + PN_LOC, rd(port + PN_LOC) + v); wr(port + PN_LOC + 2, rd(port + PN_LOC + 2) + h);
        centre_pen(port);
        return 1;
    }
    case 0xA896: wr(port + PN_VIS, rd(port + PN_VIS) - 1); return 1;                /* HidePen */
    case 0xA897: wr(port + PN_VIS, rd(port + PN_VIS) + 1); return 1;                /* ShowPen */
    case 0xA89A: m68k_w32(pop32(), m68k_r32(port + PN_LOC)); return 1;              /* GetPen */
    case 0xA89B: m68k_w32(port + PN_SIZE, pop32()); return 1;   /* PenSize */
    case 0xA89C: m68k_w16(port + PN_MODE, pop16()); return 1;   /* PenMode */
    case 0xA898: {                                              /* GetPenState */
        const uint32_t from = pattern_at(port, PN_PAT, PN_PAT);
        if (!from) return 0;
        const uint32_t to = pop32();
        for (uint32_t i = 0; i < 10; i += 2) m68k_w16(to + i, m68k_r16(port + PN_LOC + i));
        for (uint32_t i = 0; i < 8; i++) m68k_w8(to + 10 + i, m68k_r8(from + i));
        return 1;
    }
    case 0xA899: {                                              /* SetPenState */
        const uint32_t from = m68k_r32(SP);
        if ((in_colour(port) && rd(from + 8) < 0) || !set_pattern(port, PN_PAT, from + 10)) return 0;    /* a pattern in colours */
        SP += 4;
        for (uint32_t i = 0; i < 10; i += 2) m68k_w16(port + PN_LOC + i, m68k_r16(from + i));
        return 1;
    }
    case 0xA89D: case 0xA87C:                                   /* PenPat, BackPat */
        if (!set_pattern(port, w == 0xA89D ? PN_PAT : BK_PAT, m68k_r32(SP))) return 0;
        SP += 4;
        return 1;
    case 0xA89E: {                                              /* PenNormal */
        const uint32_t to = pattern_at(port, PN_PAT, PN_PAT);
        if (!to) return 0;
        for (uint32_t i = 0; i < 8; i++) m68k_w8(to + i, 0xFF);
        m68k_w32(port + PN_SIZE, 0x00010001);
        m68k_w16(port + PN_MODE, 8);
        return 1;
    }
    case 0xA887: m68k_w16(port + 68, pop16()); return 1;        /* TextFont */
    case 0xA888: m68k_w8(port + 70, pop16() & 0xFF); return 1;          /* TextFace, a byte */
    case 0xA889: m68k_w16(port + 72, pop16()); return 1;        /* TextMode */
    case 0xA88A: m68k_w16(port + 74, pop16()); return 1;        /* TextSize */
    case 0xA88E: m68k_w32(port + 76, pop32()); return 1;        /* SpaceExtra */
    default: return 0;
    }
}

/* ---- polygons ---- */
static int poly_trap(uint16_t w)
{
    const uint32_t port = the_port();
    if (w == 0xA8CB) {                                          /* OpenPoly */
        const uint32_t h = mr_handle_new(10);
        if (h) {
            const uint32_t at = m68k_r32(h);
            m68k_w16(at, 10);
            for (uint32_t i = 2; i < 10; i += 2) m68k_w16(at + i, 0);
            m68k_w32(port + POLY_SAVE, h);
            wr(port + PN_VIS, rd(port + PN_VIS) - 1);
        }
        m68k_w32(SP, h);
        return 1;
    }
    if (w == 0xA8CC) {                                          /* ClosePoly: works out the box */
        const uint32_t h = m68k_r32(port + POLY_SAVE);
        if (!h) return 1;
        const uint32_t at = m68k_r32(h), end = at + m68k_r16(at);
        int box[4] = { 0x7FFF, 0x7FFF, -0x8000, -0x8000 };
        for (uint32_t p = at + 10; p < end; p += 4) {
            const int v = rd(p), x = rd(p + 2);
            if (v < box[0]) box[0] = v;
            if (x < box[1]) box[1] = x;
            if (v > box[2]) box[2] = v;
            if (x > box[3]) box[3] = x;
        }
        for (uint32_t i = 0; i < 4 && at + 10 < end; i++) wr(at + 2 + 2 * i, box[i]);
        m68k_w32(port + POLY_SAVE, 0);
        wr(port + PN_VIS, rd(port + PN_VIS) + 1);
        return 1;
    }
    if (w == 0xA8CD) { mr_handle_dispose(pop32()); return 1; }  /* KillPoly */
    if (w == 0xA8CE) {                                          /* OffsetPoly(poly, dh, dv) */
        const int dv = pops(), dh = pops();
        const uint32_t at = m68k_r32(pop32()), end = at + m68k_r16(at);
        for (uint32_t p = at + 2; p < end; p += 4) { wr(p, rd(p) + dv); wr(p + 2, rd(p + 2) + dh); }
        return 1;
    }
    return 0;
}

/* ---- CopyBits ---- */
typedef struct {
    uint32_t base, row, table;                  /* table: 0 for a bitmap */
    int depth, top, left, bottom, right;
} Source;

/* A BitMap, a PixMap, or the bits of a colour port, by the top of rowBytes. */
static int source(Source *s, uint32_t at)
{
    const uint32_t kind = m68k_r16(at + 4) >> 14;
    uint32_t map = kind == 3 ? m68k_r32(m68k_r32(at)) : kind == 2 ? at : 0;
    if (kind == 1) return 0;
    if (!map) map = screen_map(m68k_r32(at));
    s->base = m68k_r32(at);
    if (kind == 3) s->base = m68k_r32(map);
    s->depth = map ? rd(map + 32) : 1;
    s->table = map && s->depth <= 8 ? m68k_r32(m68k_r32(map + 42)) : 0;
    s->row = m68k_r16((map ? map : at) + 4) & 0x3FFF;
    if (kind) at = map;
    s->top = rd(at + 6); s->left = rd(at + 8); s->bottom = rd(at + 10); s->right = rd(at + 12);
    return s->depth == 1 || s->depth == 2 || s->depth == 4 || s->depth == 8;
}

static int is_colour(uint32_t at, uint32_t part) { return m68k_r16(at) == part && m68k_r16(at + 2) == part && m68k_r16(at + 4) == part; }

/* What the source's pixel values become, going by their colours on the device. 0: not done here. */
static int translate(uint32_t pixel[256], uint32_t port, uint32_t table, int depth, int to_depth, int mode)
{
    const uint32_t device = cl_device_table();
    if (!device || depth == 1 || mode == 4 || !is_colour(port + FG_RGB, 0) || !is_colour(port + BK_RGB, 0xFFFF)) return 0;      /* tinted */
    const int same = depth == to_depth && m68k_r32(table) == m68k_r32(device);       /* to_depth 0: never */
    const uint32_t last = m68k_r16(table + 6);
    for (uint32_t i = 0; i < 1u << depth; i++) pixel[i] = same ? i : cl_pixel(cl_read(table + 10 + 8 * (i <= last ? i : last)));
    return 1;
}

/* Puts w by h pixel values, one to a byte, at (top, left) in `to`. Without `pixel` they are
 * bits, drawn in the port's colours. `mask` may be NULL. */
static void put_pixels(uint32_t port, const Source *to, const uint8_t *from, int w, int h, int top, int left,
                       const uint32_t *pixel, int mode, const Shape *mask)
{
    static Walk walk;
    int box[4] = { 0x7FFF, 0x7FFF, -0x8000, -0x8000 };
    const uint32_t all = (1u << to->depth) - 1, fore = m68k_r32(port + FG_COLOR), back = m68k_r32(port + BK_COLOR);
    shape_rect(&S, top, left, top + h, left + w);
    shape_rect(&T, to->top, to->left, to->bottom, to->right);
    shape_combine(&Clip, &S, &T, SECT);
    if (mask) { shape_combine(&S, &Clip, mask, SECT); shape_combine(&Clip, &S, &S, SECT); }
    if (to->base == m68k_r32(m68k_r32(m68k_r32(port + PORT_BITS)))) {
        if (rd(port + PN_VIS) < 0) return;
        shape_read(&T, m68k_r32(port + VIS_RGN)); shape_combine(&S, &Clip, &T, SECT);
        shape_read(&T, m68k_r32(port + CLIP_RGN)); shape_combine(&Clip, &S, &T, SECT);
        if (Within) { shape_combine(&S, &Clip, Within, SECT); shape_combine(&Clip, &S, &S, SECT); }
    }
    if (shape_is_empty(&Clip)) return;
    walk_start(&walk, &Clip);
    for (int y = Clip.row[0]; y != 0x7FFF;) {
        const int next = walk_to(&walk, y);
        for (; walk.n && y < next; y++) {
            const uint32_t line = to->base + (uint32_t)(y - to->top) * to->row;
            const uint8_t *row = from + (size_t)(y - top) * (size_t)w;
            for (int i = 0; i + 1 < walk.n; i += 2)
                for (int at = walk.on[i]; at < walk.on[i + 1]; at++) {
                    const int x = at - to->left;
                    uint32_t v = row[at - left];
                    if (pixel) {
                        v = (mode & 4 ? ~pixel[v] : pixel[v]) & all;
                        if (mode & 3) {
                            const uint32_t old = get_pixel(line, to->depth, x);
                            v = (mode & 3) == 1 ? old | v : (mode & 3) == 2 ? old ^ v : old & ~v;
                        }
                    } else {                                    /* as a pattern's */
                        if (mode & 4) v ^= 1;
                        if (!v && (mode & 3)) continue;
                        v = (mode & 3) == 2 ? ~get_pixel(line, to->depth, x) : v && (mode & 3) != 3 ? fore : back;
                    }
                    put_pixel(line, to->depth, x, v);
                }
            if (y < box[0]) box[0] = y;
            if (y + 1 > box[2]) box[2] = y + 1;
            if (walk.on[0] < box[1]) box[1] = walk.on[0];
            if (walk.on[walk.n - 1] > box[3]) box[3] = walk.on[walk.n - 1];
        }
        y = next;
    }
    if (dr_drew && box[0] < box[2]) dr_drew(to->base, box[0] - to->top, box[1] - to->left, box[2] - to->top, box[3] - to->left);
}

static int copy_bits(void)
{
    static Shape mask;
    const uint32_t port = the_port(), mask_region = m68k_r32(SP), dst_rect = m68k_r32(SP + 6), src_rect = m68k_r32(SP + 10);
    const int mode = rd(SP + 4), top = rd(dst_rect), left = rd(dst_rect + 2), w = rd(dst_rect + 6) - left, h = rd(dst_rect + 4) - top;
    const int stop = rd(src_rect), sleft = rd(src_rect + 2);
    Source from, to;
    uint32_t pixel[256];
    if (recording(port) || m68k_r32(port + GRAF_PROCS) || mode < 0 || mode > 7 || !in_colour(port)) return 0;
    if (!source(&from, m68k_r32(SP + 18)) || !source(&to, m68k_r32(SP + 14))) return 0;
    if (rd(src_rect + 4) - stop != h || rd(src_rect + 6) - sleft != w) return 0;            /* to be scaled */
    if (stop < from.top || sleft < from.left || stop + h > from.bottom || sleft + w > from.right) return 0;
    if (!cl_device_table()) return 0;
    if (from.table && (!to.table || !translate(pixel, port, from.table, from.depth, to.depth, mode))) return 0;

    SP += 22;
    if (w <= 0 || h <= 0) return 1;
    uint8_t *copy = malloc((size_t)w * (size_t)h);              /* the two may overlap */
    if (!copy) return 1;
    for (int y = 0; y < h; y++) {
        const uint32_t line = from.base + (uint32_t)(stop + y - from.top) * from.row;
        for (int x = 0; x < w; x++) copy[(size_t)y * (size_t)w + (size_t)x] = (uint8_t)get_pixel(line, from.depth, sleft + x - from.left);
    }
    if (mask_region) shape_read(&mask, mask_region);
    put_pixels(port, &to, copy, w, h, top, left, from.table ? pixel : NULL, mode, mask_region ? &mask : NULL);
    free(copy);
    return 1;
}

/* ---- pictures ---- */
typedef struct {
    uint32_t at, end;                           /* in the picture */
    int version, dh, dv;                        /* from its coordinates to the port's */
    int rect[3][4], oval_w, oval_h, mode;       /* last rectangle, round rectangle, oval */
    uint8_t fill[8];
} Picture;

static int r8s(uint32_t a) { return (int8_t)m68k_r8(a); }

/* An image in a picture. Returns 0 if it is not done here; only looks unless `show`. */
static int picture_bits(Picture *p, int op, uint32_t port, int show)
{
    static Shape mask;
    Source to;
    uint32_t at = p->at, table = 0, pixel[256];
    const uint32_t row_bytes = m68k_r16(at) & 0x3FFF;
    const int is_map = (m68k_r16(at) & 0x8000) != 0, packed = row_bytes >= 8;      /* whatever the opcode says */
    const int top = rd(at + 2), left = rd(at + 4), bottom = rd(at + 6), right = rd(at + 8);
    int depth = 1;
    at += 10;
    if (is_map) {
        depth = rd(at + 18);
        table = at + 36;
        at = table + 8 + 8 * (m68k_r16(table + 6) + 1);
    }
    const int stop = rd(at), sleft = rd(at + 2), h = rd(at + 4) - stop, w = rd(at + 6) - sleft;
    const int dtop = rd(at + 8), dleft = rd(at + 10), mode = rd(at + 16);
    if (rd(at + 12) - dtop != h || rd(at + 14) - dleft != w || stop < top || sleft < left || stop + h > bottom || sleft + w > right) return 0;
    if (w <= 0 || h <= 0 || mode < 0 || mode > 7 || (depth != 1 && depth != 2 && depth != 4 && depth != 8)) return 0;
    if (!in_colour(port) || !source(&to, port + PORT_BITS) || !to.table) return 0;
    if (is_map && !translate(pixel, port, table, depth, 0, mode)) return 0;
    at += 18;
    if (op & 1) {
        if (show) { shape_read_at(&mask, at); shape_offset(&mask, p->dh, p->dv); }
        at += m68k_r16(at);
    }
    uint8_t *pixels = show ? malloc((size_t)w * (size_t)h) : NULL, *line = malloc(row_bytes + 130);
    if (!line || (show && !pixels)) { free(line); free(pixels); return 0; }
    for (int y = top; y < bottom; y++) {
        uint32_t n = 0;
        if (packed) {
            uint32_t size = m68k_r8(at++);
            if (row_bytes > 250) size = size << 8 | m68k_r8(at++);
            const uint32_t stop_at = at + size;
            while (at < stop_at && n < row_bytes) {
                const int c = r8s(at++);
                if (c >= 0) for (int i = 0; i <= c; i++) line[n++] = (uint8_t)m68k_r8(at++);
                else if (c != -128) { memset(line + n, (int)m68k_r8(at++), (size_t)(1 - c)); n += (uint32_t)(1 - c); }
            }
            at = stop_at;
        } else for (; n < row_bytes; n++) line[n] = (uint8_t)m68k_r8(at++);
        for (; n < row_bytes; n++) line[n] = 0;
        if (show && y >= stop && y < stop + h)
            for (int x = 0; x < w; x++) {
                const int bit = (sleft - left + x) * depth;
                pixels[(size_t)(y - stop) * (size_t)w + (size_t)x] = (uint8_t)(line[bit >> 3] >> (8 - depth - (bit & 7)) & ((1 << depth) - 1));
            }
    }
    if (show) put_pixels(port, &to, pixels, w, h, dtop + p->dv, dleft + p->dh, is_map ? pixel : NULL, mode, op & 1 ? &mask : NULL);
    free(pixels);
    free(line);
    p->at = at;
    return 1;
}

/* A rectangle, round rectangle or oval, through its own trap: arguments go below the stack. */
static int picture_shape(Picture *p, uint16_t trap, const int r[4], int verb)
{
    const uint32_t sp = SP, rect = sp - 16, fill = sp - 8;
    for (uint32_t i = 0; i < 4; i++) wr(rect + 2 * i, r[i] + (i & 1 ? p->dh : p->dv));
    for (uint32_t i = 0; i < 8; i++) m68k_w8(fill + i, p->fill[i]);
    SP = rect - 4;
    m68k_w32(SP, rect);
    if (trap == 0xA8B0) { SP -= 4; wr(SP, p->oval_h); wr(SP + 2, p->oval_w); }
    if (verb == FILL) { SP -= 4; m68k_w32(SP, fill); }
    const int done = shape_trap((uint16_t)(trap + verb));
    SP = sp;
    return done;
}

static void picture_colour(uint32_t port, int back, Colour c)
{
    const uint32_t rgb = port + (back ? BK_RGB : FG_RGB);
    m68k_w16(rgb, c.red); m68k_w16(rgb + 2, c.green); m68k_w16(rgb + 4, c.blue);
    m68k_w32(port + (back ? BK_COLOR : FG_COLOR), cl_pixel(c));
}

/* Goes through a picture, drawing it if `show`. 0: there is something not done here. */
static int play(Picture p, uint32_t port, int show)
{
    static Shape within;
    shape_clear(&within);                       /* nothing shows before a picture sets its clip */
    Within = &within;
    while (p.at < p.end) {
        if (p.version == 2) p.at += p.at & 1;
        const int op = (int)(p.version == 2 ? m68k_r16(p.at) : m68k_r8(p.at));
        p.at += (uint32_t)p.version;
        const uint32_t a = p.at;
        switch (op) {
        case 0x00: case 0x1C: case 0x1E: break;                 /* NOP, highlight mode, default highlight */
        case 0x01:                                              /* clip */
            if (m68k_r16(a) < 10) return 0;
            shape_read_at(&within, a);
            shape_offset(&within, p.dh, p.dv);
            p.at += m68k_r16(a);
            break;
        case 0x02: case 0x09:                                   /* background, pen pattern */
            if (show) for (uint32_t i = 0; i < 8; i++) m68k_w8(pattern_at(port, op == 2 ? BK_PAT : PN_PAT, op == 2 ? BK_PAT : PN_PAT) + i, m68k_r8(a + i));
            p.at += 8;
            break;
        case 0x0A: for (uint32_t i = 0; i < 8; i++) p.fill[i] = (uint8_t)m68k_r8(a + i); p.at += 8; break;
        case 0x03: case 0x05: case 0x0D: p.at += 2; break;      /* for text, which is refused */
        case 0x04: p.at += 1; break;
        case 0x06: p.at += 4; break;
        case 0x10: p.at += 8; break;
        case 0x07: if (show) m68k_w32(port + PN_SIZE, m68k_r32(a)); p.at += 4; break;
        case 0x08:
            if (rd(a) < 8 || rd(a) > 15) return 0;
            if (show) m68k_w16(port + PN_MODE, m68k_r16(a));
            p.at += 2;
            break;
        case 0x0B: p.oval_h = rd(a); p.oval_w = rd(a + 2); p.at += 4; break;
        case 0x0C:                                              /* origin, which takes the clip along */
            p.dh -= rd(a); p.dv -= rd(a + 2);
            shape_offset(&within, -rd(a), -rd(a + 2));
            p.at += 4;
            break;
        case 0x1A: case 0x1B:
            if (show) picture_colour(port, op == 0x1B, cl_read(a));
            else if (!is_colour(a, op == 0x1A ? 0 : 0xFFFF)) p.mode = 1;            /* images would be tinted */
            p.at += 6;
            break;
        case 0x1D: case 0x1F: p.at += 6; break;                 /* highlight, arithmetic colour */
        case 0x20: case 0x21: case 0x22: case 0x23: {           /* lines: long, from the pen, short, both */
            uint32_t at = a;
            if (!(op & 1)) { if (show) { wr(port + PN_LOC, rd(at) + p.dv); wr(port + PN_LOC + 2, rd(at + 2) + p.dh); } at += 4; }
            if (show) {
                uint8_t pat[8];
                Target t;
                int mode;
                const int v = op & 2 ? rd(port + PN_LOC) + r8s(at + 1) : rd(at) + p.dv, h = op & 2 ? rd(port + PN_LOC + 2) + r8s(at) : rd(at + 2) + p.dh;
                if (target(&t, port) && brush(port, PAINT, 0, pat, &mode)) line_to(port, &t, pat, mode, v, h);
            }
            p.at = at + (op & 2 ? 2 : 4);
            break;
        }
        case 0x90: case 0x91: case 0x98: case 0x99:
            if (p.mode || !picture_bits(&p, op, port, show)) return 0;
            break;
        case 0xA0: p.at += 2; break;                            /* comments */
        case 0xA1: p.at += 4 + m68k_r16(a + 2); break;
        case 0xFF: return 1;
        case 0x0C00: p.at += 24; break;
        default: {
            const int kind = op >> 4, verb = op & 7;
            if (kind < 3 || kind > 5 || verb > 4) return 0;
            int *r = p.rect[kind - 3];
            if (!(op & 8)) { for (uint32_t i = 0; i < 4; i++) r[i] = rd(a + 2 * i); p.at += 8; }
            if (verb == INVERT && !(m68k_r8(HILITE_MODE) & 0x80)) return 0;
            if (show) picture_shape(&p, kind == 3 ? 0xA8A1 : kind == 4 ? 0xA8B0 : 0xA8B7, r, verb);
        }
        }
    }
    return 1;
}

static int draw_picture(void)
{
    const uint32_t port = the_port(), dst = m68k_r32(SP), handle = m68k_r32(SP + 4), at = handle ? m68k_r32(handle) : 0;
    Target t;
    if (!at || recording(port) || m68k_r32(port + POLY_SAVE) || m68k_r32(port + GRAF_PROCS) || !in_colour(port) || !target(&t, port)) return 0;
    const uint32_t pen = pattern_at(port, PN_PAT, PN_PAT), ground = pattern_at(port, BK_PAT, BK_PAT), filling = pattern_at(port, FILL_PAT, FILL_PIXPAT);
    const int top = rd(at + 2), left = rd(at + 4);
    if (!pen || !ground || !filling || rd(dst + 4) - rd(dst) != rd(at + 6) - top || rd(dst + 6) - rd(dst + 2) != rd(at + 8) - left) return 0;       /* to be scaled */
    Picture p = { at + 10, at + mr_handle_size(handle), 0, rd(dst + 2) - left, rd(dst) - top, { { 0 } }, 0, 0, 0, { 255, 255, 255, 255, 255, 255, 255, 255 } };
    if (m68k_r16(p.at) == 0x1101) { p.version = 1; p.at += 2; }
    else if (m68k_r32(p.at) == 0x001102FF) { p.version = 2; p.at += 4; }
    else return 0;

    /* It starts with everything as in a new port, and leaves the port as it was. */
    const uint32_t between = m68k_r16(port + 14);       /* see centre_pen */
    uint8_t state[PIC_SAVE - FG_RGB], patterns[24];
    for (uint32_t i = 0; i < sizeof state; i++) state[i] = (uint8_t)m68k_r8(port + FG_RGB + i);
    for (uint32_t i = 0; i < 8; i++) {
        patterns[i] = (uint8_t)m68k_r8(pen + i); patterns[8 + i] = (uint8_t)m68k_r8(ground + i); patterns[16 + i] = (uint8_t)m68k_r8(filling + i);
        m68k_w8(pen + i, 0xFF); m68k_w8(ground + i, 0);
    }
    m68k_w32(port + PN_SIZE, 0x00010001);
    m68k_w16(port + PN_MODE, 8);
    const Colour ink = { 0, 0, 0 }, paper = { 0xFFFF, 0xFFFF, 0xFFFF };
    picture_colour(port, 0, ink);
    picture_colour(port, 1, paper);
    const int done = play(p, port, 0) && play(p, port, 1);
    Within = NULL;
    for (uint32_t i = 0; i < sizeof state; i++) m68k_w8(port + FG_RGB + i, state[i]);
    for (uint32_t i = 0; i < 8; i++) { m68k_w8(pen + i, patterns[i]); m68k_w8(ground + i, patterns[8 + i]); m68k_w8(filling + i, patterns[16 + i]); }
    m68k_w16(port + 14, between);
    if (done) SP += 8;
    return done;
}

int dr_trap(uint16_t word)
{
    const uint16_t w = word & ~0x0400;
    const uint32_t sp = SP, ret = m68k_r32(SP);
    if ((w & 0xFF00) != 0xA800) return 0;
    if (word & 0x0400) SP += 4;
    if (!(w == 0xA891 || w == 0xA892 ? line_trap(w) : w == 0xA8EC ? copy_bits() : w == 0xA8F6 ? draw_picture() : shape_trap(w) || state_trap(w) || poly_trap(w))) { SP = sp; return 0; }
    if (word & 0x0400) { SP -= 4; m68k_w32(SP, ret); }
    return 1;
}
