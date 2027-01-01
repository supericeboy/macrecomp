/* window.c - the Window Manager (see window.h).
 *
 * What the routines do to the windows, and the look of the standard ones, was worked out
 * from a Quadra's ROM and its System file, and is compared with them by
 * tools/rom_check.py. */
#include "macrecomp/window.h"
#include "macrecomp/m68k.h"

static uint32_t pop16(void) { const uint32_t v = m68k_r16(SP); SP += 2; return v; }
static uint32_t pop32(void) { const uint32_t v = m68k_r32(SP); SP += 4; return v; }
static int pops(void) { return (int16_t)pop16(); }
static int rd(uint32_t a) { return (int16_t)m68k_r16(a); }
static void wr(uint32_t a, int v) { m68k_w16(a, (uint32_t)v & 0xFFFF); }
static void push16(int v) { SP -= 2; wr(SP, v); }
static void push32(uint32_t v) { SP -= 4; m68k_w32(SP, v); }
static void result(int yes) { m68k_w8(SP, yes ? 1 : 0); }

enum {      /* a WindowRecord, after its port */
    PORT_BITS = 2, PORT_VERSION = 6, PORT_RECT = 16, VIS_RGN = 24, CLIP_RGN = 28, PIC_SAVE = 92, RGN_SAVE = 96,
    KIND = 108, VISIBLE = 110, HILITED = 111, GO_AWAY = 112, SPARE = 113, STRUCTURE = 114, CONTENT = 118, UPDATE = 122,
    DEFINITION = 126, DATA = 130, TITLE = 134, TITLE_WIDTH = 138, CONTROLS = 140, NEXT = 144, PICTURE = 148, REF_CON = 152, RECORD = 156
};
enum {      /* low memory */
    WINDOW_LIST = 0x9D6, SAVE_UPDATE = 0x9DA, PAINT_WHITE = 0x9DC, WMGR_PORT = 0x9DE, OLD_STRUCTURE = 0x9E6, OLD_CONTENT = 0x9EA,
    GRAY_RGN = 0x9EE, SAVE_VIS = 0x9F2, DRAG_HOOK = 0x9F6, DRAG_PATTERN = 0xA34, DESK_PATTERN = 0xA3C, CUR_ACTIVATE = 0xA64,
    CUR_DEACTIVE = 0xA68, DESK_HOOK = 0xA6C, GHOST_WINDOW = 0xA84, MBAR_HEIGHT = 0xBAA, TEMP_RECT = 0x9FA, AUX_LIST = 0xCD0,
    DESK_CPAT = 0xCD8, WMGR_CPORT = 0xD2C, MAIN_DEVICE = 0x8A4, THE_DEVICE = 0xCC8, DESK_FLAGS = 0x20B
};
enum { AUX_NEXT = 0, AUX_OWNER = 4, AUX_TABLE = 8, AUX_FLAGS = 16, AUX_SIZE = 28 };
enum { DRAW, HIT, CALC, NEW, DISPOSE, GROW, GROW_ICON };                        /* to a definition function */
enum { NO_HIT, IN_CONTENT, IN_DRAG, IN_GROW, IN_GO_AWAY, IN_ZOOM_IN, IN_ZOOM_OUT };     /* from it */
enum { T_WDEF = 0x57444546, T_WCTB = 0x77637462, T_WIND = 0x57494E44 };

/* ---- the Toolbox, for ourselves ---- */
static void call1(uint16_t w, uint32_t a) { push32(a); mr_toolbox(w); }
static void call2(uint16_t w, uint32_t a, uint32_t b) { push32(a); push32(b); mr_toolbox(w); }
static void call3(uint16_t w, uint32_t a, uint32_t b, uint32_t c) { push32(a); push32(b); push32(c); mr_toolbox(w); }
static int ask(uint16_t w, uint32_t a) { push16(0); push32(a); mr_toolbox(w); const int yes = m68k_r8(SP) != 0; SP += 2; return yes; }
static int asks(uint16_t w) { push16(0); mr_toolbox(w); const int yes = m68k_r8(SP) != 0; SP += 2; return yes; }

static uint32_t new_rgn(void) { push32(0); mr_toolbox(0xA8D8); return pop32(); }
static void dispose_rgn(uint32_t r) { call1(0xA8D9, r); }
static void copy(uint32_t a, uint32_t to) { call2(0xA8DC, a, to); }
static void sect(uint32_t a, uint32_t b, uint32_t to) { call3(0xA8E4, a, b, to); }
static void join(uint32_t a, uint32_t b, uint32_t to) { call3(0xA8E5, a, b, to); }
static void cut(uint32_t a, uint32_t b, uint32_t to) { call3(0xA8E6, a, b, to); }
static void xor(uint32_t a, uint32_t b, uint32_t to) { call3(0xA8E7, a, b, to); }
static int empty(uint32_t r) { const uint32_t at = m68k_r32(r); return rd(at + 2) >= rd(at + 6) || rd(at + 4) >= rd(at + 8); }
static void offset(uint32_t r, int dh, int dv) { push32(r); push16(dh); push16(dv); mr_toolbox(0xA8E0); }
static void rect_rgn(uint32_t r, int top, int left, int bottom, int right)
{
    push32(r); push16(left); push16(top); push16(right); push16(bottom); mr_toolbox(0xA8DE);
}
static int inside(int v, int h, uint32_t r)
{
    push16(0); push32((uint32_t)v << 16 | ((uint32_t)h & 0xFFFF)); push32(r);
    mr_toolbox(0xA8E8);
    const int yes = m68k_r8(SP) != 0;
    SP += 2;
    return yes;
}

static uint32_t the_port(void) { return m68k_r32(m68k_r32(M.a[5])); }
static void set_port(uint32_t p) { call1(0xA873, p); }
static uint32_t bounds(uint32_t port)           /* where a port's bounds are */
{
    return m68k_r16(port + PORT_VERSION) & 0x8000 ? m68k_r32(m68k_r32(port + PORT_BITS)) + 6 : port + PORT_BITS + 6;
}
static uint32_t screen_bounds(void) { return m68k_r32(m68k_r32(m68k_r32(m68k_r32(MAIN_DEVICE)) + 22)) + 6; }
static int screen_depth(void) { return rd(m68k_r32(m68k_r32(m68k_r32(m68k_r32(MAIN_DEVICE)) + 22)) + 32); }
static uint32_t wmgr(void) { return m68k_r32(WMGR_CPORT); }
static uint32_t clip(void) { return m68k_r32(wmgr() + CLIP_RGN); }

static uint32_t next(uint32_t w) { return m68k_r32(w + NEXT); }
static int visible(uint32_t w) { return m68k_r8(w + VISIBLE) != 0; }
static uint32_t structure(uint32_t w) { return m68k_r32(w + STRUCTURE); }
static uint32_t content(uint32_t w) { return m68k_r32(w + CONTENT); }
static uint32_t update(uint32_t w) { return m68k_r32(w + UPDATE); }
static uint32_t vis(uint32_t w) { return m68k_r32(w + VIS_RGN); }

static uint32_t first_visible(uint32_t w)
{
    const uint32_t ghost = m68k_r32(GHOST_WINDOW);
    while (w && (!visible(w) || w == ghost)) w = next(w);
    return w;
}
static uint32_t front(void) { return first_visible(m68k_r32(WINDOW_LIST)); }

/* ---- a window's colours ---- */
static uint32_t aux(uint32_t w)                 /* its AuxWinRec, or the default one at the end of the list */
{
    uint32_t h = m68k_r32(AUX_LIST), last = 0;
    while (h) {
        const uint32_t at = m68k_r32(h), owner = m68k_r32(at + AUX_OWNER);
        if (owner == w) return h;
        if (!owner) last = h;
        h = m68k_r32(at + AUX_NEXT);
    }
    return last;
}
static int variation(uint32_t w)
{
    const uint32_t h = aux(w);
    if (h && m68k_r32(m68k_r32(h) + AUX_OWNER) == w) return (int)m68k_r8(m68k_r32(h) + AUX_FLAGS);
    return (int)(m68k_r32(w + DEFINITION) >> 24) & 15;                          /* as with 24-bit addresses */
}

