/* dialogs.c - the Dialog Manager and TETextBox (see dialogs.h).
 *
 * The form of dialogs and item lists is Inside Macintosh's; how they look and behave was
 * worked out from a Quadra's ROM and is compared with it by tools/rom_check.py. */
#include "guest.h"
#include "macrecomp/dialogs.h"

#include <stdlib.h>
#include <string.h>

enum { KIND = 108, VISIBLE = 110, ITEMS = 156, TEXT = 160, EDIT_FIELD = 164, DEFAULT = 168, RECORD = 170, DIALOG_KIND = 2 };
enum { DA_STRINGS = 0xAA0, DLG_FONT = 0xAFA, MBAR_HEIGHT = 0xBAA, DA_BEEPER = 0xA9C, ALERT_COUNT = 0xA9A, ALERT_NUMBER = 0xA98 };
enum { HANDLE = 0, BOX = 4, TYPE = 12, LENGTH = 13 };                           /* an item */
enum { USER = 0, CONTROL = 4, STATIC_TEXT = 8, EDIT_TEXT = 16, ICON = 32, PICTURE = 64, DISABLED = 128 };
enum { TE_DEST = 0, TE_VIEW = 8, TE_HEIGHT = 24, TE_SEL = 32, TE_LENGTH = 60, TE_TEXT = 62, TE_FONT = 74, TE_FACE = 76, TE_MODE = 78, TE_SIZE = 80 };
enum { T_DLOG = 0x444C4F47, T_DITL = 0x4449544C, T_ALRT = 0x414C5254, T_ICON = 0x49434F4E, T_PICT = 0x50494354, T_DCTB = 0x64637462, T_ICTB = 0x69637462, T_ACTB = 0x61637462, T_CICN = 0x6369636E };
enum { FAR_OFF = 16384 };                       /* a hidden item is that much to the right */
enum { MOUSE_DOWN = 1, KEY_DOWN = 3, AUTO_KEY = 5, UPDATE = 6, ACTIVATE = 8 };

static uint32_t deref(uint32_t h) { return m68k_r32(h); }

/* ---- text in a box ---- */
/* Draws text in the port's font, broken into lines at spaces. The ROM's TETextBox keeps a
 * column free on the left, and centres a line with the spaces after it. */
static void text_box(const uint8_t *s, int n, Box b, Box seen, int just)
{
    SP -= 8;
    const uint32_t info = SP;
    call1(0xA88B, info);                                                        /* GetFontInfo */
    const int ascent = rd(info), height = rd(info) + rd(info + 2) + rd(info + 6);
    SP += 8;
    on_box(0xA8A3, seen);                                                          /* EraseRect */
    const uint32_t clip = m68k_r32(the_port() + CLIP_RGN), kept = new_rgn(), r = new_rgn();
    copy(clip, kept);
    rect_rgn(r, seen.top, seen.left, seen.bottom, seen.right);
    sect(clip, r, clip);
    const int mode = rd(the_port() + 72);
    push16(1); mr_toolbox(0xA889);              /* TextMode(srcOr) */
    int width[256];
    for (int c = 0; c < 256; c++) width[c] = -1;
    const int room = b.right - b.left - 1;
    int base = b.top + ascent;
    for (int at = 0; at < n && base - ascent < b.bottom; base += height) {
        int end = at, space = -1, w = 0;
        while (end < n && s[end] != 13) {
            const int c = s[end];
            if (width[c] < 0) { push16(0); push16(c); mr_toolbox(0xA88D); width[c] = pops(); }          /* CharWidth */
            if (w + width[c] > room && c != ' ') break;
            w += width[c];
            end++;
            if (c == ' ') space = end;
        }
        if (end < n && s[end] != 13 && space > at) end = space;
        int shown = end, full = 0;
        while (shown > at && s[shown - 1] == ' ') shown--;
        for (int i = at; i < end; i++) full += width[s[i]];
        w = end == n ? full : 0;
        if (!w) for (int i = at; i < shown; i++) w += width[s[i]];
        const int left = just == 1 ? b.left + ((b.right - b.left - full + 1) >> 1) : just == -1 ? b.right - w : b.left + 1;
        if (shown > at) {
            const uint32_t sp = SP, room_for = (uint32_t)(shown - at + 1) & ~1u;
            SP -= room_for;
            const uint32_t text = SP;
            for (int i = at; i < shown; i++) m68k_w8(text + (uint32_t)(i - at), s[i]);
            push16(left); push16(base); mr_toolbox(0xA893);
            push32(text); push16(0); push16(shown - at); mr_toolbox(0xA885);    /* DrawText */
            SP = sp;
        }
        at = end < n && s[end] == 13 ? end + 1 : end;
    }
    push16(mode); mr_toolbox(0xA889);
    copy(kept, clip);
    dispose_rgn(kept); dispose_rgn(r);
}

