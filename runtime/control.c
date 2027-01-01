/* control.c - the Control Manager (see control.h).
 *
 * What the routines do and the look of the standard controls was worked out from a Quadra's
 * ROM and its System file, and is compared with them by tools/rom_check.py. */
#include "guest.h"
#include "macrecomp/control.h"
#include "macrecomp/draw.h"

enum { NEXT = 0, OWNER = 4, RECT = 8, VISIBLE = 16, HILITE = 17, VALUE = 18, MIN = 20, MAX = 22, DEFINITION = 24, DATA = 28, ACTION = 32, REF_CON = 36, TITLE = 40, RECORD = 296 };
enum { AUX_NEXT = 0, AUX_OWNER = 4, AUX_TABLE = 8, AUX_FLAGS = 12, AUX_SIZE = 22 };
enum { AUX_LIST = 0xCD4, DRAG_PATTERN = 0xA34, CONTROL_LIST = 140, WINDOW_VISIBLE = 110 };
enum { DRAW, TEST, CALC_BOTH, INIT, DISPOSE, MOVED, THUMB, DRAG, AUTO_TRACK, CALC = 10, CALC_THUMB };          /* to a definition function */
enum { BUTTON = 10, CHECK_BOX = 11, UP = 20, DOWN, PAGE_UP, PAGE_DOWN, INDICATOR = 129, INDICATORS = 128, INACTIVE = 255 };
enum { T_CDEF = 0x43444546, T_CCTB = 0x63637462, T_CNTL = 0x434E544C };

static uint32_t deref(uint32_t h) { return m68k_r32(h); }
static uint32_t rect_of(uint32_t c) { return deref(c) + RECT; }
static int shown(uint32_t c) { return m68k_r8(deref(c) + VISIBLE) != 0; }
static int hilite(uint32_t c) { return (int)m68k_r8(deref(c) + HILITE); }
static uint32_t owner(uint32_t c) { return m68k_r32(deref(c) + OWNER); }

/* ---- colours ---- */
static uint32_t aux_link(uint32_t c)            /* where the handle to its AuxCtlRec is, 0 if it has none */
{
    for (uint32_t link = AUX_LIST; m68k_r32(link) && m68k_r32(link) != 0xFFFFFFFF; link = deref(m68k_r32(link)) + AUX_NEXT)
        if (m68k_r32(deref(m68k_r32(link)) + AUX_OWNER) == c) return link;
    return 0;
}
static int variation(uint32_t c)
{
    const uint32_t link = aux_link(c);
    return link ? (int)(m68k_r16(deref(m68k_r32(link)) + AUX_FLAGS) & 15) : (int)(m68k_r32(deref(c) + DEFINITION) >> 24) & 15;
}
enum { C_FRAME, C_BODY, C_TEXT, C_THUMB, C_4, C_ARROWS_LIGHT, C_ARROWS_DARK, C_THUMB_LIGHT, C_THUMB_DARK, C_HILITE_LIGHT, C_HILITE_DARK, C_TITLE_LIGHT, C_TITLE_DARK, C_TINGE_LIGHT, C_TINGE_DARK, NCOLOURS };
static void control_colours(uint32_t c, Rgb out[NCOLOURS])
{
    static const Rgb tinge[2] = { { { 0xCCCC, 0xCCCC, 0xFFFF } }, { { 0x3333, 0x3333, 0x6666 } } };
    for (int i = 0; i < NCOLOURS; i++) out[i] = i == C_BODY || i == C_THUMB || (i >= C_ARROWS_LIGHT && i & 1) ? White : Black;
    out[C_TINGE_LIGHT] = tinge[0]; out[C_TINGE_DARK] = tinge[1];
    const uint32_t link = aux_link(c);
    uint32_t table = link ? m68k_r32(deref(m68k_r32(link)) + AUX_TABLE) : 0;
    if (!table) table = mr_resource(T_CCTB, 0);
    if (!table) return;
    const uint32_t at = deref(table);
    for (int i = 0; i <= rd(at + 6) && i < 64; i++) {
        const uint32_t spec = at + 8 + 8 * (uint32_t)i;
        const int part = rd(spec);
        if (part >= 0 && part < NCOLOURS) for (uint32_t k = 0; k < 3; k++) out[part].v[k] = (int)m68k_r16(spec + 2 + 2 * k);
    }
}
static Rgb port_ground(void)                    /* the port's background, for what is behind a title */
{
    SP -= 6;
    call1(0xAA1A, SP);                                                          /* GetBackColor */
    const Rgb c = { { (int)m68k_r16(SP), (int)m68k_r16(SP + 2), (int)m68k_r16(SP + 4) } };
    SP += 6;
    return c;
}
static Rgb port_ink(void)
{
    SP -= 6;
    call1(0xAA19, SP);
    const Rgb c = { { (int)m68k_r16(SP), (int)m68k_r16(SP + 2), (int)m68k_r16(SP + 4) } };
    SP += 6;
    return c;
}
static int in_colour(void) { return (m68k_r16(the_port() + PORT_VERSION) & 0xC000) == 0xC000 && screen_depth() >= 4; }