typedef struct { int v[3]; } Rgb;
enum { C_CONTENT, C_FRAME, C_TEXT, C_HILITE, C_TITLE, C_HILITE_LIGHT, C_HILITE_DARK, C_TITLE_LIGHT, C_TITLE_DARK, C_DIALOG_LIGHT, C_DIALOG_DARK, C_TINGE_LIGHT, C_TINGE_DARK, NCOLOURS };
static const uint16_t Plain[NCOLOURS][3] = {    /* if a table says nothing */
    { 0xFFFF, 0xFFFF, 0xFFFF }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0xFFFF, 0xFFFF, 0xFFFF }, { 0xFFFF, 0xFFFF, 0xFFFF }, { 0, 0, 0 }, { 0xFFFF, 0xFFFF, 0xFFFF }, { 0, 0, 0 },
    { 0xCCCC, 0xCCCC, 0xFFFF }, { 0, 0, 0 }, { 0xCCCC, 0xCCCC, 0xFFFF }, { 0x3333, 0x3333, 0x6666 }
};
static void window_colours(uint32_t w, Rgb c[NCOLOURS])
{
    for (int i = 0; i < NCOLOURS; i++) for (int k = 0; k < 3; k++) c[i].v[k] = Plain[i][k];
    const uint32_t h = aux(w), table = h ? m68k_r32(m68k_r32(h) + AUX_TABLE) : 0, at = table ? m68k_r32(table) : 0;
    if (!at) return;
    const int n = rd(at + 6);
    for (int i = 0; i <= n && i < 64; i++) {
        const uint32_t spec = at + 8 + 8 * (uint32_t)i;
        const int part = rd(spec);
        if (part >= 0 && part < NCOLOURS) for (uint32_t k = 0; k < 3; k++) c[part].v[k] = (int)m68k_r16(spec + 2 + 2 * k);
    }
}
static Rgb blend(Rgb light, Rgb dark, int part)         /* in fifteenths of the light */
{
    if (part == 15) return light;
    for (int k = 0; k < 3; k++) {
        const int v = dark.v[k] + (light.v[k] - dark.v[k]) * part / 15 + 1;
        light.v[k] = v > 0xFFFF ? 0xFFFF : v;
    }
    return light;
}
static void use_colour(uint16_t w, Rgb c)
{
    push16(c.v[2]); push16(c.v[1]); push16(c.v[0]);
    call1(w, SP);
    SP += 6;
}
static void fore(Rgb c) { use_colour(0xAA14, c); }
static void back(Rgb c) { use_colour(0xAA15, c); }
static const Rgb Black = { { 0, 0, 0 } }, White = { { 0xFFFF, 0xFFFF, 0xFFFF } };

/* ---- the standard window ---- */
enum { TITLE_BAR = 18, TITLE_SIZE = 12 };
typedef struct { int top, left, bottom, right; } Box;

static void on_box(uint16_t w, Box b)
{
    push16(b.right); push16(b.bottom); push16(b.left); push16(b.top);
    call1(w, SP);
    SP += 8;
}
static void fill(int top, int left, int bottom, int right) { const Box b = { top, left, bottom, right }; on_box(0xA8A2, b); }
static void frame(Box b) { on_box(0xA8A1, b); }
static Box larger(Box b, int by) { b.top -= by; b.left -= by; b.bottom += by; b.right += by; return b; }

static Box content_box(uint32_t w)              /* on the screen */
{
    const uint32_t o = bounds(w), r = w + PORT_RECT;
    const int dv = rd(o), dh = rd(o + 2);
    const Box b = { rd(r) - dv, rd(r + 2) - dh, rd(r + 4) - dv, rd(r + 6) - dh };
    return b;
}

static int is_dialog(int kind) { return (kind & 7) == 1 || (kind & 7) == 5; }
static int has_title(int kind) { return !(kind & 3) || (kind & 7) == 5; }
static int has_zoom(int kind) { return (kind & 11) == 8; }
static int in_colour(void) { return screen_depth() >= 4; }

static Box title_box(Box c, int kind)           /* within the frame */
{
    const int border = is_dialog(kind) ? 7 : 0;
    const Box b = { c.top - TITLE_BAR - (border ? 4 : 0), c.left - border, c.top - 1 - (border ? 4 : 0), c.right + border };
    return b;
}
enum { GADGET = 11 };
static int gadget_top(Box t) { return t.top + 3; }
static int go_away_left(Box t) { return t.left + 8; }
static int zoom_left(Box t) { return t.right - 19; }

static void calculate(uint32_t w, int kind)
{
    const Box c = content_box(w);
    const uint32_t s = structure(w);
    rect_rgn(content(w), c.top, c.left, c.bottom, c.right);
    if (is_dialog(kind)) { rect_rgn(s, c.top - 8 - (has_title(kind) ? 15 : 0), c.left - 8, c.bottom + 8, c.right + 8); return; }
    const int top = c.top - 1 - (has_title(kind) ? TITLE_BAR : 0), shadow = has_title(kind) ? 1 : (kind & 3) == 3 ? 2 : 0;
    rect_rgn(s, top, c.left - 1, c.bottom + 1, c.right + 1);
    if (!shadow) return;
    const uint32_t r = new_rgn();
    rect_rgn(r, top + shadow, c.left - 1 + shadow, c.bottom + 1 + shadow, c.right + 1 + shadow);
    join(s, r, s);
    dispose_rgn(r);
}

static void bar(const uint8_t *rows, int n, int top, int left)          /* a small picture, in the fore colour */
{
    for (int y = 0; y < n; y++)
        for (int x = 0; x < 8; x++) if (rows[y] & 0x80 >> x) fill(top + y, left + x, top + y + 1, left + x + 1);
}

static void gadget(int top, int left, int zoom, int pressed, const Rgb c[NCOLOURS])
{
    if (!in_colour()) {
        fore(White); fill(top, left - 1, top + GADGET, left + GADGET + 1);
        fore(Black);
        frame((Box){ top, left, top + GADGET, left + GADGET });
        if (zoom && !pressed) frame((Box){ top, left, top + 7, left + 7 });
    }
    else if (!pressed) {
        const Rgb dark = blend(c[C_TINGE_LIGHT], c[C_TINGE_DARK], 0);
        fore(dark); fill(top, left, top + GADGET, left + GADGET);
        fore(c[C_TINGE_LIGHT]); fill(top + 1, left + 1, top + GADGET, left + GADGET);
        fore(dark); fill(top + 2, left + 2, top + 10, left + 10);
        fore(blend(c[C_HILITE_LIGHT], c[C_HILITE_DARK], 11)); fill(top + 2, left + 2, top + 9, left + 9);
        if (zoom) { fore(dark); fill(top + 2, left + 6, top + 7, left + 7); fill(top + 6, left + 2, top + 7, left + 7); }
        return;
    }
    if (!pressed) return;
    static const uint8_t rays[] = { 0x08, 0x49, 0x2A, 0x00, 0x00, 0x00, 0x2A, 0x49, 0x08 };     /* a flash */
    if (in_colour()) {
        fore(Black); fill(top, left, top + GADGET, left + GADGET);
        fore(blend(c[C_HILITE_LIGHT], c[C_HILITE_DARK], 11)); fill(top + 1, left + 1, top + GADGET - 1, left + GADGET - 1);
        fore(Black);
    }
    bar(rays, 9, top + 1, left + 1);
    fill(top + 5, left + 1, top + 6, left + 4);
    fill(top + 5, left + 7, top + 6, left + 10);
}

