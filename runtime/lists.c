/* lists.c - the List Manager (see lists.h).
 *
 * The form of lists is Inside Macintosh's; how they behave was worked out from System 7.5's
 * package and is compared with it by tools/rom_check.py. */
#include "guest.h"
#include "macrecomp/lists.h"

enum { VIEW = 0, PORT = 8, INDENT = 12, CELL_SIZE = 16, SHOWN = 20, V_SCROLL = 28, H_SCROLL = 32, SEL_FLAGS = 36, ACTIVE = 37, FLAGS = 39, CLICK_TIME = 40,
       CLICK_AT = 44, MOUSE_AT = 48, CLICK_LOOP = 52, LAST_CLICK = 56, DEFINITION = 64, DATA = 72, CELLS = 80, MAX_INDEX = 84, ARRAY = 86 };
enum { AUTO_H = 1, AUTO_V = 2, PART_H = 4, NOT_DRAWING = 8, PART_V = 16, GROWS = 32 };   /* FLAGS; PART: the last cell shows in part */
enum { ONLY_ONE = 128, EXTEND_DRAG = 64, NO_DISJOINT = 32, NO_EXTEND = 16, NO_RECT = 8, USE_SENSE = 4, NO_NIL_HILITE = 2 };      /* SEL_FLAGS */
enum { INIT, DRAW, HILITE, CLOSE };
enum { T_LDEF = 0x4C444546, SCROLL_BAR = 16, BAR = 16 };
enum { SELECTED = 0x8000, ELLIPSIS = 0xC9 };

typedef struct { int v, h; } Cell;

static uint32_t at(uint32_t l) { return m68k_r32(l); }
static Cell cell_at(uint32_t a) { return (Cell){ rd(a), rd(a + 2) }; }
static void put_cell(uint32_t a, Cell c) { wr(a, c.v); wr(a + 2, c.h); }
static Cell pop_cell(void) { const Cell c = cell_at(SP); SP += 4; return c; }
static void push_cell(Cell c) { push32((uint32_t)c.v << 16 | ((uint32_t)c.h & 0xFFFF)); }
static void put_box(uint32_t a, Box b) { wr(a, b.top); wr(a + 2, b.left); wr(a + 4, b.bottom); wr(a + 6, b.right); }
static Box view(uint32_t l) { return box_at(at(l) + VIEW); }
static Box shown(uint32_t l) { return box_at(at(l) + SHOWN); }
static Box data(uint32_t l) { return box_at(at(l) + DATA); }
static int in_box(Box b, Cell c) { return c.v >= b.top && c.v < b.bottom && c.h >= b.left && c.h < b.right; }
static int drawing(uint32_t l) { return !(m68k_r8(at(l) + FLAGS) & NOT_DRAWING); }
static int columns(uint32_t l) { const Box d = data(l); return d.right - d.left; }
static int rows(uint32_t l) { const Box d = data(l); return d.bottom - d.top; }

static int index_of(uint32_t l, Cell c)         /* -1 if there is no such cell */
{
    const Box d = data(l);
    return in_box(d, c) ? (c.v - d.top) * (d.right - d.left) + c.h - d.left : -1;
}
static uint32_t entry(uint32_t l, int i) { return at(l) + ARRAY + 2 * (uint32_t)i; }
static int start_of(uint32_t l, int i) { return (int)m68k_r16(entry(l, i)) & 0x7FFF; }
static int is_selected(uint32_t l, int i) { return (m68k_r16(entry(l, i)) & SELECTED) != 0; }

static Box cell_box(uint32_t l, Cell c)
{
    const Box v = view(l), s = shown(l);
    const int high = rd(at(l) + CELL_SIZE), wide = rd(at(l) + CELL_SIZE + 2);
    const int top = v.top + (c.v - s.top) * high, left = v.left + (c.h - s.left) * wide;
    return (Box){ top, left, top + high, left + wide };
}
static Box both(Box a, Box b)
{
    if (b.top > a.top) a.top = b.top;
    if (b.left > a.left) a.left = b.left;
    if (b.bottom < a.bottom) a.bottom = b.bottom;
    if (b.right < a.right) a.right = b.right;
    return a.top < a.bottom && a.left < a.right ? a : (Box){ 0, 0, 0, 0 };
}