/* A control draws with its own font, pen and colours and leaves the port's. */
typedef struct { uint32_t text, size; Rgb ink, ground; uint32_t pen; } Port;
static Port borrow_port(int window_font)
{
    const uint32_t p = the_port();
    Port was = { m68k_r32(p + 68), m68k_r32(p + 72), port_ink(), port_ground(), 0 };
    SP -= 18;
    was.pen = SP;
    call1(0xA898, was.pen);                                                     /* GetPenState */
    if (window_font) mr_toolbox(0xA89E); else text_plain();
    return was;
}
static void return_port(const Port *was)
{
    const uint32_t p = the_port();
    fore(was->ink); back(was->ground);
    m68k_w32(p + 68, was->text); m68k_w32(p + 72, was->size);
    call1(0xA899, was->pen);
    SP = was->pen + 18;
}

/* ---- buttons ---- */
static void rounded(uint16_t w, Box b, int oval)
{
    push16(b.right); push16(b.bottom); push16(b.left); push16(b.top);
    const uint32_t r = SP;
    push32(r); push16(oval); push16(oval); mr_toolbox(w);
    SP = r + 8;
}

static void title_within(uint32_t c, Box b, int base, int left)
{
    const uint32_t clip = m68k_r32(the_port() + CLIP_RGN), kept = new_rgn(), r = new_rgn();
    copy(clip, kept);
    rect_rgn(r, b.top, b.left, b.bottom, b.right);
    sect(clip, r, clip);
    text_at(base, left, deref(c) + TITLE);
    copy(kept, clip);
    dispose_rgn(kept); dispose_rgn(r);
}

static void draw_button(uint32_t c, int kind, int part)
{
    Rgb q[NCOLOURS];
    const Box b = box_at(rect_of(c));
    const int height = b.bottom - b.top, active = hilite(c) < 254, pressed = hilite(c) && hilite(c) < 254;
    control_colours(c, q);
    const Port was = borrow_port(kind & 8);
    const uint32_t info = (SP -= 8);
    call1(0xA88B, info);                                                        /* GetFontInfo */
    const int ascent = rd(info), line = rd(info) + rd(info + 2);
    SP += 8;
    const int base = b.top + (height - line - 1) / 2 + ascent;
    const uint32_t title = deref(c) + TITLE;
    Rgb text = q[C_TEXT];
    if (!(kind & 7)) {
        const int oval = height / 2, width = text_width(title);
        Rgb body = q[C_BODY];
        if (pressed) { text = q[C_BODY]; body = q[C_TEXT]; }
        else if (!active) text = halfway(q[C_TEXT], q[C_BODY]);
        fore(body); rounded(0xA8B1, b, oval);                                   /* PaintRoundRect */
        fore(q[C_FRAME]); rounded(0xA8B0, b, oval);                             /* FrameRoundRect */
        fore(text); back(body);
        title_within(c, larger(b, -1), base, b.left + (b.right - b.left - width) / 2);
    }
    else {
        const int y = b.top + (height - 12) / 2, x = b.left + 2, round = (kind & 7) == 2, on = rd(deref(c) + VALUE) != 0;
        const Box box = { y, x, y + 12, x + 12 };
        if (part != INDICATORS) {
            if (!active) text = halfway(q[C_TEXT], was.ground);
            back(was.ground);
            on_box(0xA8A3, b);                                                  /* EraseRect */
            fore(text);
            title_within(c, b, base, b.left + 18);
        }
        back(was.ground);
        on_box(round ? 0xA8B9 : 0xA8A3, box);                                   /* EraseOval, EraseRect */
        fore(q[C_FRAME]);
        if (pressed) { push16(2); push16(2); mr_toolbox(0xA89B); }              /* PenSize */
        on_box(round ? 0xA8B7 : 0xA8A1, box);
        if (on && round) on_box(0xA8B8, larger(box, -3));
        if (on && !round) for (int i = 1; i < 11; i++) { fill(y + i, x + i, y + i + 1, x + i + 1); fill(y + i, x + 11 - i, y + i + 1, x + 12 - i); }
    }
    return_port(&was);
}

/* ---- scroll bars ---- */
typedef struct { Box all, up, down, track, thumb; int across, active; } Bar;
static int shift_v, shift_h;                    /* while drawing in the Window Manager's port */
static Bar bar_of(uint32_t c)
{
    Bar b;
    b.all = box_at(rect_of(c));
    b.all.top += shift_v; b.all.bottom += shift_v; b.all.left += shift_h; b.all.right += shift_h;
    const int width = b.all.right - b.all.left, height = b.all.bottom - b.all.top;
    b.across = width > height;
    const int wide = b.across ? height : width, length = b.across ? width : height, low = rd(deref(c) + MIN), high = rd(deref(c) + MAX), value = rd(deref(c) + VALUE);
    const int box = length < 2 * wide ? length / 2 : wide, room = length - 2 * box;
    b.active = hilite(c) != INACTIVE && high > low && room > 0;
    const int at = room > wide && high > low ? (int)(((int32_t)(room - wide) * (value - low) + (high - low - 1) / 2) / (high - low)) : room > 0 && high > low && value >= high ? room - wide : 0;
    b.up = b.down = b.track = b.thumb = b.all;
    if (b.across) {
        b.up.right = b.up.left + box; b.down.left = b.down.right - box;
        b.track.left = b.up.right; b.track.right = b.down.left;
        b.thumb.left = b.track.left + at; b.thumb.right = b.thumb.left + wide;
    } else {
        b.up.bottom = b.up.top + box; b.down.top = b.down.bottom - box;
        b.track.top = b.up.bottom; b.track.bottom = b.down.top;
        b.thumb.top = b.track.top + at; b.thumb.bottom = b.thumb.top + wide;
    }
    return b;
}