static void show_title(uint32_t w, Box t, int active, int kind, const Rgb c[NCOLOURS])
{
    const int boxes = (!is_dialog(kind) && m68k_r8(w + GO_AWAY)) || has_zoom(kind);
    const int colour = in_colour(), lit = active && colour, border = is_dialog(kind);
    const Rgb fill_colour = lit ? blend(c[C_TITLE_LIGHT], c[C_TITLE_DARK], 14) : c[C_TITLE];
    fore(fill_colour); fill(t.top, t.left, t.bottom, t.right);
    if (lit) {
        fore(c[C_TINGE_LIGHT]); fill(t.top, t.left, t.top + 1, t.right - 1); fill(t.top, t.left, t.bottom, t.left + 1);
        fore(blend(c[C_TINGE_LIGHT], c[C_TINGE_DARK], 11)); fill(t.bottom - 1, t.left, t.bottom, t.right); fill(t.top, t.right - 1, t.bottom, t.right);
    }
    const int close = active && !border && m68k_r8(w + GO_AWAY), zoom = active && has_zoom(kind);
    const int width = rd(w + TITLE_WIDTH), centred = t.left + (t.right - t.left - width) / 2 - (t.right - t.left < width && (t.right - t.left - width) & 1);
    const int first = t.left + (!border && m68k_r8(w + GO_AWAY) ? 32 : 2), last = t.right - (boxes ? 32 : 2);     /* where there is room for it */
    const int x = centred < first ? first : centred, end = x + width > last ? last : x + width;
    const uint32_t title = m68k_r32(w + TITLE);
    const int some = title && m68k_r32(title) && m68k_r8(m68k_r32(title));
    if (active) {
        const int in = border ? 2 : 1, stop = end + 6 - (zoom && end == last);
        fore(colour ? blend(c[C_HILITE_LIGHT], c[C_HILITE_DARK], 7) : Black);
        for (int y = t.top + 3; y < t.top + 15; y += 2) fill(y, t.left + in, y + 1, t.right - in);
        fore(fill_colour);
        if (some) fill(t.top + 3, x - 6 < t.left + 1 ? t.left + 1 : x - 6, t.top + 15, stop > t.right - 1 ? t.right - 1 : stop);
        if (close) { fill(t.top + 3, go_away_left(t) - 1, t.top + 15, go_away_left(t) + GADGET + 1); gadget(gadget_top(t), go_away_left(t), 0, 0, c); }
        if (zoom) { fore(fill_colour); fill(t.top + 3, zoom_left(t) - 1, t.top + 15, zoom_left(t) + GADGET + 1); gadget(gadget_top(t), zoom_left(t), 1, 0, c); }
    }
    if (!some) return;
    fore(active || !colour ? c[C_TEXT] : blend(c[C_HILITE_LIGHT], c[C_HILITE_DARK], 8));
    back(fill_colour);
    const uint32_t kept = new_rgn();
    copy(clip(), kept);
    if (end < x + width) {
        const uint32_t r = new_rgn();
        rect_rgn(r, t.top, x, t.bottom, end);
        sect(r, clip(), clip());
        dispose_rgn(r);
    }
    push16(x); push16(t.top + 13); mr_toolbox(0xA893);                          /* MoveTo */
    call1(0xA884, m68k_r32(title));                                             /* DrawString */
    call1(0xA879, kept);
    dispose_rgn(kept);
}

static void standard_draw(uint32_t w, int kind, int part)
{
    if (!visible(w)) return;
    Rgb c[NCOLOURS];
    window_colours(w, c);
    const Box b = content_box(w), t = title_box(b, kind);
    const int active = m68k_r8(w + HILITED) != 0, colour = in_colour();
    push16(0); mr_toolbox(0xA887);              /* the system font, plain */
    push16(0); mr_toolbox(0xA888);
    push16(1); mr_toolbox(0xA889);
    push16(0); mr_toolbox(0xA88A);
    mr_toolbox(0xA89E);                         /* PenNormal */
    if (part) {
        if (part == IN_GO_AWAY) gadget(gadget_top(t), go_away_left(t), 0, 1, c);
        else if (part == IN_ZOOM_IN || part == IN_ZOOM_OUT) gadget(gadget_top(t), zoom_left(t), 1, 1, c);
        fore(Black); back(White);
        return;
    }
    const Rgb edge = active || !colour ? c[C_FRAME] : blend(c[C_HILITE_LIGHT], c[C_HILITE_DARK], 5);
    fore(edge);
    if (is_dialog(kind)) {
        Box outer = larger(b, 8);
        if (has_title(kind)) outer.top -= 15;
        frame(outer);
        if (active && colour) {
            const Rgb high = c[C_DIALOG_LIGHT], middle = blend(c[C_HILITE_LIGHT], c[C_HILITE_DARK], 11), low = blend(c[C_DIALOG_LIGHT], c[C_DIALOG_DARK], 9);
            const Box ring = larger(b, 7);
            fore(low); frame(ring); frame(larger(b, 5));
            fore(high); fill(ring.top, ring.left, ring.bottom - 1, ring.left + 1); fill(ring.top, ring.left, ring.top + 1, ring.right - 1);
            fore(middle); frame((Box){ ring.top + 1, ring.left + 1, ring.bottom - 1, ring.right - 1 });
            fore(high); fill(b.bottom + 4, ring.left + 3, b.bottom + 5, b.right + 5); fill(ring.top + 3, b.right + 4, b.bottom + 5, b.right + 5);
            fore(edge); frame(larger(b, 4));
        }
        else {
            fore(c[C_CONTENT]); frame(larger(b, 7)); frame(larger(b, 6));
            fore(active || !colour ? c[C_FRAME] : blend(c[C_HILITE_LIGHT], c[C_HILITE_DARK], 7));
            frame(larger(b, 5)); frame(larger(b, 4));
        }
        fore(c[C_CONTENT]);
        for (int k = 1; k < 4; k++) frame(larger(b, k));
    }
    else {
        const int shadow = has_title(kind) ? 1 : (kind & 3) == 3 ? 2 : 0;
        Box outer = larger(b, 1);
        if (has_title(kind)) outer.top -= TITLE_BAR;
        frame(outer);
        if (has_title(kind)) fill(b.top - 1, b.left, b.top, b.right);
        if (shadow) {
            fore(c[C_FRAME]);
            fill(outer.bottom, outer.left + shadow, outer.bottom + shadow, outer.right + shadow);
            fill(outer.top + shadow, outer.right, outer.bottom + shadow, outer.right + shadow);
        }
    }
    if (has_title(kind)) show_title(w, t, active, kind, c);
    fore(Black); back(White);
}

static int standard_hit(uint32_t w, int kind, int v, int h)
{
    const Box b = content_box(w), t = title_box(b, kind);
    const int active = m68k_r8(w + HILITED) != 0;
    if (v >= b.top && v < b.bottom && h >= b.left && h < b.right) {
        if (active && !(kind & 7) && v >= b.bottom - 15 && h >= b.right - 15) return IN_GROW;
        return IN_CONTENT;
    }
    if (!inside(v, h, structure(w))) return NO_HIT;
    if (!has_title(kind) || v >= t.bottom + 1) return IN_CONTENT;
    if (active && !is_dialog(kind) && v > gadget_top(t) && v <= gadget_top(t) + GADGET) {
        if (m68k_r8(w + GO_AWAY) && h >= go_away_left(t) && h < go_away_left(t) + GADGET) return IN_GO_AWAY;
        if (has_zoom(kind) && h >= zoom_left(t) && h < zoom_left(t) + GADGET) return m68k_r8(w + SPARE) ? IN_ZOOM_OUT : IN_ZOOM_IN;
    }
    return IN_DRAG;
}

static void standard_grow(uint32_t w, int kind, uint32_t r)
{
    const Box b = { rd(r), rd(r + 2), rd(r + 4), rd(r + 6) };
    Box outer = larger(b, 1);
    (void)w;
    if (has_title(kind)) outer.top -= TITLE_BAR;
    frame(outer);
    if (has_title(kind)) fill(b.top - 1, b.left, b.top, b.right);
    fill(b.top, b.right - 15, b.bottom, b.right - 14);
    fill(b.bottom - 15, b.left, b.bottom - 14, b.right);
}

static void raised(int top, int left, int size, Rgb light, Rgb dark, Rgb inside)        /* a square with its edges lit */
{
    fore(dark); fill(top, left, top + size, left + size);
    fore(light); fill(top + 1, left + 1, top + 2, left + size); fill(top + 1, left + 1, top + size, left + 2);
    fore(inside); fill(top + 2, left + 2, top + size - 1, left + size - 1);
}