static void text_box_trap(void)
{
    const int just = pops();
    const uint32_t r = pop32();
    const int32_t n = (int32_t)pop32();
    const uint32_t text = pop32();
    uint8_t *s = malloc((size_t)(n > 0 ? n : 0) + 1);
    if (!s) return;
    for (int32_t i = 0; i < n; i++) s[i] = (uint8_t)m68k_r8(text + (uint32_t)i);
    text_box(s, n > 0 ? (int)n : 0, box_at(r), box_at(r), just);
    free(s);
}

/* ---- items ---- */
static uint32_t list_of(uint32_t d) { return m68k_r32(d + ITEMS); }
static int count(uint32_t d) { const uint32_t h = list_of(d); return h ? rd(deref(h)) + 1 : 0; }
static uint32_t after(uint32_t item) { return item + 14 + ((m68k_r8(item + LENGTH) + 1) & ~1u); }
static uint32_t item_at(uint32_t d, int n)      /* 0 if there is none */
{
    if (n < 1 || n > count(d)) return 0;
    uint32_t at = deref(list_of(d)) + 2;
    while (--n) at = after(at);
    return at;
}
static int type(uint32_t item) { return (int)m68k_r8(item + TYPE); }
static int is_user(int t) { return !(t & ~DISABLED); }
static void put_box(uint32_t at, Box b) { wr(at, b.top); wr(at + 2, b.left); wr(at + 4, b.bottom); wr(at + 6, b.right); }
static int hidden(Box b) { return b.left > 8192; }
static int overlap(Box a, Box b) { return a.top < b.bottom && b.top < a.bottom && a.left < b.right && b.left < a.right; }

/* Static text with ^0 to ^3 replaced by what ParamText was given. */
static uint8_t *filled_in(uint32_t h, int *n)
{
    const int size = (int)mr_handle_size(h);
    int room = size + 1;
    for (int i = 0; i < size; i++) if (m68k_r8(deref(h) + (uint32_t)i) == '^') room += 256;
    uint8_t *s = malloc((size_t)room);
    *n = 0;
    if (!s) return NULL;
    for (int i = 0; i < size; i++) {
        const int c = (int)m68k_r8(deref(h) + (uint32_t)i), k = i + 1 < size ? (int)m68k_r8(deref(h) + (uint32_t)i + 1) - '0' : -1;
        const uint32_t with = c == '^' && k >= 0 && k < 4 ? m68k_r32(DA_STRINGS + 4 * (uint32_t)k) : 0;
        if (!with) { s[(*n)++] = (uint8_t)c; continue; }
        const int m = (int)m68k_r8(deref(with));
        for (int j = 1; j <= m; j++) s[(*n)++] = (uint8_t)m68k_r8(deref(with) + (uint32_t)j);
        i++;
    }
    return s;
}

static Box edit_box(uint32_t d, Box b)          /* one line of editable text scrolls, in twice the width */
{
    const uint32_t text = m68k_r32(d + TEXT);
    if (text && b.bottom - b.top < 2 * rd(deref(text) + TE_HEIGHT)) b.right += b.right - b.left;
    return b;
}
static void draw_text_item(uint32_t d, int i)
{
    const uint32_t item = item_at(d, i), h = m68k_r32(item);
    const Box b = box_at(item + BOX);
    const int edit = type(item) & EDIT_TEXT;
    int n = 0;
    uint8_t *s = NULL;
    if (h && edit) {
        n = (int)mr_handle_size(h);
        s = malloc((size_t)n + 1);
        for (int k = 0; s && k < n; k++) s[k] = (uint8_t)m68k_r8(deref(h) + (uint32_t)k);
    }
    else if (h) s = filled_in(h, &n);
    if (s) text_box(s, n, i == rd(d + EDIT_FIELD) + 1 ? edit_box(d, b) : b, b, 0);
    free(s);
    if (edit) { mr_toolbox(0xA89E); frame(larger(b, 3)); }
}

static void draw_item(uint32_t d, int i)
{
    const uint32_t item = item_at(d, i), h = m68k_r32(item);
    const int t = type(item) & ~DISABLED;
    const Box b = box_at(item + BOX);
    if (t & CONTROL || hidden(b)) return;
    if (t & (STATIC_TEXT | EDIT_TEXT)) {
        if (overlap(b, box_at(d + PORT_RECT))) draw_text_item(d, i);
        return;
    }
    if (!h) return;
    if (is_user(t)) {
        const M68K saved = M;
        push32(d); push16(i);
        mr_call(h);
        M = saved;
        return;
    }
    SP -= 8;
    put_box(SP, b);
    const uint32_t r = SP;
    if (t & ICON) {
        if (mr_handle_size(h) > 128) { push32(r); push32(h); mr_toolbox(0xAA1F); }      /* PlotCIcon */
        else { push32(r); push32(h); mr_toolbox(0xA94B); }
    }
    else if (t & PICTURE) { push32(h); push32(r); mr_toolbox(0xA8F6); }
    SP = r + 8;
}