/* ---- the definition function ---- */
static int wide_as(uint32_t text, int n) { push16(0); push32(text); push16(0); push16(n); mr_toolbox(0xA886); return pops(); }      /* TextWidth */
static void standard(uint32_t l, int message, int on, Box b, int from, int n)
{
    if (message == INIT) {
        SP -= 8;
        call1(0xA88B, SP);                                                      /* GetFontInfo */
        wr(at(l) + INDENT, rd(SP)); wr(at(l) + INDENT + 2, 4);
        SP += 8;
    }
    if (message == DRAW) {
        on_box(0xA8A3, b);
        const uint32_t sp = SP;
        SP -= (uint32_t)(n + 2) & ~1u;
        const uint32_t text = SP, h = m68k_r32(at(l) + CELLS);
        const int left = b.left + rd(at(l) + INDENT + 2), room = b.right - left - 1;
        for (int i = 0; i < n; i++) m68k_w8(text + (uint32_t)i, m68k_r8(m68k_r32(h) + (uint32_t)(from + i)));
        const int face = (int)m68k_r8(the_port() + 70), tight = n > 0 && wide_as(text, n) > room;
        if (tight) { push16(face | 32); mr_toolbox(0xA888); }                   /* TextFace: condensed if it does not fit */
        if (tight && wide_as(text, n) > room) {                                 /* and ends in an ellipsis then */
            do m68k_w8(text + (uint32_t)--n, ELLIPSIS); while (n > 0 && wide_as(text, n + 1) > room);
            if (wide_as(text, ++n) > room) n = 0;
        }
        push16(left); push16(b.top + rd(at(l) + INDENT)); mr_toolbox(0xA893);
        if (n > 0) { push32(text); push16(0); push16(n); mr_toolbox(0xA885); }  /* DrawText */
        if (tight) { push16(face); mr_toolbox(0xA888); }
        SP = sp;
    }
    if (message == HILITE || (message == DRAW && on)) {
        m68k_w8(0x938, m68k_r8(0x938) & 0x7F);                                  /* in the highlight colour */
        on_box(0xA8A4, b);
    }
}

static void define(uint32_t l, int message, int on, Box b, Cell c, int from, int n)
{
    const uint32_t definition = m68k_r32(at(l) + DEFINITION);
    if (!definition) return;
    if (definition == mr_resource(T_LDEF, 0)) { standard(l, message, on, b, from, n); return; }
    SP -= 8;
    const uint32_t r = SP;
    put_box(r, b);
    const M68K saved = M;
    push16(message); push16(on ? 0x100 : 0); push32(r); push_cell(c); push16(from); push16(n); push32(l);
    call_handle(definition);
    M = saved;
    SP = r + 8;
}

/* Draws or highlights a cell, clipped to what shows of it. */
static void on_cell(uint32_t l, int message, Cell c)
{
    const int i = index_of(l, c);
    if (i < 0) return;
    const uint32_t port = the_port();
    set_port(m68k_r32(at(l) + PORT));
    const uint32_t clip = m68k_r32(the_port() + CLIP_RGN), kept = new_rgn();
    copy(clip, kept);
    const Box part = both(cell_box(l, c), view(l));
    rect_rgn(clip, part.top, part.left, part.bottom, part.right);
    define(l, message, is_selected(l, i) && (message == HILITE || m68k_r8(at(l) + ACTIVE)), part, c, start_of(l, i), start_of(l, i + 1) - start_of(l, i));
    copy(kept, clip);
    dispose_rgn(kept);
    set_port(port);
}

static void update(uint32_t l, uint32_t region)
{
    if (!drawing(l)) return;
    const Box s = shown(l);
    Cell c;
    SP -= 8;
    const uint32_t r = SP;
    for (c.v = s.top; c.v < s.bottom; c.v++) for (c.h = s.left; c.h < s.right; c.h++) {
        if (region) {
            put_box(r, both(cell_box(l, c), view(l)));
            push16(0); push32(r); push32(region); mr_toolbox(0xA8E9);           /* RectInRgn */
            if (!(pop16() >> 8)) continue;
        }
        on_cell(l, DRAW, c);
    }
    for (int k = 0; region && k < 2; k++) {
        const uint32_t bar = m68k_r32(at(l) + (k ? H_SCROLL : V_SCROLL));
        if (!bar) continue;
        push16(0); push32(at(bar) + 8); push32(region); mr_toolbox(0xA8E9);
        if (pop16() >> 8) call1(0xA96D, bar);                                   /* Draw1Control */
    }
    SP = r + 8;
}

static void redraw(uint32_t l)                  /* all of it */
{
    if (!drawing(l)) return;
    const uint32_t port = the_port();
    set_port(m68k_r32(at(l) + PORT));
    on_box(0xA8A3, view(l));
    set_port(port);
    update(l, 0);
}