static void standard_grow_icon(uint32_t w)      /* whatever its kind */
{
    Rgb c[NCOLOURS];
    window_colours(w, c);
    const Box b = content_box(w);
    const int top = b.bottom - 15, left = b.right - 15;
    fore(c[C_FRAME]);
    fill(top, b.left, top + 1, b.right); fill(b.top, left, b.bottom, left + 1);
    const int active = m68k_r8(w + HILITED) != 0, colour = in_colour();
    fore(active && colour ? blend(c[C_TITLE_LIGHT], c[C_TITLE_DARK], 14) : c[C_CONTENT]);
    fill(top + 1, left + 1, b.bottom, b.right);
    if (active) {
        const Rgb grey = blend(c[C_HILITE_LIGHT], c[C_HILITE_DARK], 11), dark = colour ? blend(c[C_TINGE_LIGHT], c[C_TINGE_DARK], 0) : Black, light = colour ? c[C_TINGE_LIGHT] : White;
        raised(top + 4, left + 4, 9, light, dark, colour ? grey : White);
        raised(top + 3, left + 3, 6, light, dark, colour ? grey : White);
    }
    fore(Black);
}

static uint32_t define(uint32_t w, int message, uint32_t param)         /* calls its definition function */
{
    const uint32_t proc = m68k_r32(w + DEFINITION);
    const int kind = variation(w);
    if (mr_window_style(proc) == WDEF_OTHER) {
        const uint32_t sp = SP;
        push32(0); push16(kind); push32(w); push16(message); push32(param);
        mr_call(m68k_r32(proc));
        const uint32_t v = m68k_r32(SP);
        SP = sp;
        return v;
    }
    switch (message) {
    case DRAW: standard_draw(w, kind, (int)(param & 0xFFFF)); return 0;
    case HIT: return (uint32_t)standard_hit(w, kind, (int16_t)(param >> 16), (int16_t)param);
    case CALC: calculate(w, kind); return 0;
    case GROW: standard_grow(w, kind, param); return 0;
    case GROW_ICON: standard_grow_icon(w); return 0;
    case NEW:
        if (has_zoom(kind)) {
            const uint32_t h = mr_handle_new(16);
            m68k_w32(w + DATA, h);
            m68k_w8(w + SPARE, 1);
            if (h) {
                const uint32_t at = m68k_r32(h), s = screen_bounds();
                const Box b = content_box(w);
                wr(at, b.top); wr(at + 2, b.left); wr(at + 4, b.bottom); wr(at + 6, b.right);
                wr(at + 8, rd(s) + rd(MBAR_HEIGHT) + TITLE_BAR + 4); wr(at + 10, rd(s + 2) + 3); wr(at + 12, rd(s + 4) - 3); wr(at + 14, rd(s + 6) - 3);
            }
        }
        return 0;
    case DISPOSE:
        if (m68k_r32(w + DATA)) { mr_handle_dispose(m68k_r32(w + DATA)); m68k_w32(w + DATA, 0); }
        return 0;
    }
    return 0;
}

/* ---- what shows of what ---- */
static void clip_above(uint32_t w)
{
    sect(clip(), m68k_r32(GRAY_RGN), clip());
    for (uint32_t o = m68k_r32(WINDOW_LIST); o && o != w; o = next(o)) if (visible(o)) cut(clip(), structure(o), clip());
}

static void calc_vis(uint32_t w)
{
    if (!w || !visible(w)) return;
    sect(m68k_r32(GRAY_RGN), content(w), vis(w));
    for (uint32_t o = m68k_r32(WINDOW_LIST); o && o != w; o = next(o)) if (visible(o)) cut(vis(w), structure(o), vis(w));
    offset(vis(w), rd(bounds(w) + 2), rd(bounds(w)));
}

static void calc_vis_behind(uint32_t w, uint32_t clobbered)
{
    if (!w) return;
    const uint32_t left = new_rgn(), part = new_rgn();
    copy(clobbered, left);
    calc_vis(w);
    while ((w = next(w))) {
        if (!visible(w)) continue;
        sect(left, structure(w), part);
        if (empty(part)) continue;
        calc_vis(w);
        cut(left, structure(w), left);
        if (empty(left)) break;
    }
    dispose_rgn(left); dispose_rgn(part);
}

static void draw_window(uint32_t w)             /* its frame, as far as it shows */
{
    call1(0xA879, structure(w));
    clip_above(w);
    define(w, DRAW, 0);
}

static int paint_one(uint32_t w, uint32_t clobbered)           /* whether it drew a window */
{
    const uint32_t port = the_port();
    int drew = 0;
    set_port(wmgr());
    if (w) {
        call1(0xA879, structure(w));
        clip_above(w);
        sect(clip(), clobbered, clip());
        if (!empty(clip())) {
            drew = 1;
            define(w, DRAW, 0);
            const uint32_t part = new_rgn();
            sect(clip(), content(w), part);
            if (!empty(part)) {
                if (m68k_r16(SAVE_UPDATE)) join(part, update(w), update(w));
                if (m68k_r16(PAINT_WHITE)) {
                    Rgb c[NCOLOURS];
                    window_colours(w, c);
                    back(c[C_CONTENT]);
                    call1(0xA8D4, part);                                        /* EraseRgn */
                    back(White);
                }
            }
            dispose_rgn(part);
        }
    }
    else {
        const uint32_t s = screen_bounds();
        push16(rd(s + 6)); push16(rd(s + 4)); push16(rd(s + 2)); push16(rd(s));
        call1(0xA87B, SP);                                                      /* ClipRect */
        SP += 8;
        clip_above(0);
        sect(clip(), clobbered, clip());
        if (!empty(clip())) {
            const uint32_t hook = m68k_r32(DESK_HOOK);
            if (hook) { M.d[0] = 0; mr_call(hook); }
            else if (m68k_r8(DESK_FLAGS) & 0x80 && screen_depth() > 2 && m68k_r32(DESK_CPAT)) call2(0xAA12, clobbered, m68k_r32(DESK_CPAT));    /* FillCRgn */
            else call2(0xA8D6, clobbered, DESK_PATTERN);                        /* FillRgn */
        }
    }
    set_port(port);
    return drew;
}

static void paint_behind(uint32_t w, uint32_t clobbered)
{
    const uint32_t left = new_rgn(), part = new_rgn();
    copy(clobbered, left);
    wr(PAINT_WHITE, -1); wr(SAVE_UPDATE, -1);
    for (; w; w = next(w)) {
        if (!visible(w)) continue;
        sect(left, structure(w), part);
        if (empty(part)) continue;
        paint_one(w, left);
        cut(left, structure(w), left);
        if (empty(left)) break;
    }
    if (!empty(left)) paint_one(0, left);
    dispose_rgn(left); dispose_rgn(part);
}

static void save_old(uint32_t w)
{
    const uint32_t s = new_rgn(), c = new_rgn();
    m68k_w32(OLD_STRUCTURE, s); m68k_w32(OLD_CONTENT, c);
    copy(structure(w), s); copy(content(w), c);
}

static void draw_new(uint32_t w, int updates)
{
    const uint32_t a = new_rgn(), b = new_rgn(), s = m68k_r32(OLD_STRUCTURE), c = m68k_r32(OLD_CONTENT), port = the_port();
    xor(structure(w), s, a);
    xor(content(w), c, b);
    join(a, b, b);
    set_port(wmgr());
    draw_window(w);
    wr(PAINT_WHITE, -1); wr(SAVE_UPDATE, updates ? -1 : 0);
    paint_one(w, b);
    cut(b, structure(w), a);
    paint_behind(next(w), a);
    calc_vis_behind(w, b);
    dispose_rgn(a); dispose_rgn(b); dispose_rgn(s); dispose_rgn(c);
    set_port(port);
}

/* ---- order, showing and hiding ---- */
static void highlight(uint32_t w, int on)
{
    if (!w || (m68k_r8(w + HILITED) != 0) == on) return;
    m68k_w8(w + HILITED, on ? 0xFF : 0);
    if (!visible(w)) return;
    const uint32_t port = the_port();
    set_port(wmgr());
    draw_window(w);
    set_port(port);
}

/* For the next events. The first window to lose its place has to be told, not those in between. */
static void activate(uint32_t w, uint32_t old)
{
    if (!m68k_r32(CUR_DEACTIVE)) m68k_w32(CUR_DEACTIVE, old);
    m68k_w32(CUR_ACTIVATE, w);
}