enum { S_WHITE, S_LIGHT, S_FACE, S_ARROW, S_GREY, S_LINE, S_SHADE, S_EDGE, S_TOP, S_BLACK, NSHADES };
static void shades(const Rgb q[NCOLOURS], Rgb s[NSHADES])
{
    s[S_WHITE] = q[C_ARROWS_LIGHT]; s[S_BLACK] = q[C_FRAME];
    s[S_LIGHT] = q[C_TINGE_LIGHT];
    s[S_FACE] = blend(q[C_ARROWS_LIGHT], q[C_ARROWS_DARK], 13);
    s[S_ARROW] = blend(q[C_TINGE_LIGHT], q[C_TINGE_DARK], 10);
    s[S_GREY] = blend(q[C_THUMB_LIGHT], q[C_THUMB_DARK], 10);
    s[S_LINE] = blend(q[C_TINGE_LIGHT], q[C_TINGE_DARK], 5);
    s[S_SHADE] = blend(q[C_ARROWS_LIGHT], q[C_ARROWS_DARK], 7);
    s[S_EDGE] = blend(q[C_TINGE_LIGHT], q[C_TINGE_DARK], 0);
    s[S_TOP] = blend(q[C_THUMB_LIGHT], q[C_THUMB_DARK], 5);
}

/* An arrow pointing up, 10 long, by rows from its tip: half the width of it. That of a
 * live box has a middle column, the outline in one that is not is a column wider. */
static const uint8_t Half[10] = { 0, 1, 2, 3, 4, 5, 2, 2, 2, 2 };

static void arrow_row(Box b, int across, int forward, int wider, int row, int from, int to)        /* columns from the box's */
{
    const int size = across ? b.bottom - b.top : b.right - b.left, off = (size - 16) / 2;
    const int out = across && wider ? 1 : 0;    /* to the end of the bar */
    const int along = (forward ? 12 - row + out : 3 + row - out) + off;
    from += off; to += off;
    if (across) fill(b.top + from, b.left + along, b.top + to, b.left + along + 1);
    else fill(b.top + along, b.left + from, b.top + along + 1, b.left + to);
}
static void arrow_shape(Box b, int across, int forward) { for (int i = 0; i < 10; i++) arrow_row(b, across, forward, 0, i, 7 - Half[i], 8 + Half[i]); }
static void arrow_edge(Box b, int across, int forward, int wider)
{
    for (int i = 0; i < 10; i++) {
        const int h = Half[i], from = 7 - h, to = 8 + h + wider, edge = i == 5 ? 4 : 1;
        if (i == 9) { arrow_row(b, across, forward, wider, i, from, to); continue; }
        arrow_row(b, across, forward, wider, i, from, from + edge < to ? from + edge : to);
        arrow_row(b, across, forward, wider, i, to - edge > from ? to - edge : from, to);
    }
}

static void arrow_box(Box b, int across, int forward, int active, int pressed, const Rgb s[NSHADES], const Rgb q[NCOLOURS])
{
    fore(s[S_BLACK]); frame(b);
    const Box in = larger(b, -1);
    if (!active) {
        fore(blend(q[C_HILITE_LIGHT], q[C_HILITE_DARK], 14)); fill(in.top, in.left, in.bottom, in.right);
        fore(s[S_SHADE]);
        arrow_edge(b, across, forward, 1);
        if (!across) { if (forward) fill(b.top, in.left, b.top + 1, in.right); else fill(b.bottom - 1, in.left, b.bottom, in.right); }
        else { if (forward) fill(in.top, b.left, in.bottom, b.left + 1); else fill(in.top, b.right - 1, in.bottom, b.right); }
        return;
    }
    fore(s[S_FACE]); fill(in.top, in.left, in.bottom, in.right);
    fore(s[S_WHITE]); fill(in.top, in.left, in.top + 1, in.right - 1); fill(in.top, in.left, in.bottom - 1, in.left + 1);
    fore(s[S_SHADE]); fill(in.bottom - 1, in.left, in.bottom, in.right); fill(in.top, in.right - 1, in.bottom, in.right);
    fore(pressed ? s[S_BLACK] : s[S_ARROW]);
    arrow_shape(b, across, forward);
    if (!pressed) { fore(s[S_EDGE]); arrow_edge(b, across, forward, 0); }
}

static void draw_thumb(Box b, int across, const Rgb s[NSHADES])
{
    Box t = b;                                  /* without the bar's own edges */
    if (across) { t.top++; t.bottom--; } else { t.left++; t.right--; }
    fore(s[S_GREY]); fill(t.top, t.left, t.bottom, t.right);
    if (across) { fore(s[S_TOP]); fill(t.top, t.left, t.bottom, t.left + 1); t.left++; }
    else { fore(s[S_TOP]); fill(t.top, t.left, t.top + 1, t.right); t.top++; }
    fore(s[S_LIGHT]); fill(t.top, t.left, t.top + 1, t.right); fill(t.top, t.left, t.bottom, t.left + 1);
    fore(s[S_EDGE]); fill(t.bottom - 1, t.left, t.bottom, t.right); fill(t.top, t.right - 1, t.bottom, t.right);
    const int y = t.top + (across ? 4 : 2), x = t.left + (across ? 2 : 4);
    if (across) {
        fore(s[S_ARROW]); fill(y, x, y + 6, x + 1);
        for (int i = 0; i < 9; i++) { fore(s[i & 1 ? S_LINE : S_LIGHT]); fill(y, x + 1 + i, y + 6, x + 2 + i); }
    } else {
        fore(s[S_ARROW]); fill(y, x, y + 1, x + 6);
        for (int i = 0; i < 9; i++) { fore(s[i & 1 ? S_LINE : S_LIGHT]); fill(y + 1 + i, x, y + 2 + i, x + 6); }
    }
}