/* ---- the text being edited ---- */
static int next_edit(uint32_t d, int i)         /* the editable item after this one that can be seen, 0 if none */
{
    const int n = count(d);
    for (int k = 0; k < n; k++) {
        i = i % n + 1;
        if (type(item_at(d, i)) & EDIT_TEXT && overlap(box_at(item_at(d, i) + BOX), box_at(d + PORT_RECT))) return i;
    }
    return 0;
}
static void edit_item(uint32_t d, int i)
{
    const int was = rd(d + EDIT_FIELD) + 1;
    const uint32_t item = item_at(d, i), text = m68k_r32(d + TEXT);
    if (!item || !text || i == was) return;
    if (was > 0) call1(0xA9D9, text);                                           /* TEDeactivate */
    const uint32_t te = deref(text), h = m68k_r32(item);
    const Box b = box_at(item + BOX);
    put_box(te + TE_VIEW, b);
    put_box(te + TE_DEST, edit_box(d, b));
    m68k_w32(te + TE_TEXT, h);
    wr(te + TE_LENGTH, (int)mr_handle_size(h));
    m68k_w32(te + TE_SEL, 0);
    call1(0xA9D0, text);                                                        /* TECalText */
    wr(d + EDIT_FIELD, i - 1);
}
static void first_edit(uint32_t d) { if (rd(d + EDIT_FIELD) < 0) edit_item(d, next_edit(d, 0)); }
static void activate(uint32_t d, int on) { call1(on ? 0xA9D8 : 0xA9D9, m68k_r32(d + TEXT)); }
static void select_text(uint32_t d, int from, int to)
{
    push32((uint32_t)from); push32((uint32_t)to); push32(m68k_r32(d + TEXT)); mr_toolbox(0xA9D1);       /* TESetSelect */
}

static void draw_dialog(uint32_t d, uint32_t region)
{
    const uint32_t port = the_port();
    set_port(d);
    if (region) call2(0xA953, d, region); else call1(0xA969, d);                /* UpdtControl, DrawControls */
    first_edit(d);
    const int n = count(d);
    for (int i = 1; i <= n; i++) {
        if (region) {
            SP -= 8;
            const uint32_t r = SP;
            Box b = box_at(item_at(d, i) + BOX);
            put_box(r, type(item_at(d, i)) & EDIT_TEXT ? larger(b, 3) : b);
            push16(0); push32(r); push32(region); mr_toolbox(0xA8E9);           /* RectInRgn */
            const int in = pop16() >> 8;
            SP = r + 8;
            if (!in) continue;
        }
        draw_item(d, i);
    }
    set_port(port);
}

/* ---- making and closing ---- */
static uint32_t copy_handle(const uint8_t *s, int n)
{
    const uint32_t h = mr_handle_new((uint32_t)n);
    if (h) for (int i = 0; i < n; i++) m68k_w8(deref(h) + (uint32_t)i, s[i]);
    return h;
}

static void make_item(uint32_t d, int i)
{
    const uint32_t item = item_at(d, i);
    const int t = type(item), n = (int)m68k_r8(item + LENGTH);
    Box b = box_at(item + BOX);
    uint8_t s[256];
    s[0] = (uint8_t)n;
    for (int k = 0; k < n; k++) s[k + 1] = (uint8_t)m68k_r8(item + 14 + (uint32_t)k);
    const int id = (int16_t)(s[1] << 8 | s[2]);
    uint32_t h = 0;
    if (t & CONTROL) {
        if ((t & 3) == 3) {
            push32(0); push16(id); push32(d); mr_toolbox(0xA9BE);               /* GetNewControl */
            h = pop32();
            if (h) {
                const Box c = box_at(deref(h) + 8);
                if (c.top != b.top || c.left != b.left) { push32(h); push16(b.left); push16(b.top); mr_toolbox(0xA959); }       /* MoveControl */
            }
        } else {
            SP -= 264;
            const uint32_t r = SP, title = SP + 8;
            put_box(r, b);
            for (int k = 0; k <= n; k++) m68k_w8(title + (uint32_t)k, s[k]);
            push32(0); push32(d); push32(r); push32(title); push16(0x100); push16(0); push16(0); push16(1); push16(t & 3); push32(0);
            mr_toolbox(0xA954);                                                 /* NewControl */
            h = pop32();
            SP = r + 264;
        }
    }
    else if (t & (STATIC_TEXT | EDIT_TEXT)) h = copy_handle(s + 1, n);
    else if (t & ICON) {
        if (screen_depth() > 2) { push32(0); push16(id); mr_toolbox(0xAA1E); h = pop32(); }     /* GetCIcon */
        if (!h) { push32(0); push16(id); mr_toolbox(0xA9BB); h = pop32(); }     /* GetIcon */
    }
    else if (t & PICTURE) { push32(0); push16(id); mr_toolbox(0xA9BC); h = pop32(); }   /* GetPicture */
    m68k_w32(item_at(d, i), h);
    if (t & CONTROL) call1(0xA92A, item_at(d, i) + BOX);                        /* ValidRect: it has been */
}