static void to_front(uint32_t w)
{
    uint32_t o = m68k_r32(WINDOW_LIST);
    if (o == w || !w) return;
    while (o && next(o) != w) o = next(o);
    if (!o) return;
    const uint32_t covered = new_rgn();
    if (visible(w)) {
        copy(vis(w), covered);
        offset(covered, -rd(bounds(w) + 2), -rd(bounds(w)));
        cut(structure(w), covered, covered);
    }
    m68k_w32(o + NEXT, next(w));
    m68k_w32(w + NEXT, m68k_r32(WINDOW_LIST));
    m68k_w32(WINDOW_LIST, w);
    if (visible(w)) {
        mr_front_changed();
        wr(PAINT_WHITE, -1); wr(SAVE_UPDATE, -1);
        paint_one(w, covered);
        calc_vis_behind(w, structure(w));
    }
    dispose_rgn(covered);
}

static void select_window(uint32_t w)
{
    const uint32_t old = front();
    if (!w) return;
    if (old != w) {
        highlight(old, 0);
        activate(w, old);
    }
    to_front(w);
    highlight(w, 1);
}

static void show_hide(uint32_t w, int show)
{
    if (!w || visible(w) == show) return;
    const uint32_t port = the_port();
    if (show) {
        m68k_w8(w + VISIBLE, 0xFF);
        mr_front_changed();
        set_port(wmgr());
        define(w, CALC, 0);
        set_port(port);
        wr(PAINT_WHITE, -1); wr(SAVE_UPDATE, -1);
        paint_one(w, structure(w));
        calc_vis_behind(w, structure(w));
        return;
    }
    m68k_w8(w + VISIBLE, 0);
    mr_front_changed();
    call1(0xA8DD, vis(w));
    paint_behind(next(w), structure(w));
    calc_vis_behind(next(w), structure(w));
    call1(0xA8DD, structure(w)); call1(0xA8DD, content(w));
}

static void hide_window(uint32_t w)
{
    if (!w || !visible(w)) return;
    const uint32_t was = front();
    show_hide(w, 0);
    if (w != was) return;
    const uint32_t other = first_visible(next(w));
    highlight(w, 0);
    if (other) {
        to_front(other);
        highlight(other, 1);
    }
    activate(other, w);
}

static void show_window(uint32_t w)
{
    if (!w || visible(w)) return;
    uint32_t old = front();
    show_hide(w, 1);
    if (front() != w) return;
    highlight(old, 0);
    highlight(w, 1);
    activate(w, old);
}

static void send_behind(uint32_t w, uint32_t behind)
{
    if (!w || w == behind) return;
    const uint32_t old = front();
    if (old == w) select_window(first_visible(next(w)));
    uint32_t link = WINDOW_LIST;
    while (m68k_r32(link) && m68k_r32(link) != w) link = m68k_r32(link) + NEXT;
    if (!m68k_r32(link)) return;
    const uint32_t after = next(w);
    m68k_w32(link, after);
    if (behind) link = behind + NEXT;
    else for (link = WINDOW_LIST; m68k_r32(link);) link = m68k_r32(link) + NEXT;
    m68k_w32(w + NEXT, m68k_r32(link));
    m68k_w32(link, w);
    if (!visible(w)) return;
    paint_behind(after, structure(w));
    calc_vis_behind(after, structure(w));
    calc_vis(w);
}

/* ---- making and closing ---- */
static void set_title(uint32_t w, uint32_t text)
{
    const uint32_t h = m68k_r32(w + TITLE), n = text ? m68k_r8(text) + 1 : 1, port = the_port();
    uint8_t s[256] = { 0 };
    for (uint32_t i = 0; text && i < n; i++) s[i] = (uint8_t)m68k_r8(text + i);
    if (!h || !mr_handle_resize(h, n)) return;
    const uint32_t at = m68k_r32(h);
    for (uint32_t i = 0; i < n; i++) m68k_w8(at + i, s[i]);
    set_port(wmgr());
    push16(0); mr_toolbox(0xA887);
    push16(0); mr_toolbox(0xA888);
    push16(0); mr_toolbox(0xA88A);
    push16(0); call1(0xA88C, at);
    wr(w + TITLE_WIDTH, rd(SP));
    SP += 2;
    set_port(port);
}

static uint32_t new_window(uint32_t at, const Box r, uint32_t title, int show, int proc, uint32_t behind, int go_away, uint32_t ref_con, int colour)
{
    const uint32_t port = the_port();
    uint32_t def = mr_resource(T_WDEF, proc >> 4);
    if (!def) def = mr_resource(T_WDEF, 0);
    if (!at && !(at = mr_pointer_new(RECORD))) return 0;
    const uint32_t w = at;
    for (uint32_t i = 0; i < RECORD; i += 2) m68k_w16(w + i, 0);
    call1(colour ? 0xAA00 : 0xA86F, w);
    const uint32_t o = bounds(w);
    for (uint32_t i = 0; i < 8; i += 2) wr(o + i, rd(o + i) - (i & 2 ? r.left : r.top));
    wr(w + PORT_RECT, 0); wr(w + PORT_RECT + 2, 0); wr(w + PORT_RECT + 4, r.bottom - r.top); wr(w + PORT_RECT + 6, r.right - r.left);
    push16(1); mr_toolbox(0xA887);              /* the application font */
    wr(w + KIND, 8);
    m68k_w8(w + GO_AWAY, go_away && (proc & 15) != 5 ? 1 : 0);
    m68k_w32(w + STRUCTURE, new_rgn()); m68k_w32(w + CONTENT, new_rgn()); m68k_w32(w + UPDATE, new_rgn());
    m68k_w32(w + DEFINITION, def);
    m68k_w32(w + REF_CON, ref_con);
    m68k_w32(w + TITLE, mr_handle_new(1));
    const uint32_t more = mr_handle_new(AUX_SIZE), shared = aux(0);
    if (more) {
        const uint32_t a = m68k_r32(more);
        for (uint32_t i = 0; i < AUX_SIZE; i += 4) m68k_w32(a + i, 0);
        m68k_w32(a + AUX_NEXT, m68k_r32(AUX_LIST));
        m68k_w32(a + AUX_OWNER, w);
        m68k_w32(a + AUX_TABLE, shared ? m68k_r32(m68k_r32(shared) + AUX_TABLE) : mr_resource(T_WCTB, 0));
        m68k_w32(a + AUX_FLAGS, ((uint32_t)proc & 15) << 24);
        m68k_w32(AUX_LIST, more);
    }
    set_title(w, title);
    uint32_t old = front(), link = WINDOW_LIST;
    if (!behind) while (m68k_r32(link)) link = m68k_r32(link) + NEXT;
    else if (behind != 0xFFFFFFFF) link = behind + NEXT;
    m68k_w32(w + NEXT, m68k_r32(link));
    m68k_w32(link, w);
    call1(0xA8DD, vis(w));
    set_port(wmgr());
    define(w, NEW, 0);
    if (show) define(w, CALC, 0);
    set_port(port);
    if (show) {
        m68k_w8(w + VISIBLE, 1);
        const int first = front() == w;
        m68k_w8(w + HILITED, first ? 1 : 0);
        mr_front_changed();
        wr(PAINT_WHITE, -1); wr(SAVE_UPDATE, -1);
        paint_one(w, structure(w));
        calc_vis_behind(w, structure(w));
        if (first) {
            highlight(old, 0);
            activate(w, old);
        }
    }
    return w;
}

static void close_window(uint32_t w)
{
    uint32_t port = the_port(), link = WINDOW_LIST;
    call1(0xA956, w);                           /* KillControls */
    const int was_front = front() == w;
    if (visible(w)) show_hide(w, 0);
    while (m68k_r32(link) && m68k_r32(link) != w) link = m68k_r32(link) + NEXT;
    if (m68k_r32(link)) m68k_w32(link, next(w));
    mr_window_closed(w);
    mr_front_changed();
    if (was_front) {
        const uint32_t now = first_visible(next(w));
        highlight(now, 1);
        m68k_w32(CUR_ACTIVATE, now);
    }
    if (m68k_r32(CUR_ACTIVATE) == w) m68k_w32(CUR_ACTIVATE, 0);
    if (m68k_r32(CUR_DEACTIVE) == w) m68k_w32(CUR_DEACTIVE, 0);
    define(w, DISPOSE, 0);
    dispose_rgn(structure(w)); dispose_rgn(content(w)); dispose_rgn(update(w));
    if (m68k_r32(w + TITLE)) mr_handle_dispose(m68k_r32(w + TITLE));
    if (m68k_r32(w + PICTURE)) call1(0xA8F5, m68k_r32(w + PICTURE));            /* KillPicture */
    for (link = AUX_LIST; m68k_r32(link); link = m68k_r32(m68k_r32(link)) + AUX_NEXT) {
        const uint32_t h = m68k_r32(link);
        if (m68k_r32(m68k_r32(h) + AUX_OWNER) != w) continue;
        m68k_w32(link, m68k_r32(m68k_r32(h) + AUX_NEXT));
        mr_handle_dispose(h);
        break;
    }
    call1(m68k_r16(w + PORT_VERSION) & 0x8000 ? 0xA87D : 0xA87D, w);            /* ClosePort */
    set_port(port == w ? m68k_r32(WMGR_PORT) : port);
}