/* ---- measures ---- */
static void light(uint32_t l, uint32_t bar)     /* a bar is grey when there is nowhere to go, or in an inactive window */
{
    const uint32_t c = at(bar);
    push32(bar); push16(!m68k_r8(at(l) + ACTIVE) ? 254 : rd(c + 22) > rd(c + 20) ? 0 : 255); mr_toolbox(0xA95D);        /* HiliteControl */
}
static void set_bar(uint32_t l, uint32_t bar, int value, int low, int high)
{
    push32(bar); push16(low); mr_toolbox(0xA964);                               /* SetMinCtl */
    push32(bar); push16(high); mr_toolbox(0xA965);                              /* SetMaxCtl */
    push32(bar); push16(value); mr_toolbox(0xA963);                             /* SetCtlValue */
    light(l, bar);
}
static int fits(int room, int size, int *part)   /* how many cells show */
{
    *part = size > 0 && room % size != 0;
    return size > 0 ? room / size + *part : 0;
}
static void measure(uint32_t l, int follow)     /* how many cells show, and how far the bars go */
{
    const Box v = view(l), d = data(l);
    Box s = shown(l);
    int part_v, part_h;
    const int down = fits(v.bottom - v.top, rd(at(l) + CELL_SIZE), &part_v), across = fits(v.right - v.left, rd(at(l) + CELL_SIZE + 2), &part_h);
    const int last_row = d.bottom - down + part_v, last_column = d.right - across + part_h;
    m68k_w8(at(l) + FLAGS, (m68k_r8(at(l) + FLAGS) & ~(uint32_t)(PART_V | PART_H)) | (uint32_t)((part_v ? PART_V : 0) | (part_h ? PART_H : 0)));
    if (follow && s.top > last_row) s.top = last_row;
    if (follow && s.top < d.top) s.top = d.top;
    if (follow && s.left > last_column) s.left = last_column;
    if (follow && s.left < d.left) s.left = d.left;
    s.bottom = s.top + down;
    s.right = s.left + across;
    put_box(at(l) + SHOWN, s);
    if (!drawing(l)) return;
    if (m68k_r32(at(l) + V_SCROLL)) set_bar(l, m68k_r32(at(l) + V_SCROLL), s.top, d.top, last_row);
    if (m68k_r32(at(l) + H_SCROLL)) set_bar(l, m68k_r32(at(l) + H_SCROLL), s.left, d.left, last_column);
}
static void set_cell_size(uint32_t l, Cell size)
{
    const Box v = view(l);
    if (!size.h) size.h = (v.right - v.left) / (columns(l) > 0 ? columns(l) : 1);
    if (!size.v) {
        const uint32_t port = the_port();
        set_port(m68k_r32(at(l) + PORT));
        SP -= 8;
        call1(0xA88B, SP);
        size.v = rd(SP) + rd(SP + 2) + rd(SP + 6);
        SP += 8;
        set_port(port);
    }
    put_cell(at(l) + CELL_SIZE, size);
}

static int value_of(uint32_t bar) { push16(0); call1(0xA960, bar); return pops(); }
static void set_value(uint32_t bar, int v) { push32(bar); push16(v); mr_toolbox(0xA963); }

static void scroll(uint32_t l, int across, int down)
{
    const Box d = data(l), s = shown(l), v = view(l);
    const int high = rd(at(l) + CELL_SIZE), wide = rd(at(l) + CELL_SIZE + 2);
    const int flags = (int)m68k_r8(at(l) + FLAGS), last_row = d.bottom - (s.bottom - s.top) + !!(flags & PART_V), last_column = d.right - (s.right - s.left) + !!(flags & PART_H);
    int top = s.top + down, left = s.left + across;
    if (top > last_row) top = last_row;
    if (top < d.top) top = d.top;
    if (left > last_column) left = last_column;
    if (left < d.left) left = d.left;
    down = top - s.top; across = left - s.left;
    if (!down && !across) return;
    wr(at(l) + SHOWN, top); wr(at(l) + SHOWN + 4, s.bottom + down);
    wr(at(l) + SHOWN + 2, left); wr(at(l) + SHOWN + 6, s.right + across);
    if (down && m68k_r32(at(l) + V_SCROLL)) set_value(m68k_r32(at(l) + V_SCROLL), top);
    if (across && m68k_r32(at(l) + H_SCROLL)) set_value(m68k_r32(at(l) + H_SCROLL), left);
    if (!drawing(l)) return;
    const uint32_t port = the_port();
    set_port(m68k_r32(at(l) + PORT));
    const uint32_t region = new_rgn();
    SP -= 8;
    const uint32_t r = SP;
    put_box(r, v);
    push32(r); push16(-across * wide); push16(-down * high); push32(region); mr_toolbox(0xA8EF);        /* ScrollRect */
    SP = r + 8;
    update(l, region);
    dispose_rgn(region);
    set_port(port);
}

/* ---- making and closing ---- */
static Box strip(Box v, int across) { return across ? (Box){ v.bottom, v.left - 1, v.bottom + BAR, v.right + 1 } : (Box){ v.top - 1, v.right, v.bottom + 1, v.right + BAR }; }     /* where a bar is */
static uint32_t make_bar(uint32_t window, Box b, int on)
{
    SP -= 10;
    const uint32_t r = SP;
    put_box(r, b); m68k_w16(r + 8, 0);
    push32(0); push32(window); push32(r); push32(r + 8); push16(on ? 0x100 : 0); push16(0); push16(0); push16(0); push16(SCROLL_BAR); push32(0);
    mr_toolbox(0xA954);                                                         /* NewControl */
    const uint32_t bar = pop32();
    SP = r + 10;
    return bar;
}