static uint32_t new_dialog(uint32_t d, Box r, uint32_t title, int show, int proc, uint32_t behind, int go_away, uint32_t ref_con, uint32_t items, int colour, uint32_t table)
{
    if (!d && !(d = mr_pointer_new(RECORD))) return 0;
    SP -= 8;
    const uint32_t box = SP;
    put_box(box, r);
    push32(0); push32(d); push32(box); push32(title); push16(show ? 0x100 : 0); push16(proc); push32(behind); push16(go_away ? 0x100 : 0); push32(ref_con);
    mr_toolbox(colour ? 0xAA45 : 0xA913);
    SP = box + 8;
    const uint32_t port = the_port();
    if (table) call2(0xAA41, d, table);                                         /* SetWinColor */
    set_port(d);
    push16(rd(DLG_FONT)); mr_toolbox(0xA887);
    wr(d + KIND, DIALOG_KIND);
    push32(0); push32(d + PORT_RECT); push32(d + PORT_RECT); mr_toolbox(0xA9D2);        /* TENew */
    const uint32_t text = pop32();
    if (text) {
        if (m68k_r32(deref(text) + TE_TEXT)) mr_handle_dispose(m68k_r32(deref(text) + TE_TEXT));
        m68k_w32(deref(text) + TE_TEXT, 0);
    }
    m68k_w32(d + TEXT, text);
    wr(d + EDIT_FIELD, -1); wr(d + DEFAULT, 1);
    m68k_w32(d + ITEMS, items);
    const int n = count(d);
    if (show) call1(0xA928, d + PORT_RECT);                                     /* InvalRect: all is yet to be drawn */
    for (int i = 1; i <= n; i++) make_item(d, i);
    set_port(port);
    return d;
}

static void close_dialog(uint32_t d)
{
    const int n = count(d);
    for (int i = 1; i <= n; i++) {
        const uint32_t item = item_at(d, i), h = m68k_r32(item);
        if (!h || type(item) & CONTROL || is_user(type(item))) continue;
        if (type(item) & (STATIC_TEXT | EDIT_TEXT)) { mr_handle_dispose(h); m68k_w32(item, 0); }
    }
    const uint32_t text = m68k_r32(d + TEXT);
    if (text) {
        m68k_w32(deref(text) + TE_TEXT, mr_handle_new(0));
        call1(0xA9CD, text);                                                    /* TEDispose */
        m68k_w32(d + TEXT, 0);
    }
    call1(0xA92D, d);                                                           /* CloseWindow */
}

static Box placed(Box r, int position)          /* a template may say where on the screen: in the middle, or a bit higher for alerts */
{
    const int alert = position == 0x300A || position == (int16_t)0xB00A || position == 0x700A;
    if (!alert && position != 0x280A && position != (int16_t)0xA80A && position != 0x680A) return r;
    const Box s = box_at(screen_bounds());
    const int w = r.right - r.left, h = r.bottom - r.top, bar = rd(MBAR_HEIGHT), top = s.top + bar + (s.bottom - s.top - bar - h) / (alert ? 5 : 2), left = s.left + (s.right - s.left - w) / 2;
    return (Box){ top, left, top + h, left + w };
}

static uint32_t copied_items(int id)            /* a copy of a DITL: dialogs write into theirs */
{
    const uint32_t from = mr_resource(T_DITL, id), size = from ? mr_handle_size(from) : 0, to = from ? mr_handle_new(size) : 0;
    if (to) for (uint32_t i = 0; i < size; i++) m68k_w8(deref(to) + i, m68k_r8(deref(from) + i));
    return to;
}