/* ---- moving and sizing ---- */
static void move_window(uint32_t w, int h, int v, int select)
{
    const uint32_t port = the_port(), o = bounds(w);
    h += rd(o + 2) - rd(w + PORT_RECT + 2);
    v += rd(o) - rd(w + PORT_RECT);
    if (h || v) {
        uint32_t shown = 0, was = 0;
        Box from = { 0 };
        if (visible(w)) {
            shown = new_rgn(); was = new_rgn();
            set_port(wmgr());
            call1(0xA879, structure(w));
            clip_above(w);
            copy(clip(), shown);
            copy(shown, was);
            const uint32_t at = m68k_r32(structure(w));
            from = (Box){ rd(at + 2), rd(at + 4), rd(at + 6), rd(at + 8) };
        }
        offset(structure(w), h, v); offset(content(w), h, v); offset(update(w), h, v);
        for (uint32_t i = 0; i < 8; i += 2) wr(o + i, rd(o + i) - (i & 2 ? h : v));
        if (shown) {
            call1(0xA879, structure(w));
            clip_above(w);
            const uint32_t stays = new_rgn(), bare = new_rgn();
            copy(shown, stays);
            offset(stays, h, v);
            sect(stays, clip(), stays);                                         /* goes along */
            const uint32_t s = screen_bounds();                                 /* there is nothing beyond */
            if (from.top < rd(s)) from.top = rd(s);
            if (from.left < rd(s + 2)) from.left = rd(s + 2);
            if (from.bottom > rd(s + 4)) from.bottom = rd(s + 4);
            if (from.right > rd(s + 6)) from.right = rd(s + 6);
            push16(from.right + h); push16(from.bottom + v); push16(from.left + h); push16(from.top + v);
            const uint32_t to = SP;
            push16(from.right); push16(from.bottom); push16(from.left); push16(from.top);
            const uint32_t source = SP, bits = wmgr() + PORT_BITS;
            push32(bits); push32(bits); push32(source); push32(to); push16(0); push32(stays);
            mr_toolbox(0xA8EC);
            SP += 16;
            copy(clip(), bare);
            cut(bare, stays, bare);
            wr(PAINT_WHITE, -1); wr(SAVE_UPDATE, -1);
            if (!empty(bare)) paint_one(w, bare);
            cut(was, structure(w), was);
            paint_behind(next(w), was);
            join(was, structure(w), was);
            calc_vis_behind(w, was);
            dispose_rgn(stays); dispose_rgn(bare); dispose_rgn(shown);
            dispose_rgn(was);
            set_port(port);
        }
    }
    if (select) select_window(w);
}

static void size_window(uint32_t w, int width, int height, int updates)
{
    if (!width && !height) return;
    const uint32_t r = w + PORT_RECT, port = the_port();
    if (visible(w)) save_old(w);
    wr(r + 4, rd(r) + height);
    wr(r + 6, rd(r + 2) + width);
    if (!visible(w)) return;                    /* its regions are made when it is shown */
    set_port(wmgr());
    define(w, CALC, 0);
    draw_new(w, updates);
    set_port(port);
}

static void zoom_window(uint32_t w, int part, int select)
{
    const uint32_t h = m68k_r32(w + DATA), at = h ? m68k_r32(h) : 0, port = the_port();
    if (!at || (part != IN_ZOOM_IN + 2 && part != IN_ZOOM_OUT + 2)) return;
    const uint32_t state = at + (part == IN_ZOOM_OUT + 2 ? 8 : 0);
    const Box to = { rd(state), rd(state + 2), rd(state + 4), rd(state + 6) };
    const int show = visible(w);
    if (select) select_window(w);
    if (show) save_old(w);
    const uint32_t o = bounds(w), r = w + PORT_RECT;
    const int dv = -to.top - rd(o), dh = -to.left - rd(o + 2);
    for (uint32_t i = 0; i < 8; i += 2) wr(o + i, rd(o + i) + (i & 2 ? dh : dv));
    wr(r, 0); wr(r + 2, 0); wr(r + 4, to.bottom - to.top); wr(r + 6, to.right - to.left);
    if (show) {
        set_port(wmgr());
        define(w, CALC, 0);
        const uint32_t s = m68k_r32(OLD_STRUCTURE), c = m68k_r32(OLD_CONTENT), all = new_rgn();
        join(s, structure(w), all);
        wr(PAINT_WHITE, -1); wr(SAVE_UPDATE, -1);
        paint_one(w, structure(w));
        cut(all, structure(w), s);
        paint_behind(next(w), s);
        calc_vis_behind(w, all);
        dispose_rgn(s); dispose_rgn(c); dispose_rgn(all);
    }
    rect_rgn(update(w), to.top, to.left, to.bottom, to.right);
    set_port(port);
}

/* ---- updating ---- */
static void change_update(uint32_t region, int add)             /* in the port's coordinates */
{
    const uint32_t w = the_port(), r = new_rgn(), o = bounds(w);
    copy(region, r);
    offset(r, -rd(o + 2), -rd(o));
    if (add) join(r, update(w), update(w)); else cut(update(w), r, update(w));
    dispose_rgn(r);
}
static void change_update_rect(uint32_t rect, int add)
{
    const uint32_t r = new_rgn();
    rect_rgn(r, rd(rect), rd(rect + 2), rd(rect + 4), rd(rect + 6));
    change_update(r, add);
    dispose_rgn(r);
}

static void begin_update(uint32_t w)
{
    if (!m68k_r32(SAVE_VIS)) m68k_w32(SAVE_VIS, new_rgn());
    const int dh = rd(bounds(w) + 2), dv = rd(bounds(w));
    offset(vis(w), -dh, -dv);
    copy(vis(w), m68k_r32(SAVE_VIS));
    sect(update(w), vis(w), vis(w));
    offset(vis(w), dh, dv);
    call1(0xA8DD, update(w));
}

static int check_update(uint32_t event)
{
    for (uint32_t w = m68k_r32(WINDOW_LIST); w; w = next(w)) {
        if (!visible(w) || empty(update(w))) continue;
        if (!m68k_r32(w + PICTURE)) {
            wr(event, 6);
            m68k_w32(event + 2, w);
            return 1;
        }
        const uint32_t port = the_port();
        set_port(w);
        call1(0xA922, w);
        call2(0xA8F6, m68k_r32(w + PICTURE), w + PORT_RECT);
        call1(0xA923, w);
        set_port(port);
    }
    return 0;
}

/* ---- the mouse ---- */
static void mouse(int *v, int *h)               /* in the port's coordinates */
{
    push32(0);
    call1(0xA972, SP);
    *v = rd(SP); *h = rd(SP + 2);
    SP += 4;
}
static void hook(uint32_t proc)
{
    if (!proc) return;
    const M68K saved = M;
    M.d[0] = 0;
    mr_call(proc);
    M = saved;
}

static int find_window(int v, int h, uint32_t out)
{
    m68k_w32(out, 0);
    if (v < rd(MBAR_HEIGHT) && h >= rd(screen_bounds() + 2) && h < rd(screen_bounds() + 6)) return 1;
    for (uint32_t w = m68k_r32(WINDOW_LIST); w; w = next(w)) {
        if (!visible(w) || !inside(v, h, structure(w))) continue;
        m68k_w32(out, w);
        if (rd(w + KIND) < 0) return 2;
        const uint32_t part = define(w, HIT, (uint32_t)v << 16 | ((uint32_t)h & 0xFFFF));
        return part ? (int)part + 2 : 0;
    }
    return 0;
}