static uint32_t new_list(Box v, Box d, Cell size, int proc, uint32_t window, int draw, int grow, int across, int down)
{
    const int cells = (d.right - d.left) * (d.bottom - d.top);
    push32(0); push32(T_LDEF); push16(proc); mr_toolbox(0xA9A0);                /* GetResource */
    const uint32_t definition = pop32();
    const uint32_t l = mr_handle_new(ARRAY + 2 * (uint32_t)(cells + 1)), h = mr_handle_new(0);
    if (!l || !h) return 0;
    for (uint32_t i = 0; i < ARRAY + 2 * (uint32_t)(cells + 1); i += 2) m68k_w16(at(l) + i, 0);
    put_box(at(l) + VIEW, v);
    put_box(at(l) + DATA, d);
    m68k_w32(at(l) + PORT, window);
    m68k_w32(at(l) + CELLS, h);
    m68k_w32(at(l) + DEFINITION, definition);
    put_cell(at(l) + LAST_CLICK, (Cell){ -1, -1 });
    m68k_w8(at(l) + ACTIVE, 1);
    m68k_w8(at(l) + FLAGS, (uint32_t)((draw ? 0 : NOT_DRAWING) | (down ? AUTO_V : 0) | (across ? AUTO_H : 0) | (grow ? GROWS : 0)));
    wr(at(l) + MAX_INDEX, 2 * cells);
    wr(at(l) + SHOWN, d.top); wr(at(l) + SHOWN + 2, d.left);
    set_cell_size(l, size);
    const uint32_t port = the_port();
    set_port(window);
    if (across) { const uint32_t bar = make_bar(window, strip(v, 1), draw); m68k_w32(at(l) + H_SCROLL, bar); }
    if (down) { const uint32_t bar = make_bar(window, strip(v, 0), draw); m68k_w32(at(l) + V_SCROLL, bar); }
    measure(l, 1);
    define(l, INIT, 0, (Box){ 0, 0, 0, 0 }, (Cell){ 0, 0 }, 0, 0);
    set_port(port);
    return l;
}

static void close_list(uint32_t l)
{
    define(l, CLOSE, 0, (Box){ 0, 0, 0, 0 }, (Cell){ 0, 0 }, 0, 0);
    if (m68k_r32(at(l) + V_SCROLL)) call1(0xA955, m68k_r32(at(l) + V_SCROLL));  /* DisposeControl */
    if (m68k_r32(at(l) + H_SCROLL)) call1(0xA955, m68k_r32(at(l) + H_SCROLL));
    mr_handle_dispose(m68k_r32(at(l) + CELLS));
    mr_handle_dispose(l);
}

/* ---- rows, columns and what is in them ---- */
static int resized(uint32_t l, int cells)       /* makes room for so many */
{
    if (!mr_handle_resize(l, ARRAY + 2 * (uint32_t)(cells + 1))) return 0;
    wr(at(l) + MAX_INDEX, 2 * cells);
    return 1;
}
static void keep_data(uint32_t l, int from, int to)     /* throws away the bytes from..to of the data */
{
    const uint32_t h = m68k_r32(at(l) + CELLS), size = mr_handle_size(h);
    for (uint32_t i = (uint32_t)to; i < size; i++) m68k_w8(at(h) + i - (uint32_t)(to - from), m68k_r8(at(h) + i));
    mr_handle_resize(h, size - (uint32_t)(to - from));
}

static int add(uint32_t l, int n, int where, int across)
{
    Box d = data(l);
    const int wide = d.right - d.left, high = d.bottom - d.top, low = across ? d.left : d.top, end = across ? d.right : d.bottom;
    if (where > end || where < low) where = end;
    if (n <= 0) return where;
    const int cells = wide * high, more = across ? n * high : n * wide;
    if (!resized(l, cells + more)) return where;
    const int total = start_of(l, cells);
    if (across) {
        for (int row = high - 1; row >= 0; row--) for (int c = wide + n - 1; c >= 0; c--) {
            const int old = c < where - low ? c : c < where - low + n ? -1 : c - n;
            const int v = old >= 0 ? (int)m68k_r16(entry(l, row * wide + old)) : where - low < wide ? start_of(l, row * wide + where - low) : start_of(l, (row + 1) * wide);
            m68k_w16(entry(l, row * (wide + n) + c), (uint32_t)v);
        }
        d.right += n;
    } else {
        const int from = (where - low) * wide, here = from < cells ? start_of(l, from) : total;
        for (int i = cells - 1; i >= from; i--) m68k_w16(entry(l, i + more), m68k_r16(entry(l, i)));
        for (int i = 0; i < more; i++) wr(entry(l, from + i), here);
        d.bottom += n;
    }
    wr(entry(l, cells + more), total);
    put_box(at(l) + DATA, d);
    measure(l, 1);
    redraw(l);
    return where;
}