static void draw_track(const Bar *b, Box part, const Rgb q[NCOLOURS])
{
    if (part.top >= part.bottom || part.left >= part.right) return;
    if (!b->active) { fore(blend(q[C_HILITE_LIGHT], q[C_HILITE_DARK], 14)); fill(part.top, part.left, part.bottom, part.right); return; }
    fore(blend(q[C_HILITE_LIGHT], q[C_HILITE_DARK], 7)); back(blend(q[C_ARROWS_LIGHT], q[C_ARROWS_DARK], 13));
    SP -= 8;
    m68k_w32(SP, 0x88228822); m68k_w32(SP + 4, 0x88228822);
    const uint32_t pattern = SP;
    push16(part.right); push16(part.bottom); push16(part.left); push16(part.top);
    call2(0xA8A5, SP, pattern);                                                 /* FillRect */
    SP = pattern + 8;
}

static void draw_bar_here(uint32_t c, int part)
{
    Rgb q[NCOLOURS], s[NSHADES];
    const Bar b = bar_of(c);
    control_colours(c, q);
    shades(q, s);
    const Port was = borrow_port(1);
    const int pressed = hilite(c), whole = !part;
    if (whole || part == UP || part == DOWN || part == INDICATORS || part == PAGE_UP || part == PAGE_DOWN) {
        if (whole) { fore(s[S_BLACK]); frame(b.all); }
        if (hilite(c) == 254) { const Box in = larger(b.all, -1); fore(White); fill(in.top, in.left, in.bottom, in.right); return_port(&was); return; }
        if (whole || part != INDICATORS) {
            arrow_box(b.up, b.across, 0, b.active, pressed == UP, s, q);
            arrow_box(b.down, b.across, 1, b.active, pressed == DOWN, s, q);
        }
        if (whole || part == INDICATORS) {
            Box before = b.track, behind = b.track;
            const int space = b.across ? b.track.right - b.track.left : b.track.bottom - b.track.top, wide = b.across ? b.all.bottom - b.all.top : b.all.right - b.all.left;
            const int value = rd(deref(c) + VALUE), tight = b.active && space < wide, thumb = b.active && (!tight || value <= rd(deref(c) + MIN) || value >= rd(deref(c) + MAX));      /* without room only at the ends */
            if (b.across) { before.top++; before.bottom--; behind.top++; behind.bottom--; } else { before.left++; before.right--; behind.left++; behind.right--; }
            if (thumb) { if (b.across) { before.right = b.thumb.left; behind.left = b.thumb.right; } else { before.bottom = b.thumb.top; behind.top = b.thumb.bottom; } }
            if (tight && !thumb) { fore(White); fill(before.top, before.left, before.bottom, before.right); }
            else draw_track(&b, before, q);
            if (thumb) { draw_track(&b, behind, q); draw_thumb(b.thumb, b.across, s); }
        }
    }
    return_port(&was);
}

/* Scroll bars have their colours in a window without any too. */
static void draw_bar(uint32_t c, int part)
{
    const uint32_t port = the_port(), screen = m68k_r32(m68k_r32(m68k_r32(m68k_r32(m68k_r32(MAIN_DEVICE)) + 22)));
    if (in_colour() || screen_depth() < 4 || m68k_r16(port + PORT_VERSION) & 0x8000 || m68k_r32(port + PORT_BITS) != screen) { draw_bar_here(c, part); return; }
    const uint32_t clip = m68k_r32(wmgr() + CLIP_RGN), kept = new_rgn(), r = new_rgn();
    const int v = -rd(bounds(port)), h = -rd(bounds(port) + 2);
    copy(clip, kept);
    sect(m68k_r32(port + VIS_RGN), m68k_r32(port + CLIP_RGN), r);
    offset(r, h, v);
    set_port(wmgr());
    copy(r, clip);
    shift_v = v; shift_h = h;
    draw_bar_here(c, part);
    shift_v = shift_h = 0;
    copy(kept, clip);
    set_port(port);
    dispose_rgn(kept); dispose_rgn(r);
}

static int within(Box b, int v, int h) { return v >= b.top && v < b.bottom && h >= b.left && h < b.right; }

static int try_bar(uint32_t c, int v, int h)
{
    const Bar b = bar_of(c);
    if (!within(b.all, v, h) || !b.active) return 0;
    Box up = b.up, thumb = b.thumb;
    if (b.across) { up.right++; thumb.top++; thumb.bottom--; } else { up.bottom++; thumb.left++; thumb.right--; }
    if (within(up, v, h)) return UP;
    if (within(b.down, v, h)) return DOWN;
    if (within(thumb, v, h)) return INDICATOR;
    return (b.across ? h < b.thumb.left : v < b.thumb.top) ? PAGE_UP : PAGE_DOWN;
}