static int from_template(void)                  /* GetNewDialog(id, storage, behind) */
{
    const uint32_t behind = m68k_r32(SP), storage = m68k_r32(SP + 4);
    const int id = rd(SP + 8);
    const uint32_t h = mr_resource(T_DLOG, id);
    if (mr_resource(T_ICTB, id)) return 0;      /* items in colours or other fonts: not here */
    SP += 10;
    m68k_w32(SP, 0);
    if (!h) return 1;
    const uint32_t at = deref(h), size = mr_handle_size(h), n = m68k_r8(at + 20), items = copied_items(rd(at + 18));
    if (!items) return 1;
    const uint32_t more = 20 + ((n + 2) & ~1u);
    const Box r = placed(box_at(at), size >= more + 2 ? rd(at + more) : 0);
    const int proc = rd(at + 8), show = m68k_r8(at + 10) != 0, go_away = m68k_r8(at + 12) != 0;
    const uint32_t ref_con = m68k_r32(at + 14), table = mr_resource(T_DCTB, id), sp = SP;
    SP -= 256;
    for (uint32_t i = 0; i <= n; i++) m68k_w8(SP + i, m68k_r8(at + 20 + i));
    const uint32_t d = new_dialog(storage, r, SP, show, proc, behind, go_away, ref_con, items, table != 0, table && rd(deref(table) + 6) >= 0 ? table : 0);
    SP = sp;
    m68k_w32(SP, d);
    return 1;
}

/* ---- events ---- */
static uint32_t front(void) { push32(0); mr_toolbox(0xA924); return pop32(); }

static int is_dialog_event(uint32_t event)
{
    const int what = rd(event);
    if (what == UPDATE || what == ACTIVATE) return rd(m68k_r32(event + 2) + KIND) == DIALOG_KIND;
    const uint32_t d = front();
    if (!d || rd(d + KIND) != DIALOG_KIND) return 0;
    if (rd(d + EDIT_FIELD) >= 0) call1(0xA9DA, m68k_r32(d + TEXT));             /* TEIdle */
    if (what != MOUSE_DOWN) return 1;
    SP -= 4;
    const uint32_t out = SP;
    push16(0); push32(m68k_r32(event + 10)); push32(out); mr_toolbox(0xA92C);   /* FindWindow */
    const int part = pops();
    const uint32_t in = m68k_r32(out);
    SP = out + 4;
    return part == 3 && in == d;
}

static int find_item(uint32_t d, int v, int h)  /* from 1, 0 if none */
{
    const int n = count(d);
    for (int i = 1; i <= n; i++) {
        const Box b = box_at(item_at(d, i) + BOX);
        if (v >= b.top && v < b.bottom && h >= b.left && h < b.right) return i;
    }
    return 0;
}

static int dialog_select(uint32_t event, uint32_t dialog_out, uint32_t item_out)
{
    uint32_t d = front();
    const uint32_t port = the_port();
    int hit = 0, item = 0;
    if (rd(event) != UPDATE && rd(event) != ACTIVATE && d) { set_port(d); first_edit(d); set_port(port); }
    switch (rd(event)) {
    case MOUSE_DOWN: {
        if (!d) break;
        const int v = rd(event + 10) + rd(bounds(d)), h = rd(event + 12) + rd(bounds(d) + 2);
        item = find_item(d, v, h);
        if (!item) break;
        const int t = type(item_at(d, item));
        if (t & CONTROL) {
            const uint32_t c = m68k_r32(item_at(d, item));
            if (!c || m68k_r8(deref(c) + 17) == 255) break;
            set_port(d);
            push16(0); push32(c); push32((uint32_t)v << 16 | ((uint32_t)h & 0xFFFF)); push32(m68k_r32(deref(c) + 32)); mr_toolbox(0xA968);      /* TrackControl */
            const int part = pops();
            set_port(port);
            if (!part) break;
        }
        else if (t & EDIT_TEXT) {
            set_port(d);
            if (rd(d + EDIT_FIELD) != item - 1) { edit_item(d, item); activate(d, 1); }
            push32((uint32_t)v << 16 | ((uint32_t)h & 0xFFFF)); push16(m68k_r16(event + 14) & 0x200 ? 0x100 : 0); push32(m68k_r32(d + TEXT)); mr_toolbox(0xA9D4);   /* TEClick */
            set_port(port);
        }
        hit = !(t & DISABLED);
        break;
    }
    case KEY_DOWN: case AUTO_KEY: {
        if (!d || rd(d + EDIT_FIELD) < 0) break;
        item = rd(d + EDIT_FIELD) + 1;
        const int c = (int)m68k_r16(event + 4) & 0xFF;
        set_port(d);
        const int next = next_edit(d, item), to = next == item ? 0 : next;
        if (c != 9) { push16(c); push32(m68k_r32(d + TEXT)); mr_toolbox(0xA9DC); }      /* TEKey */
        else if (to) { edit_item(d, item = to); select_text(d, 0, 32767); activate(d, 1); }
        set_port(port);
        hit = !(type(item_at(d, item)) & DISABLED) && (c != 9 || to);
        break;
    }
    case UPDATE:
        d = m68k_r32(event + 2);
        set_port(d);
        call1(0xA922, d);
        draw_dialog(d, 0);
        if (rd(d + EDIT_FIELD) >= 0) { push32(d + PORT_RECT); push32(m68k_r32(d + TEXT)); mr_toolbox(0xA9D3); }        /* TEUpdate */
        call1(0xA923, d);
        set_port(port);
        break;
    case ACTIVATE:
        d = m68k_r32(event + 2);
        set_port(d);
        first_edit(d);
        if (rd(d + EDIT_FIELD) >= 0) activate(d, m68k_r16(event + 14) & 1);
        set_port(port);
        break;
    default: break;
    }
    if (d) { m68k_w32(dialog_out, d); wr(item_out, hit ? item : -1); }
    return hit;
}