static void delete(uint32_t l, int n, int where, int across)
{
    Box d = data(l);
    const int wide = d.right - d.left, high = d.bottom - d.top, low = across ? d.left : d.top, size = across ? wide : high;
    if (!n) { n = size; where = low; }
    else if (where < low || where >= low + size) return;
    if (n > low + size - where) n = low + size - where;
    if (n <= 0) return;
    int to = 0;
    for (int row = 0, old = 0; row < high; row++) for (int c = 0; c < wide; c++, old++) {
        const int gone = across ? c >= where - low && c < where - low + n : row >= where - low && row < where - low + n;
        if (gone) {
            const int from = start_of(l, old) , till = start_of(l, old + 1);
            keep_data(l, from, till);
            for (int i = old + 1; i <= wide * high; i++) m68k_w16(entry(l, i), m68k_r16(entry(l, i)) - (uint32_t)(till - from));
            continue;
        }
        m68k_w16(entry(l, to++), m68k_r16(entry(l, old)));
    }
    wr(entry(l, to), start_of(l, wide * high));
    resized(l, to);
    if (across) d.right -= n; else d.bottom -= n;
    put_box(at(l) + DATA, d);
    if (n == size) { const Box s = shown(l); put_box(at(l) + SHOWN, (Box){ d.top, d.left, d.top + s.bottom - s.top, d.left + s.right - s.left }); }
    measure(l, 1);
    redraw(l);
}

static void set_data(uint32_t l, Cell c, uint32_t from, int n, int after)
{
    const int i = index_of(l, c);
    if (i < 0 || n < 0) return;
    const int start = start_of(l, i) + (after ? start_of(l, i + 1) - start_of(l, i) : 0), end = start_of(l, i + 1), by = n - (end - start), cells = columns(l) * rows(l);
    const uint32_t h = m68k_r32(at(l) + CELLS), size = (uint32_t)start_of(l, cells);
    if (by > 0 && !mr_handle_resize(h, size + (uint32_t)by)) return;
    if (by > 0) for (uint32_t k = size; k-- > (uint32_t)end;) m68k_w8(at(h) + k + (uint32_t)by, m68k_r8(at(h) + k));
    if (by < 0) { for (uint32_t k = (uint32_t)end; k < size; k++) m68k_w8(at(h) + k - (uint32_t)-by, m68k_r8(at(h) + k)); mr_handle_resize(h, size - (uint32_t)-by); }
    for (int k = 0; k < n; k++) m68k_w8(at(h) + (uint32_t)(start + k), m68k_r8(from + (uint32_t)k));
    for (int k = i + 1; k <= cells; k++) m68k_w16(entry(l, k), m68k_r16(entry(l, k)) + (uint32_t)by);
    if (drawing(l) && in_box(shown(l), c)) on_cell(l, DRAW, c);
}

/* ---- selecting ---- */
static void choose(uint32_t l, Cell c, int on, int empty_too)
{
    const int i = index_of(l, c);
    if (i < 0 || is_selected(l, i) == on) return;
    if (!empty_too && start_of(l, i) == start_of(l, i + 1)) return;
    m68k_w16(entry(l, i), m68k_r16(entry(l, i)) ^ SELECTED);
    if (!drawing(l) || !m68k_r8(at(l) + ACTIVE) || !in_box(shown(l), c)) return;
    on_cell(l, HILITE, c);
}
static void choose_all(uint32_t l, Box b, Box except, int on, int empty_too)
{
    Cell c;
    for (c.v = b.top; c.v < b.bottom; c.v++) for (c.h = b.left; c.h < b.right; c.h++) if (!in_box(except, c)) choose(l, c, on, empty_too);
}
static int next_cell(uint32_t l, Cell *c, int across, int down)
{
    const Box d = data(l);
    if (across) c->h++;
    if (down && (!across || c->h >= d.right)) { c->v++; if (across) c->h = d.left; }
    return (across || down) && in_box(d, *c);
}
static int next_selected(uint32_t l, Cell *c)
{
    Cell k = *c;
    for (int i = index_of(l, k); i >= 0; i = next_cell(l, &k, 1, 1) ? index_of(l, k) : -1)
        if (is_selected(l, i)) { *c = k; return 1; }
    return 0;
}

static Cell cell_under(uint32_t l, int v, int h)        /* the one at a point, which may be past the last */
{
    const Box b = view(l), s = shown(l);
    return (Cell){ s.top + (v - b.top) / rd(at(l) + CELL_SIZE), s.left + (h - b.left) / rd(at(l) + CELL_SIZE + 2) };
}

static uint32_t ticks(void) { push32(0); mr_toolbox(0xA975); return pop32(); }
static uint32_t nearest(int a, int b) { const int q = a / b, r = 2 * (a % b); return (uint32_t)(q + (r > b || (r == b && q & 1))); }
/* Scrolling with the button held goes faster and faster. */
static void hold(uint32_t start, int scrolls) { while (still_down() && ticks() - start < 3 + nearest(9, scrolls)) {} }