/* ---- definition functions ---- */
static uint32_t define(uint32_t c, int message, uint32_t param)
{
    const uint32_t proc = m68k_r32(deref(c) + DEFINITION);
    const int kind = variation(c), style = mr_control_style(proc);
    const Box b = box_at(rect_of(c));
    const int v = (int16_t)(param >> 16), h = (int16_t)param;
    if (style == CDEF_OTHER) {
        const uint32_t sp = SP;
        push32(0); push16(kind); push32(c); push16(message); push32(param);
        call_handle(proc);
        const uint32_t result = m68k_r32(SP);
        SP = sp;
        return result;
    }
    const int bar = style == CDEF_SCROLL_BAR;
    switch (message) {
    case DRAW:
        if (!shown(c)) break;
        if (bar) draw_bar(c, (int)(param & 0xFFFF)); else draw_button(c, kind, (int)(param & 0xFFFF));
        break;
    case TEST:
        if (hilite(c) >= 254) return 0;
        return bar ? (uint32_t)try_bar(c, v, h) : !within(b, v, h) ? 0 : kind & 7 ? CHECK_BOX : BUTTON;
    case CALC_BOTH: case CALC:
        if (!bar && !(kind & 7)) {
            const int oval = (b.bottom - b.top) / 2;
            dr_round(param, b.top, b.left, b.bottom, b.right, oval, oval);
        }
        else rect_rgn(param, b.top, b.left, b.bottom, b.right);
        break;
    case CALC_THUMB: if (bar) { const Box t = bar_of(c).thumb; rect_rgn(param, t.top, t.left, t.bottom, t.right); } break;
    case THUMB:
        if (bar) {                              /* limit (start point in it), slop, axis */
            const Bar t = bar_of(c);
            const int y = rd(param), x = rd(param + 2);
            Box limit = t.track, slop = larger(t.all, 20);
            if (t.across) { limit.left += x - t.thumb.left; limit.right -= t.thumb.right - x - 1; limit.top = y; limit.bottom = y + 1; }
            else { limit.top += y - t.thumb.top; limit.bottom -= t.thumb.bottom - y - 1; limit.left = x; limit.right = x + 1; }
            wr(param, limit.top); wr(param + 2, limit.left); wr(param + 4, limit.bottom); wr(param + 6, limit.right);
            wr(param + 8, slop.top); wr(param + 10, slop.left); wr(param + 12, slop.bottom); wr(param + 14, slop.right);
            wr(param + 16, t.across ? 1 : 2);
        }
        break;
    case MOVED:
        if (bar) {
            const Bar t = bar_of(c);
            const int low = rd(deref(c) + MIN), high = rd(deref(c) + MAX), wide = t.across ? t.all.bottom - t.all.top : t.all.right - t.all.left;
            const int room = (t.across ? t.track.right - t.track.left : t.track.bottom - t.track.top) - wide;
            const int at = (t.across ? t.thumb.left - t.track.left + h : t.thumb.top - t.track.top + v);
            if (room > 0) wr(deref(c) + VALUE, low + (int)(((int32_t)at * (high - low) + room / 2) / room));
            define(c, DRAW, INDICATORS);
        }
        break;
    default: break;
    }
    return 0;
}

/* A control is drawn in its window, whatever the port. */
static uint32_t enter(uint32_t c) { const uint32_t port = the_port(); set_port(owner(c)); return port; }
static void draw(uint32_t c, int part)
{
    if (!shown(c) || !m68k_r8(owner(c) + WINDOW_VISIBLE)) return;
    const uint32_t port = enter(c);
    define(c, DRAW, (uint32_t)part);
    set_port(port);
}

/* ---- the routines ---- */
static uint32_t new_control(uint32_t window, Box r, uint32_t title, int show, int value, int low, int high, int proc, uint32_t ref_con)
{
    const uint32_t def = mr_resource(T_CDEF, proc >> 4), c = def ? mr_handle_new(RECORD) : 0;
    if (!c) return 0;
    const uint32_t at = deref(c), n = title ? m68k_r8(title) : 0;
    for (uint32_t i = 0; i < TITLE; i += 2) m68k_w16(at + i, 0);
    m68k_w8(at + TITLE, n);
    for (uint32_t i = 1; i <= n; i++) m68k_w8(at + TITLE + i, m68k_r8(title + i));
    m68k_w32(at + NEXT, m68k_r32(window + CONTROL_LIST));
    m68k_w32(at + OWNER, window);
    wr(at + RECT, r.top); wr(at + RECT + 2, r.left); wr(at + RECT + 4, r.bottom); wr(at + RECT + 6, r.right);
    m68k_w8(at + VISIBLE, show ? 0xFF : 0);
    wr(at + VALUE, value); wr(at + MIN, low); wr(at + MAX, high);
    m68k_w32(at + DEFINITION, def);
    m68k_w32(at + REF_CON, ref_con);
    const uint32_t aux = mr_handle_new(AUX_SIZE);
    if (aux) {
        const uint32_t a = deref(aux), list = m68k_r32(AUX_LIST);
        for (uint32_t i = 0; i < AUX_SIZE; i += 2) m68k_w16(a + i, 0);
        m68k_w32(a + AUX_NEXT, list);
        m68k_w32(a + AUX_OWNER, c);
        m68k_w32(a + AUX_TABLE, mr_resource(T_CCTB, 0));
        m68k_w16(a + AUX_FLAGS, (uint32_t)proc & 15);
        m68k_w32(AUX_LIST, aux);
    }
    m68k_w32(window + CONTROL_LIST, c);
    const uint32_t port = enter(c);
    define(c, INIT, 0);
    set_port(port);
    draw(c, 0);
    return c;
}