static int track_box(uint32_t w, int v, int h, int part)
{
    const uint32_t port = the_port();
    int in = (int)define(w, HIT, (uint32_t)v << 16 | ((uint32_t)h & 0xFFFF)) == part;
    set_port(wmgr());
    call1(0xA879, structure(w));
    clip_above(w);
    if (in) define(w, DRAW, (uint32_t)part);
    for (;;) {
        mouse(&v, &h);
        if (!asks(0xA977)) break;               /* WaitMouseUp: where it is let go does not count */
        hook(m68k_r32(DRAG_HOOK));
        const int now = (int)define(w, HIT, (uint32_t)v << 16 | ((uint32_t)h & 0xFFFF)) == part;
        if (now != in) { define(w, DRAW, now ? (uint32_t)part : 0); in = now; }
    }
    if (in) define(w, DRAW, 0);
    set_port(port);
    return in;
}

static void pin(const Box *r, int *v, int *h)
{
    if (*h < r->left) *h = r->left; else if (*h >= r->right) *h = r->right - 1;
    if (*v < r->top) *v = r->top; else if (*v >= r->bottom) *v = r->bottom - 1;
}
static Box box_at(uint32_t r) { const Box b = { rd(r), rd(r + 2), rd(r + 4), rd(r + 6) }; return b; }
static int within(const Box *r, int v, int h) { return v >= r->top && v < r->bottom && h >= r->left && h < r->right; }

/* Drags an outline of the region, in DragPattern; the region becomes the outline and goes
 * along. Returns how far it went, 0x80008000 if away. */
static uint32_t drag_region(uint32_t region, int v, int h, const Box limit, const Box slop, int axis, uint32_t action)
{
    const int v0 = v, h0 = h;
    int shown = 0, lv = v, lh = h;              /* where the outline is */
    const uint32_t inner = new_rgn(), edge = region;
    SP -= 18;
    const uint32_t pen = SP;
    call1(0xA898, pen);                                                         /* GetPenState */
    copy(region, inner);
    push32(inner); push16(1); push16(1); mr_toolbox(0xA8E1);                    /* InsetRgn */
    cut(region, inner, region);
    dispose_rgn(inner);
    call1(0xA89D, DRAG_PATTERN);                                                /* PenPat */
    push16(10); mr_toolbox(0xA89C);                                             /* PenMode(patXor) */
    for (;;) {
        int nv, nh;
        mouse(&nv, &nh);
        const int on = within(&slop, nv, nh);
        pin(&limit, &nv, &nh);
        if (axis == 1) nv = v0;
        if (axis == 2) nh = h0;
        if (on != shown || (on && (nv != lv || nh != lh))) {
            if (shown) call1(0xA8D3, edge);                                     /* PaintRgn */
            offset(edge, nh - lh, nv - lv);
            lv = nv; lh = nh;
            if (on) call1(0xA8D3, edge);
            shown = on;
        }
        hook(action);
        hook(m68k_r32(DRAG_HOOK));
        if (!asks(0xA973)) break;                                               /* StillDown */
    }
    if (shown) call1(0xA8D3, edge);
    call1(0xA899, pen);
    SP += 18;
    return shown ? (uint32_t)(lv - v0) << 16 | ((uint32_t)(lh - h0) & 0xFFFF) : 0x80008000u;
}

static void grey_pattern(void) { m68k_w32(DRAG_PATTERN, 0xAA55AA55); m68k_w32(DRAG_PATTERN + 4, 0xAA55AA55); }

static int command_key(void) { return m68k_r8(0x17A) >> 7 & 1; }                /* KeyMap, key 0x37 */

static void drag_window(uint32_t w, int v, int h, Box limit)
{
    const uint32_t port = the_port(), region = new_rgn();
    const int behind = command_key();
    if (!asks(0xA977)) { dispose_rgn(region); if (!behind) select_window(w); return; }
    if (limit.top < rd(MBAR_HEIGHT) + 4) limit.top = rd(MBAR_HEIGHT) + 4;
    set_port(wmgr());
    call1(0xA879, m68k_r32(GRAY_RGN));
    if (behind) clip_above(w);
    copy(structure(w), region);
    grey_pattern();
    const uint32_t d = drag_region(region, v, h, limit, limit, 0, 0);
    set_port(port);
    dispose_rgn(region);
    if (d == 0x80008000u) return;
    const Box c = content_box(w);
    move_window(w, c.left + (int16_t)d, c.top + (int16_t)(d >> 16), !behind);
}

static uint32_t grow_window(uint32_t w, int v0, int h0, const Box size)
{
    const uint32_t port = the_port();
    const Box c = content_box(w);
    int v = v0, h = h0, height = c.bottom - c.top, width = c.right - c.left;
    const int height0 = height, width0 = width;
    set_port(wmgr());
    call1(0xA879, m68k_r32(GRAY_RGN));
    clip_above(w);
    grey_pattern();
    call1(0xA89D, DRAG_PATTERN);
    push16(10); mr_toolbox(0xA89C);
    SP -= 8;
    const uint32_t r = SP;
    int drawn = 0;
    do {
        mouse(&v, &h);
        int nh = height0 + v - v0, nw = width0 + h - h0;
        nh = nh < size.top ? size.top : nh >= size.bottom ? size.bottom - 1 : nh;
        nw = nw < size.left ? size.left : nw >= size.right ? size.right - 1 : nw;
        if (!drawn || nh != height || nw != width) {
            if (drawn) define(w, GROW, r);
            height = nh; width = nw;
            wr(r, c.top); wr(r + 2, c.left); wr(r + 4, c.top + height); wr(r + 6, c.left + width);
            define(w, GROW, r);
            drawn = 1;
        }
        hook(m68k_r32(DRAG_HOOK));
    } while (asks(0xA977));
    define(w, GROW, r);
    SP += 8;
    mr_toolbox(0xA89E);                                                         /* PenNormal */
    set_port(port);
    return height == height0 && width == width0 ? 0 : (uint32_t)height << 16 | ((uint32_t)width & 0xFFFF);
}

static void draw_grow_icon(uint32_t w)
{
    if (!visible(w)) return;
    const uint32_t port = the_port();
    set_port(wmgr());
    const uint32_t r = new_rgn();
    sect(vis(w), m68k_r32(w + CLIP_RGN), r);
    offset(r, -rd(bounds(w) + 2), -rd(bounds(w)));
    call1(0xA879, r);
    dispose_rgn(r);
    define(w, GROW_ICON, 0);
    set_port(port);
}

static void set_colours(uint32_t w, uint32_t table)
{
    uint32_t h = aux(w);
    if (!h) return;
    if (w && m68k_r32(m68k_r32(h) + AUX_OWNER) != w) {
        if (!(h = mr_handle_new(AUX_SIZE))) return;
        const uint32_t a = m68k_r32(h);
        for (uint32_t i = 0; i < AUX_SIZE; i += 4) m68k_w32(a + i, 0);
        m68k_w32(a + AUX_NEXT, m68k_r32(AUX_LIST));
        m68k_w32(a + AUX_OWNER, w);
        m68k_w32(AUX_LIST, h);
    }
    m68k_w32(m68k_r32(h) + AUX_TABLE, table);
    if (!w) return;
    const uint32_t port = the_port();
    Rgb c[NCOLOURS];
    window_colours(w, c);
    if (m68k_r16(w + PORT_VERSION) & 0x8000) { set_port(w); back(c[C_CONTENT]); }
    if (visible(w)) { set_port(wmgr()); wr(PAINT_WHITE, -1); wr(SAVE_UPDATE, -1); paint_one(w, structure(w)); }
    set_port(port);
}