static int in_part(uint32_t bar, int v, int h)
{
    push16(0); push32(bar); push32((uint32_t)v << 16 | ((uint32_t)h & 0xFFFF)); mr_toolbox(0xA966);     /* TestControl */
    return pops();
}
static void follow(uint32_t l)                  /* the bars */
{
    const Box s = shown(l);
    const uint32_t down = m68k_r32(at(l) + V_SCROLL), across = m68k_r32(at(l) + H_SCROLL);
    scroll(l, across ? value_of(across) - s.left : 0, down ? value_of(down) - s.top : 0);
}
static void click_bar(uint32_t l, uint32_t bar, int v, int h)
{
    const int part = in_part(bar, v, h), down = bar == m68k_r32(at(l) + V_SCROLL);
    if (part == 129) {
        push16(0); push32(bar); push32((uint32_t)v << 16 | ((uint32_t)h & 0xFFFF)); push32(0); mr_toolbox(0xA968);      /* TrackControl */
        pop16();
        follow(l);
        return;
    }
    if (!part) return;
    m68k_w32(at(bar) + 36, l);                  /* its refCon */
    const Box s = shown(l);
    const int page = (down ? s.bottom - s.top : s.right - s.left) - 1, by = part == 20 ? -1 : part == 21 ? 1 : part == 22 ? -page : page;
    push32(bar); push16(part < 22 ? part : 0); mr_toolbox(0xA95D);
    int scrolls = 0;
    do {
        if (scrolls) mouse(&v, &h);
        if (in_part(bar, v, h) != part) continue;
        const uint32_t start = ticks();
        scroll(l, down ? 0 : by, down ? by : 0);
        hold(start, ++scrolls);
    } while (still_down());
    push32(bar); push16(0); mr_toolbox(0xA95D);
}

static int click(uint32_t l, int v, int h, int modifiers)
{
    const Box b = view(l), none = { 0, 0, 0, 0 };
    if (v < b.top || v >= b.bottom || h < b.left || h >= b.right) {
        for (int k = 0; k < 2; k++) {
            const uint32_t bar = m68k_r32(at(l) + (k ? H_SCROLL : V_SCROLL));
            if (!bar) continue;
            const Box r = box_at(at(bar) + 8);
            if (v >= r.top && v < r.bottom && h >= r.left && h < r.right) { click_bar(l, bar, v, h); break; }
        }
        return 0;
    }
    const int flags = (int)m68k_r8(at(l) + SEL_FLAGS), empty_too = !(flags & NO_NIL_HILITE), many = !(flags & ONLY_ONE);
    const Cell first = cell_under(l, v, h), last = cell_at(at(l) + LAST_CLICK);
    const uint32_t now = ticks();
    const int twice = first.v == last.v && first.h == last.h && now - m68k_r32(at(l) + CLICK_TIME) < m68k_r32(0x2F0);
    put_cell(at(l) + LAST_CLICK, first);
    m68k_w32(at(l) + CLICK_TIME, now);
    put_cell(at(l) + CLICK_AT, (Cell){ v, h });
    const int command = modifiers & 0x100 && many, shift = modifiers & 0x200 && many && !command, drag = flags & EXTEND_DRAG && many && !shift && !command;
    const int was = index_of(l, first) >= 0 && is_selected(l, index_of(l, first)), on = command || ((shift || drag) && flags & USE_SENSE) ? !was : 1, one = !shift && !command && !drag;
    if (one ? !was : !shift && flags & NO_DISJOINT) choose_all(l, data(l), none, 0, empty_too);
    Box anchor = { first.v, first.h, first.v + 1, first.h + 1 }, old = anchor;
    if (shift && !(flags & NO_EXTEND)) {
        Cell c;
        Box d = data(l), got = { 32767, 32767, -32768, -32768 };
        for (c.v = d.top; c.v < d.bottom; c.v++) for (c.h = d.left; c.h < d.right; c.h++) if (is_selected(l, index_of(l, c))) {
            if (c.v < got.top) got.top = c.v;
            if (c.h < got.left) got.left = c.h;
            if (c.v >= got.bottom) got.bottom = c.v + 1;
            if (c.h >= got.right) got.right = c.h + 1;
        }
        if (got.bottom > got.top) {
            const int above = first.v < got.top || first.h < got.left || (first.v == got.top && first.h == got.left);
            anchor = above ? (Box){ got.bottom - 1, got.right - 1, got.bottom, got.right } : (Box){ got.top, got.left, got.top + 1, got.left + 1 };
            old = got;
        }
    }
    Cell before = { 32767, 32767 };
    for (int turns = 0, scrolls = 0;; turns++) {
        if (turns) {
            mouse(&v, &h);
            put_cell(at(l) + MOUSE_AT, (Cell){ v, h });
            if (!still_down()) break;
        }
        const uint32_t loop = m68k_r32(at(l) + CLICK_LOOP);
        if (loop) {
            const M68K saved = M;
            push16(0);
            mr_call(loop);
            const int go_on = m68k_r8(SP) != 0;
            M = saved;
            if (!go_on) break;
        }
        const int can = (int)m68k_r8(at(l) + FLAGS), down = !(can & AUTO_V) ? 0 : v <= b.top ? -1 : v >= b.bottom - 1, across = !(can & AUTO_H) ? 0 : h <= b.left ? -1 : h >= b.right - 1;
        if (turns && (down || across)) {
            const uint32_t start = ticks();
            scroll(l, across, down);
            hold(start, ++scrolls);
        }
        const int pv = v < b.top ? b.top : v >= b.bottom ? b.bottom - 1 : v, ph = h < b.left ? b.left : h >= b.right ? b.right - 1 : h;
        const Cell c = cell_under(l, pv, ph);
        if (!one) {
            const Box to = { anchor.top < c.v ? anchor.top : c.v, anchor.left < c.h ? anchor.left : c.h, anchor.bottom > c.v + 1 ? anchor.bottom : c.v + 1, anchor.right > c.h + 1 ? anchor.right : c.h + 1 };
            if (shift && !(flags & NO_RECT)) choose_all(l, old, to, !on, empty_too);
            choose_all(l, to, none, on, empty_too);
            old = to;
            if (flags & NO_RECT) anchor = (Box){ first.v, first.h, first.v + 1, first.h + 1 };
        }
        else if (c.v != before.v || c.h != before.h) {
            if (before.v != 32767) choose(l, before, 0, empty_too);
            choose(l, c, on, empty_too);
            before = c;
        }
    }
    return twice;
}