static void erase(uint32_t c, int update)
{
    const uint32_t port = enter(c), r = new_rgn();
    define(c, CALC, r);
    call1(0xA8D4, r);                                                           /* EraseRgn */
    if (update) call1(0xA927, r);                                               /* InvalRgn */
    dispose_rgn(r);
    set_port(port);
}
static void hide(uint32_t c)
{
    if (!shown(c)) return;
    m68k_w8(deref(c) + VISIBLE, 0);
    erase(c, 1);
}
static void show(uint32_t c)
{
    if (shown(c)) return;
    m68k_w8(deref(c) + VISIBLE, 0xFF);
    draw(c, 0);
}

static void dispose(uint32_t c)
{
    const uint32_t window = owner(c);
    hide(c);
    define(c, DISPOSE, 0);
    uint32_t link = window + CONTROL_LIST;
    while (m68k_r32(link) && m68k_r32(link) != c) link = deref(m68k_r32(link)) + NEXT;
    if (m68k_r32(link)) m68k_w32(link, m68k_r32(deref(c) + NEXT));
    link = aux_link(c);
    if (link) {
        const uint32_t aux = m68k_r32(link);
        m68k_w32(link, m68k_r32(deref(aux) + AUX_NEXT));
        mr_handle_dispose(aux);
    }
    mr_handle_dispose(c);
}

static void set_title(uint32_t c, uint32_t title)
{
    const uint32_t n = m68k_r8(title);
    if (shown(c)) erase(c, 1);
    for (uint32_t i = 0; i <= n; i++) m68k_w8(deref(c) + TITLE + i, m68k_r8(title + i));
    draw(c, 0);
}

static void set_hilite(uint32_t c, int state)
{
    const int was = hilite(c);
    if (was == state) return;
    m68k_w8(deref(c) + HILITE, (uint32_t)state);
    draw(c, was >= 254 || state >= 254 ? 0 : state ? state : was);
}

static void set_value(uint32_t c, int field, int v)
{
    const uint32_t at = deref(c);
    if (rd(at + (uint32_t)field) == v) return;
    wr(at + (uint32_t)field, v);
    int value = rd(at + VALUE);
    const int low = rd(at + MIN), high = rd(at + MAX);
    if (value < low) value = low;
    if (value > high) value = high;
    wr(at + VALUE, value);
    draw(c, field == VALUE ? INDICATORS : 0);
}

static void place(uint32_t c, Box b)
{
    const int was = shown(c);
    if (was) hide(c);
    const uint32_t r = rect_of(c);
    wr(r, b.top); wr(r + 2, b.left); wr(r + 4, b.bottom); wr(r + 6, b.right);
    if (was) show(c);
}

static int test(uint32_t c, int v, int h)
{
    return shown(c) && hilite(c) < 254 ? (int)define(c, TEST, (uint32_t)v << 16 | ((uint32_t)h & 0xFFFF)) : 0;
}

static int find(uint32_t window, int v, int h, uint32_t out)
{
    m68k_w32(out, 0);
    if (!window || !m68k_r8(window + WINDOW_VISIBLE)) return 0;
    for (uint32_t c = m68k_r32(window + CONTROL_LIST); c; c = m68k_r32(deref(c) + NEXT)) {
        const int part = test(c, v, h);
        if (!part) continue;
        m68k_w32(out, c);
        return part;
    }
    return 0;
}

static void act(uint32_t action, uint32_t c, int part, int indicator)
{
    if (!action) return;
    const M68K saved = M;
    if (!indicator) { push32(c); push16(part); }
    mr_call(action);
    M = saved;
}

/* Where the thumb would go: an outline of it, as far as it is not over the thumb. */
static void ghost(uint32_t c, int by, int on)
{
    Rgb q[NCOLOURS];
    const Bar b = bar_of(c);
    Box t = b.thumb;
    if (b.across) { t.top++; t.bottom--; } else { t.left++; t.right--; }
    const uint32_t ring = new_rgn(), r = new_rgn();
    rect_rgn(r, t.top, t.left, t.bottom, t.right);
    if (b.across) { t.left += by; t.right += by; } else { t.top += by; t.bottom += by; }
    rect_rgn(ring, t.top, t.left, t.bottom, t.right);
    cut(ring, r, ring);
    rect_rgn(r, t.top + 1, t.left + 1, t.bottom - 1, t.right - 1);
    cut(ring, r, ring);
    control_colours(c, q);
    const Port was = borrow_port(1);
    fore(blend(q[C_HILITE_LIGHT], q[C_HILITE_DARK], 7)); back(on ? q[C_FRAME] : blend(q[C_ARROWS_LIGHT], q[C_ARROWS_DARK], 13));
    SP -= 8;
    m68k_w32(SP, 0x88228822); m68k_w32(SP + 4, 0x88228822);
    push32(ring); push32(SP + 4); mr_toolbox(0xA8D6);                           /* FillRgn */
    SP += 8;
    return_port(&was);
    dispose_rgn(ring); dispose_rgn(r);
}