/* ---- calls ---- */
static uint32_t from_template(int id, uint32_t storage, uint32_t behind, int colour)
{
    const uint32_t h = mr_resource(T_WIND, id), at = h ? m68k_r32(h) : 0;
    if (!at) return 0;
    uint8_t title[256];
    const uint32_t n = m68k_r8(at + 18);
    for (uint32_t i = 0; i <= n; i++) title[i] = (uint8_t)m68k_r8(at + 18 + i);
    const Box r = box_at(at);
    const int show = rd(at + 10) != 0, go_away = rd(at + 12) != 0, proc = rd(at + 8);
    const uint32_t ref_con = m68k_r32(at + 14);
    SP -= 256;
    const uint32_t text = SP;
    for (uint32_t i = 0; i <= n; i++) m68k_w8(text + i, title[i]);
    const uint32_t w = new_window(storage, r, text, show, proc, behind, go_away, ref_con, colour);
    SP += 256;
    if (!w || !colour) return w;
    const uint32_t table = mr_resource(T_WCTB, id);
    if (table) set_colours(w, table);
    push32(0); push16(id); mr_toolbox(0xAA92);                                  /* GetNewPalette */
    const uint32_t palette = pop32();
    if (palette) { push32(w); push32(palette); push16(-1); mr_toolbox(0xAA95); }        /* NSetPalette, for all updates */
    return w;
}

static int window_trap(uint16_t word)
{
    switch (word) {
    case 0xA904: draw_grow_icon(pop32()); return 1;
    case 0xA905: case 0xA926: {                                 /* DragGrayRgn, DragTheRgn */
        const uint32_t action = pop32();
        const int axis = pops();
        const uint32_t slop = pop32(), limit = pop32(), start = pop32(), region = pop32();
        if (word == 0xA905) grey_pattern();
        m68k_w32(SP, drag_region(region, (int16_t)(start >> 16), (int16_t)start, box_at(limit), box_at(slop), axis, action));
        return 1;
    }
    case 0xA908: { const int show = (int)pop16() >> 8; show_hide(pop32(), show != 0); return 1; }
    case 0xA909: calc_vis(pop32()); return 1;
    case 0xA90A: { const uint32_t r = pop32(), w = pop32(); calc_vis_behind(w, r); return 1; }
    case 0xA90B: clip_above(pop32()); return 1;
    case 0xA90C: { const uint32_t r = pop32(), w = pop32(); if (paint_one(w, r)) set_port(m68k_r32(WMGR_PORT)); else if (!w) set_port(wmgr()); return 1; }
    case 0xA90D: { const uint32_t r = pop32(), w = pop32(); paint_behind(w, r); set_port(m68k_r32(WMGR_PORT)); return 1; }
    case 0xA90E: save_old(pop32()); return 1;
    case 0xA90F: { const int updates = (int)pop16() >> 8; draw_new(pop32(), updates != 0); return 1; }
    case 0xA910: m68k_w32(pop32(), m68k_r32(WMGR_PORT)); return 1;
    case 0xAA48: m68k_w32(pop32(), wmgr()); return 1;
    case 0xA911: { const uint32_t e = pop32(); result(check_update(e)); return 1; }
    case 0xA913: case 0xAA45: {
        const uint32_t ref_con = pop32();
        const int go_away = (int)pop16() >> 8;
        const uint32_t behind = pop32();
        const int proc = pops(), show = (int)pop16() >> 8;
        const uint32_t title = pop32(), r = pop32(), storage = pop32();
        m68k_w32(SP, new_window(storage, box_at(r), title, show, proc, behind, go_away, ref_con, word == 0xAA45));
        return 1;
    }
    case 0xA9BD: case 0xAA46: {
        const uint32_t behind = pop32(), storage = pop32();
        const int id = pops();
        m68k_w32(SP, from_template(id, storage, behind, word == 0xAA46));
        return 1;
    }
    case 0xA914: { const uint32_t w = pop32(); close_window(w); mr_pointer_dispose(w); return 1; }
    case 0xA92D: close_window(pop32()); return 1;
    case 0xA915: show_window(pop32()); return 1;
    case 0xA916: hide_window(pop32()); return 1;
    case 0xA917: { const uint32_t w = pop32(); m68k_w32(SP, m68k_r32(w + REF_CON)); return 1; }
    case 0xA918: { const uint32_t v = pop32(); m68k_w32(pop32() + REF_CON, v); return 1; }
    case 0xA919: {
        const uint32_t to = pop32(), h = m68k_r32(pop32() + TITLE), at = h ? m68k_r32(h) : 0, n = at ? m68k_r8(at) : 0;
        for (uint32_t i = 1; i <= n; i++) m68k_w8(to + i, m68k_r8(at + i));
        m68k_w8(to, n);
        return 1;
    }
    case 0xA91A: {
        const uint32_t text = pop32(), w = pop32(), port = the_port();
        set_title(w, text);
        if (visible(w)) { set_port(wmgr()); draw_window(w); set_port(port); }
        return 1;
    }
    case 0xA91B: { const int select = (int)pop16() >> 8, v = pops(), h = pops(); move_window(pop32(), h, v, select); return 1; }
    case 0xA91C: { const int on = (int)pop16() >> 8; highlight(pop32(), on != 0); return 1; }
    case 0xA91D: { const int updates = (int)pop16() >> 8, height = pops(), width = pops(); size_window(pop32(), width, height, updates); return 1; }
    case 0xA91E: { const int v = pops(), h = pops(); const uint32_t w = pop32(); result(track_box(w, v, h, IN_GO_AWAY)); return 1; }
    case 0xA83B: { const int part = pops(), v = pops(), h = pops(); const uint32_t w = pop32(); result(track_box(w, v, h, part - 2)); return 1; }
    case 0xA83A: { const int select = (int)pop16() >> 8, part = pops(); zoom_window(pop32(), part, select); return 1; }
    case 0xA91F: select_window(pop32()); return 1;
    case 0xA920: to_front(pop32()); return 1;
    case 0xA921: { const uint32_t behind = pop32(); send_behind(pop32(), behind); return 1; }
    case 0xA922: begin_update(pop32()); return 1;
    case 0xA923: {                                              /* EndUpdate */
        const uint32_t w = pop32();
        copy(m68k_r32(SAVE_VIS), vis(w));
        offset(vis(w), rd(bounds(w) + 2), rd(bounds(w)));
        return 1;
    }
    case 0xA924: m68k_w32(SP, front()); return 1;
    case 0xA925: { const uint32_t limit = pop32(); const int v = pops(), h = pops(); drag_window(pop32(), v, h, box_at(limit)); return 1; }
    case 0xA927: change_update(pop32(), 1); return 1;
    case 0xA928: change_update_rect(pop32(), 1); return 1;
    case 0xA929: change_update(pop32(), 0); return 1;
    case 0xA92A: change_update_rect(pop32(), 0); return 1;
    case 0xA92B: {
        const uint32_t size = pop32();
        const int v = pops(), h = pops();
        const uint32_t w = pop32();
        m68k_w32(SP, grow_window(w, v, h, box_at(size)));
        return 1;
    }
    case 0xA92C: { const uint32_t out = pop32(); const int v = pops(), h = pops(); wr(SP, find_window(v, h, out)); return 1; }
    case 0xA92E: { const uint32_t p = pop32(); m68k_w32(pop32() + PICTURE, p); return 1; }
    case 0xA92F: { const uint32_t w = pop32(); m68k_w32(SP, m68k_r32(w + PICTURE)); return 1; }
    case 0xA80A: wr(SP + 4, variation(m68k_r32(SP))); SP += 4; return 1;        /* GetWVariant */
    case 0xAA41: { const uint32_t table = pop32(); set_colours(pop32(), table); return 1; }
    case 0xAA42: {                                              /* GetAuxWin */
        const uint32_t out = pop32(), w = pop32(), h = aux(w);
        m68k_w32(out, h);
        result(h && m68k_r32(m68k_r32(h) + AUX_OWNER) == w);
        return 1;
    }
    default: return 0;
    }
}

int wm_trap(uint16_t word)
{
    const uint16_t w = word & ~0x0400;
    const int ours = (w >= 0xA904 && w <= 0xA92F) || w == 0xA83A || w == 0xA83B || w == 0xA80A || w == 0xA9BD || (w >= 0xAA41 && w <= 0xAA48);
    if (!ours) return 0;
    if (!(word & 0x0400)) return window_trap(w);
    const uint32_t ret = m68k_r32(SP), sp = SP;
    SP += 4;
    if (!window_trap(w)) { SP = sp; return 0; }
    SP -= 4;
    m68k_w32(SP, ret);
    return 1;
}