static void activate(uint32_t l, int on)
{
    if ((m68k_r8(at(l) + ACTIVE) != 0) == on || !drawing(l)) return;
    const Box s = shown(l);
    Cell c;
    for (c.v = s.top; c.v < s.bottom; c.v++) for (c.h = s.left; c.h < s.right; c.h++) {
        const int i = index_of(l, c);
        if (i >= 0 && is_selected(l, i)) on_cell(l, HILITE, c);
    }
    m68k_w8(at(l) + ACTIVE, (uint32_t)on);
    for (int k = 0; k < 2; k++) {
        const uint32_t bar = m68k_r32(at(l) + (k ? H_SCROLL : V_SCROLL));
        if (bar) light(l, bar);
    }
}

static int search(uint32_t l, uint32_t wanted, int n, uint32_t proc, Cell *c)
{
    Cell k = *c;
    for (int i = index_of(l, k); i >= 0; i = next_cell(l, &k, 1, 1) ? index_of(l, k) : -1) {
        const int from = start_of(l, i), size = start_of(l, i + 1) - from;
        const uint32_t h = m68k_r32(at(l) + CELLS);
        push16(0); push32(at(h) + (uint32_t)from); push32(wanted); push16(size); push16(n);
        if (proc) mr_call(proc);
        else { push16(12); mr_toolbox(0xA9ED); }                                /* IUMagIDString */
        if (!pop16()) { *c = k; return 1; }
    }
    return 0;
}