static int drag_thumb(uint32_t c, int v0, int h0, uint32_t action)
{
    const Bar b = bar_of(c);
    const Box slop = larger(b.all, 20);
    const int start = b.across ? h0 : v0, least = b.across ? b.track.left - b.thumb.left : b.track.top - b.thumb.top, most = b.across ? b.track.right - b.thumb.right : b.track.bottom - b.thumb.bottom;
    int by = 0;
    for (;;) {
        int v, h;
        mouse(&v, &h);
        int to = (b.across ? h : v) - start;
        to = !within(slop, v, h) ? 0 : to < least ? least : to > most ? most : to;
        if (to != by) { ghost(c, by, 0); by = to; ghost(c, by, 1); }
        act(action, c, 0, 1);
        if (!still_down()) break;
    }
    ghost(c, by, 0);
    if (by) define(c, MOVED, b.across ? (uint32_t)by & 0xFFFF : (uint32_t)by << 16);
    return by ? INDICATOR : 0;
}

static int track(uint32_t c, int v, int h, uint32_t action)
{
    const uint32_t port = enter(c);
    const int part = test(c, v, h);
    int now = part;
    if (action == 0xFFFFFFFF) action = m68k_r32(deref(c) + ACTION);
    if (!part) { while (still_down()) {} set_port(port); return 0; }
    if (part == INDICATOR && mr_control_style(m68k_r32(deref(c) + DEFINITION)) == CDEF_SCROLL_BAR) {
        now = drag_thumb(c, v, h, action);
        set_port(port);
        return now;
    }
    if (part >= INDICATORS) {
        SP -= 18;
        const uint32_t limits = SP, r = new_rgn();
        wr(limits, v); wr(limits + 2, h);
        define(c, THUMB, limits);
        define(c, CALC_THUMB, r);
        m68k_w32(DRAG_PATTERN, 0x88228822); m68k_w32(DRAG_PATTERN + 4, 0x88228822);
        push32(0); push32(r); push32((uint32_t)v << 16 | ((uint32_t)h & 0xFFFF)); push32(limits); push32(limits + 8); push16(rd(limits + 16)); push32(action);
        mr_toolbox(0xA926);                                                     /* DragTheRgn */
        const uint32_t moved = pop32();
        dispose_rgn(r);
        SP = limits + 18;
        if (moved != 0x80008000u && moved) define(c, MOVED, moved);
        set_port(port);
        return moved == 0x80008000u || !moved ? 0 : part;
    }
    m68k_w8(deref(c) + HILITE, (uint32_t)part);
    define(c, DRAW, (uint32_t)part);
    for (;;) {
        if (now) act(action, c, now, 0);
        if (!still_down()) break;
        mouse(&v, &h);
        const int lit = hilite(c);
        m68k_w8(deref(c) + HILITE, 0);
        now = (int)define(c, TEST, (uint32_t)v << 16 | ((uint32_t)h & 0xFFFF)) == part ? part : 0;
        m68k_w8(deref(c) + HILITE, (uint32_t)now);
        if (now != lit) define(c, DRAW, (uint32_t)part);
    }
    if (hilite(c)) { m68k_w8(deref(c) + HILITE, 0); define(c, DRAW, (uint32_t)part); }
    set_port(port);
    return now;
}

static void drag(uint32_t c, int v, int h, uint32_t limit, uint32_t slop, int axis)
{
    const uint32_t port = enter(c), r = new_rgn();
    define(c, CALC, r);
    push32(0); push32(r); push32((uint32_t)v << 16 | ((uint32_t)h & 0xFFFF)); push32(limit); push32(slop); push16(axis); push32(0);
    mr_toolbox(0xA905);                                                         /* DragGrayRgn */
    const uint32_t d = pop32();
    dispose_rgn(r);
    set_port(port);
    if (d == 0x80008000u || !d) return;
    Box b = box_at(rect_of(c));
    b.top += (int16_t)(d >> 16); b.bottom += (int16_t)(d >> 16); b.left += (int16_t)d; b.right += (int16_t)d;
    place(c, b);
}

static void set_table(uint32_t c, uint32_t table)
{
    const uint32_t link = aux_link(c);
    if (link) m68k_w32(deref(m68k_r32(link)) + AUX_TABLE, table);
    else {
        const uint32_t aux = mr_handle_new(AUX_SIZE);
        if (!aux) return;
        const uint32_t a = deref(aux), flags = (uint32_t)variation(c);
        for (uint32_t i = 0; i < AUX_SIZE; i += 2) m68k_w16(a + i, 0);
        m68k_w32(a + AUX_NEXT, m68k_r32(AUX_LIST));
        m68k_w32(a + AUX_OWNER, c);
        m68k_w32(a + AUX_TABLE, table);
        m68k_w16(a + AUX_FLAGS, flags);
        m68k_w32(AUX_LIST, aux);
    }
    draw(c, 0);
}

static uint32_t from_template(int id, uint32_t window)
{
    const uint32_t h = mr_resource(T_CNTL, id), at = h ? deref(h) : 0;
    if (!at) return 0;
    const Box r = box_at(at);
    const int value = rd(at + 8), show = rd(at + 10) != 0, high = rd(at + 12), low = rd(at + 14), proc = rd(at + 16);
    const uint32_t ref_con = m68k_r32(at + 18), n = m68k_r8(at + 22);
    SP -= 256;
    for (uint32_t i = 0; i <= n; i++) m68k_w8(SP + i, m68k_r8(at + 22 + i));
    const uint32_t c = new_control(window, r, SP, show, value, low, high, proc, ref_con);
    SP += 256;
    const uint32_t table = mr_resource(T_CCTB, id);
    if (c && table) set_table(c, table);
    return c;
}