static int press_default(uint32_t d, uint32_t item_out)         /* Return and Enter */
{
    const int i = rd(d + DEFAULT);
    const uint32_t item = item_at(d, i), c = item ? m68k_r32(item) : 0;
    if (!item || (type(item) & (DISABLED | CONTROL | 3)) != CONTROL) return 0;
    if (!c || !m68k_r8(deref(c) + 16) || m68k_r8(deref(c) + 17) >= 254) return 0;
    push32(c); push16(10); mr_toolbox(0xA95D);                                  /* HiliteControl */
    pause(8);
    push32(c); push16(0); mr_toolbox(0xA95D);
    wr(item_out, i);
    return 1;
}

static void beep(int n)
{
    const uint32_t proc = m68k_r32(DA_BEEPER);
    if (!proc) return;
    const M68K saved = M;
    push16(n);
    mr_call(proc);
    M = saved;
}

static void modal_dialog(uint32_t filter, uint32_t item_out)
{
    const uint32_t d = front();
    if (!d || (rd(d + KIND) != DIALOG_KIND && rd(d + KIND) >= 0)) { wr(item_out, -1); return; }
    m68k_w8(d + 113, 0xC4);                     /* spareFlag: a modal dialog's */
    first_edit(d);
    SP -= 20;
    const uint32_t event = SP, dialog_out = SP + 16;
    for (;;) {
        if (rd(d + EDIT_FIELD) >= 0) call1(0xA9DA, m68k_r32(d + TEXT));
        push16(0); push16(0x17E); push32(event); mr_toolbox(0xA970);            /* GetNextEvent: mouse, keys, update, activate */
        pop16();
        if (filter) {
            push16(0); push32(d); push32(event); push32(item_out);
            mr_call(filter);
            if (pop16() >> 8) break;
        }
        else if (rd(event) == KEY_DOWN || rd(event) == AUTO_KEY) {
            const int c = (int)m68k_r16(event + 4) & 0xFF;
            if ((c == 13 || c == 3) && press_default(d, item_out)) break;
        }
        if (rd(event) == MOUSE_DOWN) {
            SP -= 4;
            const uint32_t out = SP;
            push16(0); push32(m68k_r32(event + 10)); push32(out); mr_toolbox(0xA92C);
            const int part = pops();
            const uint32_t in = m68k_r32(out);
            SP = out + 4;
            if (part != 1 && (part != 3 || in != d)) { beep(1); continue; }
        }
        if (is_dialog_event(event) && dialog_select(event, dialog_out, item_out)) break;
    }
    SP = event + 20;
}

/* ---- alerts ---- */
static void extras(uint32_t d, int icon)         /* an alert's icon and the ring around its default button */
{
    if (icon >= 0) {
        push32(0); push16(icon); mr_toolbox(0xA9BB);
        const uint32_t picture = pop32();
        SP -= 8;
        put_box(SP, (Box){ 10, 20, 42, 52 });
        if (picture) call2(0xA94B, SP, picture);
        SP += 8;
    }
    const uint32_t item = item_at(d, rd(d + DEFAULT));
    if (item && type(item) & CONTROL) {
        const Box b = larger(box_at(item + BOX), 4);
        push16(3); push16(3); mr_toolbox(0xA89B);
        SP -= 8;
        put_box(SP, b);
        push32(SP); push16(16); push16(16); mr_toolbox(0xA8B0);                 /* FrameRoundRect */
        SP += 8;
        mr_toolbox(0xA89E);
    }
}