static int list_call(int selector)
{
    switch (selector) {
    case 0: { const uint32_t l = pop32(); activate(l, pop16() >> 8 != 0); return 1; }
    case 4: case 8: { const uint32_t l = pop32(); const int where = pops(), n = pops(); wr(SP, add(l, n, where, selector == 4)); return 1; }
    case 12: case 88: { const uint32_t l = pop32(); const Cell c = pop_cell(); const int n = pops(); set_data(l, c, pop32(), n, selector == 12); return 1; }
    case 16: {
        const uint32_t l = pop32();
        Cell c = { data(l).top, data(l).left };
        if (next_selected(l, &c) && !in_box(shown(l), c)) scroll(l, c.h - shown(l).left, c.v - shown(l).top);
        return 1;
    }
    case 20: { const uint32_t l = pop32(); set_cell_size(l, pop_cell()); measure(l, 0); return 1; }
    case 24: { const uint32_t l = pop32(); const int modifiers = pops(), v = pops(), h = pops(); set_port(m68k_r32(at(l) + PORT)); result(click(l, v, h, modifiers)); return 1; }
    case 28: { const uint32_t l = pop32(); set_data(l, pop_cell(), 0, 0, 0); return 1; }
    case 32: case 36: { const uint32_t l = pop32(); const int where = pops(); delete(l, pops(), where, selector == 32); return 1; }
    case 40: { const uint32_t l = pop32(); if (l) close_list(l); return 1; }
    case 44: {
        const uint32_t l = pop32();
        const int on = pop16() >> 8 != 0;
        m68k_w8(at(l) + FLAGS, (m68k_r8(at(l) + FLAGS) & ~(uint32_t)NOT_DRAWING) | (on ? 0 : NOT_DRAWING));
        for (int k = 0; on && k < 2; k++) {
            const uint32_t bar = m68k_r32(at(l) + (k ? H_SCROLL : V_SCROLL));
            if (bar && m68k_r8(at(l) + ACTIVE)) call1(0xA957, bar);
        }
        if (on) measure(l, 1);
        return 1;
    }
    case 48: { const uint32_t l = pop32(); const Cell c = pop_cell(); if (drawing(l) && in_box(shown(l), c)) on_cell(l, DRAW, c); return 1; }
    case 52: {
        const uint32_t l = pop32();
        const int i = index_of(l, pop_cell());
        const uint32_t n = pop32(), from = pop32();
        wr(from, i < 0 ? -1 : start_of(l, i)); wr(n, i < 0 ? -1 : start_of(l, i + 1) - start_of(l, i));
        return 1;
    }
    case 56: {
        const uint32_t l = pop32();
        const int i = index_of(l, pop_cell());
        const uint32_t size = pop32(), to = pop32();
        if (i < 0) return 1;
        int n = start_of(l, i + 1) - start_of(l, i);
        if (n > rd(size)) n = rd(size);
        for (int k = 0; k < n; k++) m68k_w8(to + (uint32_t)k, m68k_r8(at(m68k_r32(at(l) + CELLS)) + (uint32_t)(start_of(l, i) + k)));
        wr(size, n);
        return 1;
    }
    case 60: {
        const uint32_t l = pop32(), where = pop32();
        const int next = pop16() >> 8 != 0;
        Cell c = cell_at(where);
        const int i = index_of(l, c), yes = next ? next_selected(l, &c) : i >= 0 && is_selected(l, i);
        if (next && yes) put_cell(where, c);
        result(yes);
        return 1;
    }
    case 64: { const uint32_t l = pop32(); m68k_w32(SP, m68k_r32(at(l) + LAST_CLICK)); return 1; }
    case 68: {
        const int down = pop16() >> 8 != 0, across = pop16() >> 8 != 0, grow = pop16() >> 8 != 0, draw = pop16() >> 8 != 0;
        const uint32_t window = pop32();
        const int proc = pops();
        const Cell size = pop_cell();
        const uint32_t d = pop32(), v = pop32();
        m68k_w32(SP, new_list(box_at(v), box_at(d), size, proc, window, draw, grow, across, down));
        return 1;
    }
    case 72: {
        const uint32_t l = pop32(), where = pop32();
        const int down = pop16() >> 8 != 0, across = pop16() >> 8 != 0;
        Cell c = cell_at(where);
        const int yes = next_cell(l, &c, across, down);
        if (yes) put_cell(where, c);
        result(yes);
        return 1;
    }
    case 76: { const uint32_t l = pop32(); const Cell c = pop_cell(); put_box(pop32(), cell_box(l, c)); return 1; }
    case 80: { const uint32_t l = pop32(); const int down = pops(); scroll(l, pops(), down); return 1; }
    case 84: {
        const uint32_t l = pop32(), where = pop32(), proc = pop32();
        const int n = pops();
        const uint32_t wanted = pop32();
        Cell c = cell_at(where);
        const int yes = search(l, wanted, n, proc, &c);
        if (yes) put_cell(where, c);
        result(yes);
        return 1;
    }
    case 92: { const uint32_t l = pop32(); const Cell c = pop_cell(); choose(l, c, pop16() >> 8 != 0, !(m68k_r8(at(l) + SEL_FLAGS) & NO_NIL_HILITE)); return 1; }
    case 96: {
        const uint32_t l = pop32();
        const int high = pops(), wide = pops();
        Box v = view(l);
        const Box old = v;
        v.bottom = v.top + high; v.right = v.left + wide;
        put_box(at(l) + VIEW, v);
        const uint32_t down = m68k_r32(at(l) + V_SCROLL), across = m68k_r32(at(l) + H_SCROLL);
        const uint32_t port = the_port();
        set_port(m68k_r32(at(l) + PORT));
        if (m68k_r8(at(l) + FLAGS) & GROWS) for (int k = 0; k < 2; k++) {       /* all around the size box */
            SP -= 8;
            put_box(SP, k ? (Box){ old.bottom, old.left - 1, old.bottom + BAR, old.right + BAR + 1 } : (Box){ old.top - 1, old.right, old.bottom + BAR + 1, old.right + BAR });
            call1(0xA8A3, SP);
            call1(0xA928, SP);                                                  /* InvalRect */
            SP += 8;
        }
        for (int k = 1; k >= 0; k--) {
            const uint32_t bar = k ? across : down;
            if (!bar) continue;
            call1(0xA958, bar);                                                 /* HideControl */
            put_box(at(bar) + 8, strip(v, k));
            call1(0xA957, bar);                                                 /* ShowControl */
        }
        const Box was = shown(l);
        measure(l, 1);
        if (shown(l).top != was.top || shown(l).left != was.left) call1(0xA928, at(l) + VIEW);          /* other cells show now */
        for (int k = 0; k < 2; k++) if (!k || across || !drawing(l)) {
            SP -= 8;
            put_box(SP, strip(v, k));
            call1(0xA92A, SP);                                                  /* ValidRect */
            SP += 8;
        }
        set_port(port);
        return 1;
    }
    case 100: { const uint32_t l = pop32(); update(l, pop32()); return 1; }
    default: return 0;
    }
}

int lm_trap(uint16_t word)
{
    if ((word & ~0x0400) != 0xA9E7) return 0;
    const uint32_t ret = m68k_r32(SP), sp = SP;
    if (word & 0x0400) SP += 4;
    const uint32_t port = the_port();
    if (!list_call(pops())) { SP = sp; return 0; }
    if (the_port() != port) set_port(port);
    if (word & 0x0400) { SP -= 4; m68k_w32(SP, ret); }
    return 1;
}