static int control_trap(uint16_t word)
{
    switch (word) {
    case 0xA954: {
        const uint32_t ref_con = pop32();
        const int proc = pops(), high = pops(), low = pops(), value = pops(), show_it = (int)pop16() >> 8;
        const uint32_t title = pop32(), r = pop32(), window = pop32();
        m68k_w32(SP, new_control(window, box_at(r), title, show_it, value, low, high, proc, ref_con));
        return 1;
    }
    case 0xA9BE: { const uint32_t window = pop32(); const int id = pops(); m68k_w32(SP, from_template(id, window)); return 1; }
    case 0xA955: dispose(pop32()); return 1;
    case 0xA956: { const uint32_t w = pop32(); while (m68k_r32(w + CONTROL_LIST)) dispose(m68k_r32(w + CONTROL_LIST)); return 1; }
    case 0xA957: show(pop32()); return 1;
    case 0xA958: hide(pop32()); return 1;
    case 0xA959: case 0xA95C: {                                 /* MoveControl(h, v), SizeControl(w, h) */
        const int b = pops(), a = pops();
        const uint32_t c = pop32();
        const Box r = box_at(rect_of(c));
        place(c, word == 0xA959 ? (Box){ b, a, b + r.bottom - r.top, a + r.right - r.left } : (Box){ r.top, r.left, r.top + b, r.left + a });
        return 1;
    }
    case 0xA95A: { const uint32_t c = pop32(); m68k_w32(SP, m68k_r32(deref(c) + REF_CON)); return 1; }
    case 0xA95B: { const uint32_t v = pop32(); m68k_w32(deref(pop32()) + REF_CON, v); return 1; }
    case 0xA96A: { const uint32_t c = pop32(); m68k_w32(SP, m68k_r32(deref(c) + ACTION)); return 1; }
    case 0xA96B: { const uint32_t v = pop32(); m68k_w32(deref(pop32()) + ACTION, v); return 1; }
    case 0xA95D: { const int state = (int)pop16() & 0xFF; set_hilite(pop32(), state); return 1; }
    case 0xA95E: {
        const uint32_t to = pop32(), at = deref(pop32()) + TITLE, n = m68k_r8(at);
        for (uint32_t i = 0; i <= n; i++) m68k_w8(to + i, m68k_r8(at + i));
        return 1;
    }
    case 0xA95F: { const uint32_t title = pop32(); set_title(pop32(), title); return 1; }
    case 0xA960: case 0xA961: case 0xA962: { const uint32_t c = pop32(); wr(SP, rd(deref(c) + (word == 0xA960 ? VALUE : word == 0xA961 ? MIN : MAX))); return 1; }
    case 0xA963: case 0xA964: case 0xA965: { const int v = pops(); set_value(pop32(), word == 0xA963 ? VALUE : word == 0xA964 ? MIN : MAX, v); return 1; }
    case 0xA966: { const int v = pops(), h = pops(); const uint32_t c = pop32(); wr(SP, test(c, v, h)); return 1; }
    case 0xA967: { const int axis = pops(); const uint32_t slop = pop32(), limit = pop32(); const int v = pops(), h = pops(); drag(pop32(), v, h, limit, slop, axis); return 1; }
    case 0xA968: { const uint32_t action = pop32(); const int v = pops(), h = pops(); const uint32_t c = pop32(); wr(SP, track(c, v, h, action)); return 1; }
    case 0xA969: {                                              /* DrawControls */
        const uint32_t w = pop32();
        for (uint32_t c = m68k_r32(w + CONTROL_LIST); c; c = m68k_r32(deref(c) + NEXT)) draw(c, 0);
        return 1;
    }
    case 0xA96D: draw(pop32(), 0); return 1;
    case 0xA953: {                                              /* UpdtControl(window, region) */
        const uint32_t region = pop32(), w = pop32();
        for (uint32_t c = m68k_r32(w + CONTROL_LIST); c; c = m68k_r32(deref(c) + NEXT)) {
            push16(0); push32(rect_of(c)); push32(region); mr_toolbox(0xA8E9);          /* RectInRgn */
            if (pop16() >> 8) draw(c, 0);
        }
        return 1;
    }
    case 0xA96C: { const uint32_t out = pop32(), w = pop32(); const int v = pops(), h = pops(); wr(SP, find(w, v, h, out)); return 1; }
    case 0xA809: { const uint32_t c = pop32(); wr(SP, variation(c)); return 1; }
    case 0xAA43: { const uint32_t table = pop32(), c = pop32(); if (!c) return 0; set_table(c, table); return 1; }
    default: return 0;
    }
}

int cm_trap(uint16_t word)
{
    const uint16_t w = word & ~0x0400;
    if (!((w >= 0xA953 && w <= 0xA96D) || w == 0xA9BE || w == 0xA809 || w == 0xAA43)) return 0;
    if (!(word & 0x0400)) { const uint32_t sp = SP; const int done = control_trap(w); if (!done) SP = sp; return done; }
    const uint32_t ret = m68k_r32(SP), sp = SP;
    SP += 4;
    if (!control_trap(w)) { SP = sp; return 0; }
    SP -= 4;
    m68k_w32(SP, ret);
    return 1;
}