static int alert(int id, uint32_t filter, int icon)
{
    const uint32_t h = mr_resource(T_ALRT, id);
    if (!h) return -1;
    if (rd(ALERT_NUMBER) != id) { wr(ALERT_NUMBER, id); wr(ALERT_COUNT, 0); }
    const uint32_t at = deref(h);
    const int stage = rd(ALERT_COUNT) > 3 ? 3 : rd(ALERT_COUNT), what = (int)(m68k_r16(at + 10) >> (4 * stage)) & 15;
    wr(ALERT_COUNT, stage < 3 ? stage + 1 : 3);
    const int which = rd(at + 8);
    const Box r = placed(box_at(at), mr_handle_size(h) >= 14 ? rd(at + 12) : 0);
    beep(what & 3);
    if (!(what & 4)) return -1;
    const uint32_t items = copied_items(which), table = mr_resource(T_ACTB, id);
    if (!items) return -1;
    push16(0);
    const uint32_t title = SP, sp = SP + 2;
    const uint32_t d = new_dialog(0, r, title, 0, 1, 0xFFFFFFFF, 0, 0, items, table != 0, table && rd(deref(table) + 6) >= 0 ? table : 0);
    const uint32_t port = the_port();
    wr(d + DEFAULT, what & 8 ? 2 : 1);
    call1(0xA915, d);                                                           /* ShowWindow */
    set_port(d);
    call1(0xA969, d);                                                           /* DrawControls; the rest at the update */
    for (int i = 1, n = count(d); i <= n; i++) if (type(item_at(d, i)) & CONTROL) call1(0xA92A, item_at(d, i) + BOX);          /* ValidRect */
    extras(d, icon);
    push16(0);
    const uint32_t out = SP;
    push32(filter); push32(out); mr_toolbox(0xA991);                            /* ModalDialog */
    const int hit = rd(out);
    set_port(port);
    SP = sp;
    close_dialog(d);
    mr_handle_dispose(items);
    mr_pointer_dispose(d);
    return hit;
}

/* ---- calls ---- */
static uint32_t owner_of(uint32_t h, int *i)    /* the dialog with this item's handle */
{
    for (uint32_t w = first_window(); w; w = m68k_r32(w + 144)) {
        if (rd(w + KIND) != DIALOG_KIND) continue;
        const int n = count(w);
        for (*i = 1; *i <= n; ++*i) if (m68k_r32(item_at(w, *i)) == h) return w;
    }
    return 0;
}

static void set_item_text(uint32_t h, uint32_t text)
{
    const uint32_t n = m68k_r8(text);
    int i = 0;
    if (!h || !mr_handle_resize(h, n)) return;
    for (uint32_t k = 0; k < n; k++) m68k_w8(deref(h) + k, m68k_r8(text + 1 + k));
    const uint32_t d = owner_of(h, &i), port = the_port();
    if (!d) return;
    set_port(d);
    first_edit(d);
    if (i == rd(d + EDIT_FIELD) + 1) {
        const uint32_t te = deref(m68k_r32(d + TEXT));
        wr(te + TE_LENGTH, (int)n); m68k_w32(te + TE_SEL, 0);
        call1(0xA9D0, m68k_r32(d + TEXT));                                      /* TECalText */
    }
    draw_text_item(d, i);
    call1(0xA92A, item_at(d, i) + BOX);                                         /* ValidRect */
    set_port(port);
}

static void hide_item(uint32_t d, int i, int hide)
{
    const uint32_t item = item_at(d, i), port = the_port();
    first_edit(d);
    if (!item) return;
    Box b = box_at(item + BOX);
    if (hidden(b) == hide) return;
    const int by = hide ? FAR_OFF : -FAR_OFF;
    const Box to = { b.top, b.left + by, b.bottom, b.right + by }, seen = larger(hide ? b : to, type(item) & EDIT_TEXT ? 3 : i == rd(d + DEFAULT) ? 4 : 0);
    set_port(d);
    if (type(item) & EDIT_TEXT && hide && i == rd(d + EDIT_FIELD) + 1) {
        const int to_edit = next_edit(d, i);
        if (to_edit && to_edit != i) { edit_item(d, to_edit); select_text(d, 0, 32767); activate(d, 1); }
        else { activate(d, 0); wr(d + EDIT_FIELD, -1); }
    }
    if (type(item) & CONTROL && m68k_r32(item) && !hide) put_box(deref(m68k_r32(item)) + 8, to);
    else if (type(item) & CONTROL && m68k_r32(item)) { push32(m68k_r32(item)); push16(to.left); push16(to.top); mr_toolbox(0xA959); }        /* MoveControl */
    put_box(item_at(d, i) + BOX, to);
    SP -= 8;
    put_box(SP, seen);
    if (hide) call1(0xA8A3, SP);
    call1(0xA928, SP);                                                          /* InvalRect */
    SP += 8;
    if (!hide && type(item_at(d, i)) & EDIT_TEXT && rd(d + EDIT_FIELD) < 0 && overlap(to, box_at(d + PORT_RECT))) { edit_item(d, i); activate(d, 1); }
    set_port(port);
}

static int dialog_trap(uint16_t word)
{
    switch (word) {
    case 0xA9CE: text_box_trap(); return 1;
    case 0xA97D: case 0xAA4B: {
        const uint32_t items = pop32(), ref_con = pop32();
        const int go_away = (int)pop16() >> 8;
        const uint32_t behind = pop32();
        const int proc = pops(), show = (int)pop16() >> 8;
        const uint32_t title = pop32(), r = pop32(), storage = pop32();
        m68k_w32(SP, new_dialog(storage, box_at(r), title, show, proc, behind, go_away, ref_con, items, word == 0xAA4B, 0));
        return 1;
    }
    case 0xA97C: return from_template();
    case 0xA982: close_dialog(pop32()); return 1;
    case 0xA983: {
        const uint32_t d = pop32(), items = m68k_r32(d + ITEMS);
        close_dialog(d);
        if (items) mr_handle_dispose(items);
        mr_pointer_dispose(d);
        return 1;
    }
    case 0xA981: draw_dialog(pop32(), 0); return 1;
    case 0xA978: { const uint32_t region = pop32(); draw_dialog(pop32(), region); return 1; }
    case 0xA97F: { const uint32_t event = pop32(); m68k_w8(SP, is_dialog_event(event) ? 1 : 0); return 1; }
    case 0xA980: { const uint32_t item = pop32(), d = pop32(), event = pop32(); m68k_w8(SP, dialog_select(event, d, item) ? 1 : 0); return 1; }
    case 0xA984: { const int v = pops(), h = pops(); const uint32_t d = pop32(); wr(SP, find_item(d, v, h) - 1); return 1; }
    case 0xA985: case 0xA986: case 0xA987: case 0xA988: {
        if (mr_resource(T_ICTB, rd(SP + 4))) return 0;
        const uint32_t filter = pop32();
        const int id = pops();
        wr(SP, alert(id, filter, word == 0xA985 ? -1 : word == 0xA986 ? 0 : word == 0xA987 ? 1 : 2));
        return 1;
    }
    case 0xA98B: {                                              /* ParamText */
        for (int k = 3; k >= 0; k--) {
            const uint32_t text = pop32(), at = DA_STRINGS + 4 * (uint32_t)k, n = text ? m68k_r8(text) + 1 : 0;
            if (!text) continue;
            if (!m68k_r32(at)) m68k_w32(at, mr_handle_new(n));
            if (!m68k_r32(at) || !mr_handle_resize(m68k_r32(at), n)) continue;
            for (uint32_t i = 0; i < n; i++) m68k_w8(deref(m68k_r32(at)) + i, m68k_r8(text + i));
        }
        return 1;
    }
    case 0xA98C: m68k_w32(DA_BEEPER, pop32()); return 1;        /* ErrorSound */
    case 0xA98D: {                                              /* GetDItem */
        const uint32_t r = pop32(), h = pop32(), t = pop32();
        const int i = pops();
        const uint32_t d = pop32(), item = item_at(d, i);
        first_edit(d);
        if (!item) return 1;
        wr(t, type(item)); m68k_w32(h, m68k_r32(item)); put_box(r, box_at(item + BOX));
        return 1;
    }
    case 0xA98E: {                                              /* SetDItem */
        const Box r = box_at(pop32());
        const uint32_t h = pop32();
        const int t = pops(), i = pops();
        const uint32_t d = pop32(), item = item_at(d, i);
        first_edit(d);
        if (!item) return 1;
        m68k_w8(item + TYPE, (uint32_t)t & 0xFF); m68k_w32(item, h); put_box(item + BOX, r);
        return 1;
    }
    case 0xA98F: { const uint32_t text = pop32(); set_item_text(pop32(), text); return 1; }
    case 0xA990: {                                              /* GetIText */
        const uint32_t text = pop32(), h = pop32(), size = h ? mr_handle_size(h) : 0, n = size > 255 ? 255 : size;
        m68k_w8(text, n);
        for (uint32_t i = 0; i < n; i++) m68k_w8(text + 1 + i, m68k_r8(deref(h) + i));
        return 1;
    }
    case 0xA97E: {                                              /* SelIText */
        const int to = pops(), from = pops(), i = pops();
        const uint32_t d = pop32(), port = the_port(), item = item_at(d, i);
        if (!item || !(type(item) & EDIT_TEXT)) return 1;
        set_port(d);
        edit_item(d, i);
        select_text(d, from, to);
        activate(d, 1);
        set_port(port);
        return 1;
    }
    case 0xA991: { const uint32_t item = pop32(), filter = pop32(); modal_dialog(filter, item); return 1; }
    case 0xA827: case 0xA828: { const int i = pops(); hide_item(pop32(), i, word == 0xA827); return 1; }
    default: return 0;
    }
}

int dm_trap(uint16_t word)
{
    const uint16_t w = word & ~0x0400;
    if (!((w >= 0xA978 && w <= 0xA991) || w == 0xA9CE || w == 0xAA4B || w == 0xA827 || w == 0xA828)) return 0;
    const uint32_t ret = m68k_r32(SP), sp = SP;
    if (word & 0x0400) SP += 4;
    if (!dialog_trap(w)) { SP = sp; return 0; }
    if (word & 0x0400) { SP -= 4; m68k_w32(SP, ret); }
    return 1;
}
