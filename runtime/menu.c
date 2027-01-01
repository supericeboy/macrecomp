/* menu.c - the Menu Manager (see menu.h).
 *
 * The form of menus and of their list is Inside Macintosh's; what the routines do to them
 * and the look of the bar and of the menus was worked out from a Quadra's ROM and its
 * System file, and is compared with them by tools/rom_check.py. */
#include "guest.h"
#include "macrecomp/menu.h"
#include "macrecomp/colour.h"

#include <stdlib.h>
#include <string.h>

enum { MENU_LIST = 0xA1C, MENU_FLASH = 0xA24, THE_MENU = 0xA26, TOP_ITEM = 0xA0A, AT_BOTTOM = 0xA0C, MENU_DISABLE = 0xB54, MBAR_HEIGHT = 0xBAA, MENU_COLOURS = 0xD50,
       MENU_HOOK = 0xA30, TEXT_FACE = 0xA888 };
enum { ID = 0, WIDTH = 2, HEIGHT = 4, PROC = 6, ENABLED = 10, TITLE = 14 };             /* of a menu */
enum { ICON, KEY, MARK, STYLE };                /* the four bytes after an item's text */
enum { T_MDEF = 0x4D444546, T_MENU = 0x4D454E55, T_MBAR = 0x4D424152 };
enum { M_DRAW, M_CHOOSE, M_SIZE, M_POP_UP };    /* to a definition procedure */
enum { FIRST_LEFT = 10, TITLE_SPACE = 13, ITEM_HEIGHT = 16, ICON_HEIGHT = 34, HIERARCHICAL = 0x1B };

static uint32_t deref(uint32_t h) { return m68k_r32(h); }
static int menu_id(uint32_t h) { return rd(deref(h) + ID); }
static int enabled(uint32_t h, int item) { return item > 31 ? (int)(m68k_r32(deref(h) + ENABLED) & 1) : (int)(m68k_r32(deref(h) + ENABLED) >> item & 1); }

/* ---- a menu's items ---- */
static uint32_t first_item(uint32_t h) { const uint32_t t = deref(h) + TITLE; return t + m68k_r8(t) + 1; }
static uint32_t after(uint32_t item) { return item + m68k_r8(item) + 5; }
static int count(uint32_t h)
{
    int n = 0;
    for (uint32_t at = first_item(h); m68k_r8(at); at = after(at)) n++;
    return n;
}
static uint32_t item_at(uint32_t h, int item)   /* 0 if there is none */
{
    if (item < 1) return 0;
    uint32_t at = first_item(h);
    while (m68k_r8(at) && --item) at = after(at);
    return m68k_r8(at) ? at : 0;
}
static uint32_t extra(uint32_t item) { return item + m68k_r8(item) + 1; }
static uint32_t end_of(uint32_t h)              /* just after the 0 that ends it */
{
    uint32_t at = first_item(h);
    while (m68k_r8(at)) at = after(at);
    return at + 1;
}

/* Puts n bytes in place of the `old` ones at an offset in a handle that is used up to `end`. */
static int replace(uint32_t h, uint32_t at, uint32_t old, const uint8_t *bytes, uint32_t n, uint32_t end)
{
    const uint32_t tail = end - at - old;
    uint8_t *keep = malloc(tail + 1);
    if (!keep) return 0;
    for (uint32_t i = 0; i < tail; i++) keep[i] = (uint8_t)m68k_r8(deref(h) + at + old + i);
    const int room = mr_handle_resize(h, end - old + n);
    if (room) {
        const uint32_t to = deref(h) + at;
        for (uint32_t i = 0; i < n; i++) m68k_w8(to + i, bytes[i]);
        for (uint32_t i = 0; i < tail; i++) m68k_w8(to + n + i, keep[i]);
    }
    free(keep);
    return room;
}
static void dirty(uint32_t h) { wr(deref(h) + WIDTH, -1); wr(deref(h) + HEIGHT, -1); }          /* to be measured */

/* Adds the items that a text with meta characters describes after one of the others; the
 * last of them comes first unless they are appended. */
static void insert_items(uint32_t h, uint32_t text, int where, int appending)
{
    uint8_t s[256];
    const int n = (int)m68k_r8(text), total = count(h);
    for (int i = 0; i < n; i++) s[i] = (uint8_t)m68k_r8(text + 1 + (uint32_t)i);
    if (where > total || appending) where = total;
    int added = where;
    for (int i = 0; i < n;) {
        uint8_t item[262];
        uint8_t with[4] = { 0 };
        int k = 0, on = 1;
        for (; i < n && s[i] != ';' && s[i] != '\r'; i++) {
            const int more = i + 1 < n;
            if (s[i] == '(') on = 0;
            else if (s[i] == '^' && more) { i++; with[ICON] = (uint8_t)(s[i] - '0'); }
            else if (s[i] == '!' && more) { i++; with[MARK] = s[i]; }
            else if (s[i] == '/' && more) { i++; with[KEY] = s[i]; }
            else if (s[i] == '<' && more) {
                static const char styles[] = "BIUOS";
                const char *at = strchr(styles, s[++i]);
                if (at && s[i]) with[STYLE] |= (uint8_t)(1 << (at - styles));
            }
            else if (!strchr("^!/<", s[i])) item[++k] = s[i];
        }
        i++;
        if (!k) item[++k] = ' ';
        item[0] = (uint8_t)k;
        memcpy(item + k + 1, with, 4);
        uint32_t at = first_item(h);
        for (int j = 0; j < (appending ? added : where); j++) at = after(at);
        if (!replace(h, at - deref(h), 0, item, (uint32_t)k + 5, end_of(h) - deref(h))) return;
        const int index = (appending ? added : where) + 1;
        added++;
        if (index <= 31) {                      /* the flags of those after it move along */
            const uint32_t flags = m68k_r32(deref(h) + ENABLED), low = flags & ((1u << index) - 1), high = flags & ~((1u << index) - 1);
            m68k_w32(deref(h) + ENABLED, (high << 1) | low | (uint32_t)on << index);
        }
    }
    dirty(h);
}

static void delete_item(uint32_t h, int item)
{
    const uint32_t at = item_at(h, item);
    if (!at) return;
    replace(h, at - deref(h), after(at) - at, NULL, 0, end_of(h) - deref(h));
    if (item <= 31) {
        const uint32_t flags = m68k_r32(deref(h) + ENABLED), low = flags & ((1u << item) - 1);
        m68k_w32(deref(h) + ENABLED, low | (flags >> 1 & ~((1u << item) - 1)) | 0x80000000u);
    }
    dirty(h);
}

/* ---- the list ---- */
enum { LAST = 0, RIGHT = 2, BAR = 4, MENUS = 6, SIX = 6, TAIL = 6 };
static uint32_t list(void) { return deref(m68k_r32(MENU_LIST)); }
static int menus(void) { return rd(list() + LAST) / SIX; }
static uint32_t menu_entry(int i) { return list() + MENUS + SIX * (uint32_t)i; }
static uint32_t menu_at(int i) { return m68k_r32(menu_entry(i)); }
static int left_of(int i) { return rd(menu_entry(i) + 4); }
static uint32_t submenus(void) { return list() + MENUS + SIX * (uint32_t)menus(); }     /* how much there is of them, 4 bytes, and they */
static int nsub(void)
{
    const int n = rd(submenus()) / SIX, room = ((int)mr_handle_size(m68k_r32(MENU_LIST)) - MENUS - SIX * menus() - TAIL) / SIX;
    return n > room && room >= 0 ? room : n;
}
static uint32_t sub_entry(int i) { return submenus() + TAIL + SIX * (uint32_t)i; }

static int is_system(uint32_t h) { const int id = menu_id(h); return id <= -16489 && id >= -16491; }    /* help, keyboards, applications: last */
static uint32_t find(int id)
{
    for (int i = 0; i < menus(); i++) if (menu_id(menu_at(i)) == id) return menu_at(i);
    for (int i = 0; i < nsub(); i++) if (menu_id(m68k_r32(sub_entry(i))) == id) return m68k_r32(sub_entry(i));
    return 0;
}

static int title_width(uint32_t h)
{
    const uint32_t port = the_port(), width = deref(h) + TITLE;
    set_port(wmgr());
    text_plain();
    const int w = text_width(width);
    set_port(port);
    return w;
}
static void arrange(void)                       /* where the titles are */
{
    int at = FIRST_LEFT;
    for (int i = 0; i < menus(); i++) {
        if (is_system(menu_at(i))) break;
        const int w = title_width(menu_at(i));
        wr(menu_entry(i) + 4, at);
        at += w + TITLE_SPACE;
    }
    wr(list() + RIGHT, at);
}
static uint32_t list_end(void) { return sub_entry(nsub()) - list(); }

static void insert_menu(uint32_t h, int before)
{
    if (!h) return;
    for (int i = 0; i < (before == -1 ? nsub() : menus()); i++) if (menu_id(before == -1 ? m68k_r32(sub_entry(i)) : menu_at(i)) == menu_id(h)) return;
    const uint8_t entry[SIX] = { (uint8_t)(h >> 24), (uint8_t)(h >> 16), (uint8_t)(h >> 8), (uint8_t)h, 0, 0 };
    const uint32_t handle = m68k_r32(MENU_LIST);
    if (before == -1) {
        const int n = nsub();
        if (!replace(handle, sub_entry(0) - list(), 0, entry, SIX, list_end())) return;
        wr(submenus(), (n + 1) * SIX);
        return;
    }
    int i = 0;
    for (; i < menus(); i++) if (is_system(menu_at(i)) || (before && menu_id(menu_at(i)) == before)) break;
    if (!replace(handle, menu_entry(i) - list(), 0, entry, SIX, list_end())) return;
    wr(list() + LAST, rd(list() + LAST) + SIX);
    arrange();
}

static void delete_menu(int id)
{
    const uint32_t handle = m68k_r32(MENU_LIST);
    for (int i = 0; i < menus(); i++) {
        if (menu_id(menu_at(i)) != id) continue;
        replace(handle, menu_entry(i) - list(), SIX, NULL, 0, list_end());
        wr(list() + LAST, rd(list() + LAST) - SIX);
        arrange();
        return;
    }
    for (int i = 0; i < nsub(); i++) {
        if (menu_id(m68k_r32(sub_entry(i))) != id) continue;
        const int n = nsub();
        replace(handle, sub_entry(i) - list(), SIX, NULL, 0, list_end());
        wr(submenus(), (n - 1) * SIX);
        return;
    }
}

static void clear_bar(void)
{
    const int bar = rd(list() + BAR);
    if (!mr_handle_resize(m68k_r32(MENU_LIST), MENUS + TAIL)) return;
    for (uint32_t i = 0; i < MENUS + TAIL; i += 2) wr(list() + i, 0);
    wr(list() + RIGHT, FIRST_LEFT);
    wr(list() + BAR, bar);
}

static uint32_t copy_bar(uint32_t from)         /* another handle with the same */
{
    const int n = rd(deref(from) + LAST);
    const uint32_t size = (uint32_t)(MENUS + n + TAIL), to = mr_handle_new(size);
    if (to) for (uint32_t i = 0; i < size; i += 2) m68k_w16(deref(to) + i, i < size - TAIL ? m68k_r16(deref(from) + i) : 0);
    return to;
}

/* ---- colours ---- */
static int colour_entry(int id, int item, Rgb out[4])
{
    const uint32_t table = m68k_r32(MENU_COLOURS), at = table && table != 0xFFFFFFFF ? m68k_r32(table) : 0;
    for (uint32_t e = at; e && rd(e) != -99 && e < at + 30 * 200; e += 30) {
        if (rd(e) != id || rd(e + 2) != item) continue;
        for (uint32_t i = 0; i < 12; i++) out[i / 3].v[i % 3] = (int)m68k_r16(e + 4 + 2 * i);
        return 1;
    }
    return 0;
}
enum { NAME, GROUND, MARKS, KEYS };
static void bar_colours(int id, Rgb *name, Rgb *ground)
{
    Rgb c[4];
    *name = Black; *ground = White;
    if (colour_entry(0, 0, c)) { *name = c[0]; *ground = c[3]; }
    if (id && colour_entry(id, 0, c)) *name = c[0];
}
static void item_colours(int id, int item, Rgb out[4])
{
    Rgb c[4];
    out[NAME] = out[MARKS] = out[KEYS] = Black; out[GROUND] = White;
    if (colour_entry(0, 0, c)) { out[NAME] = out[MARKS] = out[KEYS] = c[2]; out[GROUND] = c[1]; }
    if (colour_entry(id, 0, c)) { out[NAME] = out[MARKS] = out[KEYS] = c[2]; out[GROUND] = c[3]; }
    if (item && colour_entry(id, item, c)) { out[MARKS] = c[0]; out[NAME] = c[1]; out[KEYS] = c[2]; out[GROUND] = c[3]; }
}
static Rgb dimmed(Rgb a, Rgb ground)            /* what the device has nearest to half way between them */
{
    const Colour half = { (uint16_t)((a.v[0] + ground.v[0] + 1) / 2), (uint16_t)((a.v[1] + ground.v[1] + 1) / 2), (uint16_t)((a.v[2] + ground.v[2] + 1) / 2) };
    const Colour c = cl_colour(cl_pixel(half));
    return (Rgb){ { c.red, c.green, c.blue } };
}
static void normal_colours(void) { fore(Black); back(White); }

/* ---- the bar ---- */
static uint32_t whole_screen(void)              /* clips to it; returns what was */
{
    const uint32_t kept = new_rgn(), clip = m68k_r32(the_port() + CLIP_RGN), s = screen_bounds();
    copy(clip, kept);
    rect_rgn(clip, rd(s), rd(s + 2), rd(s + 4), rd(s + 6));
    return kept;
}
static void clip_back(uint32_t kept) { copy(kept, m68k_r32(the_port() + CLIP_RGN)); dispose_rgn(kept); }

static void draw_title(int i, int lit)
{
    const uint32_t h = menu_at(i);
    Rgb name, ground;
    const int left = left_of(i), width = text_width(deref(h) + TITLE), base = 14;
    bar_colours(menu_id(h), &name, &ground);
    fore(lit ? name : ground); fill(1, left - 1, rd(MBAR_HEIGHT) - 1, left + width + TITLE_SPACE + 4);
    fore(!enabled(h, 0) ? dimmed(name, ground) : lit ? ground : name);
    back(lit ? name : ground);
    text_at(base, left + 8, deref(h) + TITLE);
    normal_colours();
}

static void corners(int left, int right)        /* the screen's */
{
    static const uint8_t corner[] = { 5, 3, 2, 1, 1 };
    fore(Black);
    for (int y = 0; y < 5; y++) { fill(y, left, y + 1, left + corner[y]); fill(y, right - corner[y], y + 1, right); }
}

static void draw_bar(void)
{
    const int height = rd(MBAR_HEIGHT);
    wr(THE_MENU, 0);
    if (height <= 0) return;
    const uint32_t port = the_port(), s = screen_bounds();
    set_port(wmgr());
    const uint32_t kept = whole_screen();
    text_plain();
    Rgb name, ground;
    bar_colours(0, &name, &ground);
    const int left = rd(s + 2), right = rd(s + 6);
    fore(ground); fill(0, left, height - 1, right);
    fore(Black); fill(height - 1, left, height, right);
    corners(left, right);
    for (int i = 0; i < menus(); i++) if (!is_system(menu_at(i))) {
        const uint32_t h = menu_at(i);
        bar_colours(menu_id(h), &name, &ground);
        fore(enabled(h, 0) ? name : dimmed(name, ground)); back(ground);
        text_at(14, left_of(i) + 8, deref(h) + TITLE);
    }
    normal_colours();
    clip_back(kept);
    set_port(port);
}

static int index_of(int id) { for (int i = 0; i < menus(); i++) if (menu_id(menu_at(i)) == id) return i; return -1; }

static void light(int id)                       /* this title and no other */
{
    const int was = rd(THE_MENU), i = id ? index_of(id) : -1;
    if (was == id) return;
    const uint32_t port = the_port();
    if (rd(MBAR_HEIGHT) > 0) {
        set_port(wmgr());
        const uint32_t kept = whole_screen();
        text_plain();
        if (was && index_of(was) >= 0) draw_title(index_of(was), 0);
        if (i >= 0) draw_title(i, 1);
        clip_back(kept);
        set_port(port);
    }
    wr(THE_MENU, i >= 0 ? id : 0);
}

static void flash(int id)
{
    if (id && index_of(id) < 0) return;
    if (id) { light(rd(THE_MENU) == id ? 0 : id); return; }
    const uint32_t port = the_port(), s = screen_bounds();
    set_port(wmgr());
    const uint32_t kept = whole_screen();
    const Box b = { 0, rd(s + 2), rd(MBAR_HEIGHT), rd(s + 6) };
    on_box(0xA8A4, b);                                                          /* InvertRect */
    corners(b.left, b.right);
    clip_back(kept);
    set_port(port);
}

/* ---- the standard menu ---- */
static int has_icon(uint32_t item) { return m68k_r8(extra(item) + ICON) && m68k_r8(extra(item) + KEY) != 0x1C; }
static int item_height(uint32_t item)
{
    const int style = (int)m68k_r8(extra(item) + STYLE);
    return has_icon(item) ? ICON_HEIGHT : ITEM_HEIGHT + (style & 0x10 ? 3 : style & 8 ? 2 : 0);
}

static void measure(uint32_t h)
{
    const uint32_t port = the_port();
    int width = 0, height = 0;
    set_port(wmgr());
    text_plain();
    const int n = count(h);
    for (int i = 1; i <= n; i++) {
        uint32_t item = item_at(h, i);
        const int style = (int)m68k_r8(extra(item) + STYLE);
        if (style) { push16(style); mr_toolbox(TEXT_FACE); }
        item = item_at(h, i);
        int w = text_width(item) + 24;
        if (style) { push16(0); mr_toolbox(TEXT_FACE); }
        item = item_at(h, i);
        if (m68k_r8(extra(item) + KEY) > 0x20 || m68k_r8(extra(item) + KEY) == HIERARCHICAL) w += 24;
        if (has_icon(item)) w += 32;
        if (w > width) width = w;
        height += item_height(item);
    }
    wr(deref(h) + WIDTH, width);
    wr(deref(h) + HEIGHT, height);
    set_port(port);
}

static void draw_item(uint32_t h, int i, int top, const Box r, int lit)
{
    Rgb c[4];
    const uint32_t item = item_at(h, i), more = extra(item);
    const int height = item_height(item), on = enabled(h, 0) && enabled(h, i), base = top + (has_icon(item) ? (ICON_HEIGHT - ITEM_HEIGHT) / 2 : 0) + 12;
    const int icon = (int)m68k_r8(more + ICON), key = (int)m68k_r8(more + KEY), mark = (int)m68k_r8(more + MARK), style = (int)m68k_r8(more + STYLE);
    item_colours(menu_id(h), i, c);
    lit = lit && on;
    fore(lit ? c[NAME] : c[GROUND]); fill(top, r.left, top + height, r.right);
    const Rgb ground = lit ? c[NAME] : c[GROUND];
#define SHOWN(part) (lit ? c[GROUND] : on ? c[part] : dimmed(c[part], c[GROUND]))
    back(ground);
    if (m68k_r8(item + 1) == '-') {
        fore(dimmed(c[NAME], c[GROUND])); fill(top + height / 2, r.left, top + height / 2 + 1, r.right);
        return;
    }
    if (mark && key != HIERARCHICAL) { fore(SHOWN(MARKS)); push16(r.left + 2); push16(base); mr_toolbox(0xA893); push16(mark); mr_toolbox(0xA883); }
    int x = r.left + 14;
    if (has_icon(item)) {
        const uint32_t picture = mr_resource(0x49434F4E, 256 + icon);           /* ICON */
        if (picture) {
            const Box b = { top + 1, x, top + 33, x + 32 };
            push16(b.right); push16(b.bottom); push16(b.left); push16(b.top);
            fore(SHOWN(NAME));
            call2(0xA94B, SP, picture);
            SP += 8;
        }
        x += 36;
    }
    fore(SHOWN(NAME));
    if (style) { push16(style); mr_toolbox(TEXT_FACE); }
    text_at(base, x, item_at(h, i));
    if (style) { push16(0); mr_toolbox(TEXT_FACE); }
    if (key > 0x20) {
        fore(SHOWN(KEYS)); push16(r.right - 24); push16(base); mr_toolbox(0xA893);
        push16(0x11); mr_toolbox(0xA883); push16(key); mr_toolbox(0xA883);
    }
#undef SHOWN
}

static int item_under(uint32_t h, const Box r, int v, int x, int *top)
{
    if (v < r.top || v >= r.bottom || x < r.left || x >= r.right) return 0;
    *top = r.top;
    const int n = count(h);
    for (int i = 1; i <= n; i++) {
        const int height = item_height(item_at(h, i));
        if (v < *top + height) return i;
        *top += height;
    }
    return 0;
}
static int top_of(uint32_t h, const Box r, int item)
{
    int top = r.top;
    for (int i = 1; i < item; i++) top += item_height(item_at(h, i));
    return top;
}

/* To its definition procedure, the system's or its own. `item` is in and out. */
static void define(uint32_t h, int message, Box *r, int v, int x, int *item)
{
    const uint32_t proc = m68k_r32(deref(h) + PROC);
    if (!mr_menu_is_standard(proc)) {
        SP -= 10;
        const uint32_t rect = SP, which = SP + 8;
        wr(rect, r->top); wr(rect + 2, r->left); wr(rect + 4, r->bottom); wr(rect + 6, r->right); wr(which, *item);
        push16(message); push32(h); push32(rect); push32((uint32_t)v << 16 | ((uint32_t)x & 0xFFFF)); push32(which);
        call_handle(proc);
        *r = box_at(rect);
        *item = rd(which);
        SP = rect + 10;
        return;
    }
    int top = 0;
    switch (message) {
    case M_SIZE: measure(h); break;
    case M_DRAW: {
        const int n = count(h);
        text_plain();
        top = r->top;
        for (int i = 1; i <= n; i++) { draw_item(h, i, top, *r, 0); top += item_height(item_at(h, i)); }
        normal_colours();
        break;
    }
    case M_CHOOSE: {
        int now = item_under(h, *r, v, x, &top);
        m68k_w32(MENU_DISABLE, now ? (uint32_t)menu_id(h) << 16 | (uint32_t)now : 0);
        if (now && !(enabled(h, 0) && enabled(h, now))) now = 0;
        if (now == *item) break;
        text_plain();
        if (*item) draw_item(h, *item, top_of(h, *r, *item), *r, 0);
        if (now) draw_item(h, now, top, *r, 1);
        normal_colours();
        *item = now;
        break;
    }
    case M_POP_UP:                              /* where the top left corner of the item is to be: the left comes as v */
        r->top = x - (top_of(h, (Box){ 0, 0, 0, 0 }, *item));
        r->left = v;
        r->bottom = r->top + rd(deref(h) + HEIGHT);
        r->right = r->left + rd(deref(h) + WIDTH);
        *item = r->top;
        break;
    }
}

static void size_if_dirty(uint32_t h)
{
    Box r = { 0, 0, 0, 0 };
    int item = 0;
    if (rd(deref(h) + WIDTH) < 0 || rd(deref(h) + HEIGHT) < 0) define(h, M_SIZE, &r, 0, 0, &item);
}

/* ---- opening and choosing ---- */
typedef struct { uint32_t menu, saved; Box r, all; int item; } Open;

static void swap_bits(const Open *o, int save)          /* what is under the menu, to or from a handle */
{
    const uint32_t device = m68k_r32(m68k_r32(m68k_r32(m68k_r32(MAIN_DEVICE)) + 22));
    const int row = ((o->all.right - o->all.left) * screen_depth() + 31) / 32 * 4;
    SP -= 8;
    const uint32_t rect = SP;
    wr(rect, o->all.top); wr(rect + 2, o->all.left); wr(rect + 4, o->all.bottom); wr(rect + 6, o->all.right);
    SP -= 50;
    const uint32_t map = SP;
    for (uint32_t i = 0; i < 50; i += 2) m68k_w16(map + i, m68k_r16(device + i));
    m68k_w32(map, deref(o->saved));
    wr(map + 4, row | 0x8000);
    for (uint32_t i = 0; i < 8; i += 2) m68k_w16(map + 6 + i, m68k_r16(rect + i));
    const uint32_t screen = wmgr() + PORT_BITS;
    push32(save ? screen : map); push32(save ? map : screen); push32(rect); push32(rect); push16(0); push32(0);
    mr_toolbox(0xA8EC);
    SP = rect + 8;
}

static int open_menu(Open *o, uint32_t h, int top, int left)
{
    const uint32_t s = screen_bounds();
    size_if_dirty(h);
    o->menu = h;
    o->item = 0;
    const int width = rd(deref(h) + WIDTH), height = rd(deref(h) + HEIGHT);
    if (left + width + 2 > rd(s + 6)) left = rd(s + 6) - width - 2;
    if (left < 1) left = 1;
    o->r = (Box){ top, left, top + height, left + width };
    return height > 0;
}
static void show_menu(Open *o, int first)       /* first: for TopMenuItem, where its first item is */
{
    const uint32_t s = screen_bounds();
    Rgb c[4];
    o->all = (Box){ o->r.top - 1, o->r.left - 1, o->r.bottom + 2, o->r.right + 2 };
    if (o->all.top < rd(s)) o->all.top = rd(s);
    if (o->all.left < rd(s + 2)) o->all.left = rd(s + 2);
    if (o->all.bottom > rd(s + 4)) o->all.bottom = rd(s + 4);
    if (o->all.right > rd(s + 6)) o->all.right = rd(s + 6);
    const int row = ((o->all.right - o->all.left) * screen_depth() + 31) / 32 * 4;
    o->saved = mr_handle_new((uint32_t)(row * (o->all.bottom - o->all.top)));
    if (o->saved) swap_bits(o, 1);
    item_colours(menu_id(o->menu), 0, c);
    fore(c[GROUND]); fill(o->r.top, o->r.left, o->r.bottom, o->r.right);
    fore(Black);
    frame(larger(o->r, 1));
    fill(o->r.bottom + 1, o->r.left + 2, o->r.bottom + 2, o->r.right + 2);
    fill(o->r.top + 2, o->r.right + 1, o->r.bottom + 2, o->r.right + 2);
    wr(TOP_ITEM, first); wr(AT_BOTTOM, o->r.bottom);
    define(o->menu, M_DRAW, &o->r, 0, 0, &o->item);
    o->item = 0;
}
static void hide_menu(Open *o)
{
    if (!o->menu) return;
    if (o->saved) { swap_bits(o, 0); mr_handle_dispose(o->saved); }
    else {                                      /* no memory for it: have it drawn again */
        const uint32_t r = new_rgn();
        rect_rgn(r, o->all.top, o->all.left, o->all.bottom, o->all.right);
        call2(0xA90D, first_window(), r);
        dispose_rgn(r);
    }
    o->menu = o->saved = 0;
}

static void blink(Open *o, int v, int x)
{
    const int item = o->item;
    for (int i = rd(MENU_FLASH); i > 0; i--) {
        define(o->menu, M_CHOOSE, &o->r, 0, 0, &o->item);
        pause(3);
        define(o->menu, M_CHOOSE, &o->r, v, x, &o->item);
        pause(3);
    }
    o->item = item;
}

static int hierarchical(uint32_t h)
{
    for (uint32_t at = first_item(h); m68k_r8(at); at = after(at)) if (m68k_r8(extra(at) + KEY) == HIERARCHICAL) return 1;
    return 0;
}

static uint32_t choose(Open *o, int v, int x, int bar)           /* until the button is up */
{
    for (;;) {
        if (bar && v < rd(MBAR_HEIGHT)) {
            int i = 0;
            const int n = menus();
            while (i < n && (is_system(menu_at(i)) || x < left_of(i) - 1 || x >= (i + 1 < n && !is_system(menu_at(i + 1)) ? left_of(i + 1) - 1 : rd(list() + RIGHT) + 4))) i++;
            const uint32_t h = i < n ? menu_at(i) : 0;
            if (h != o->menu) {
                hide_menu(o);
                light(h ? menu_id(h) : 0);
                text_plain();
                if (h && open_menu(o, h, rd(MBAR_HEIGHT), left_of(i))) show_menu(o, o->r.top);
                o->menu = h;
            }
        }
        if (o->menu) define(o->menu, M_CHOOSE, &o->r, v, x, &o->item);
        const uint32_t hooked = m68k_r32(MENU_HOOK);
        if (hooked) { const M68K saved = M; mr_call(hooked); M = saved; }
        if (!still_down()) break;
        mouse(&v, &x);
    }
    uint32_t result = 0;
    if (o->menu && o->item) {
        result = (uint32_t)menu_id(o->menu) << 16 | (uint32_t)o->item;
        blink(o, v, x);
    }
    hide_menu(o);
    return result;
}

static int menu_select(void)
{
    for (int i = 0; i < menus(); i++) {
        if (hierarchical(menu_at(i))) return 0;
        size_if_dirty(menu_at(i));
        if (rd(deref(menu_at(i)) + HEIGHT) > rd(screen_bounds() + 4) - rd(MBAR_HEIGHT) - 2) return 0;   /* it has to scroll */
    }
    const int v = rd(SP), x = rd(SP + 2);
    const uint32_t port = the_port();
    Open o = { 0 };
    SP += 4;
    m68k_w32(MENU_DISABLE, 0);
    set_port(wmgr());
    const uint32_t kept = whole_screen();
    const uint32_t result = choose(&o, v, x, 1);
    clip_back(kept);
    set_port(port);
    if (!result) light(0);
    m68k_w32(SP, result);
    return 1;
}

static int pop_up(void)
{
    const int item = rd(SP), left = rd(SP + 2), top = rd(SP + 4);
    const uint32_t h = m68k_r32(SP + 6), port = the_port(), s = screen_bounds();
    if (!h || hierarchical(h)) return 0;
    SP += 10;
    Open o = { 0 };
    set_port(wmgr());
    const uint32_t kept = whole_screen();
    int first = item < 1 ? 1 : item;
    size_if_dirty(h);
    o.menu = h;
    o.r = (Box){ 0, 0, 0, 0 };
    define(h, M_POP_UP, &o.r, left, top, &first);
    if (mr_menu_is_standard(m68k_r32(deref(h) + PROC))) {       /* keep it on the screen, in whole items */
        while (o.r.top < rd(MBAR_HEIGHT) + 1) { o.r.top += ITEM_HEIGHT; o.r.bottom += ITEM_HEIGHT; }
        while (o.r.bottom > rd(s + 4) - 2) { o.r.top -= ITEM_HEIGHT; o.r.bottom -= ITEM_HEIGHT; }
        if (o.r.right > rd(s + 6) - 2) { o.r.left -= o.r.right - (rd(s + 6) - 2); o.r.right = rd(s + 6) - 2; }
        if (o.r.left < 1) { o.r.right += 1 - o.r.left; o.r.left = 1; }
    }
    show_menu(&o, mr_menu_is_standard(m68k_r32(deref(h) + PROC)) ? o.r.top : first);
    int v, x;
    mouse(&v, &x);
    const uint32_t result = choose(&o, v, x, 0);
    clip_back(kept);
    set_port(port);
    m68k_w32(SP, result);
    return 1;
}

static uint32_t menu_key(int c)
{
    if (c >= 'a' && c <= 'z') c -= 32;
    if (c <= 0x20) return 0;
    for (int i = menus() - 1; i >= 0; i--) {
        const uint32_t h = menu_at(i);
        int k = 1;
        for (uint32_t at = first_item(h); m68k_r8(at); at = after(at), k++) {
            int key = (int)m68k_r8(extra(at) + KEY);
            if (key >= 'a' && key <= 'z') key -= 32;
            if (key != c) continue;
            if (!enabled(h, 0) || !enabled(h, k)) continue;
            light(menu_id(h));
            return (uint32_t)menu_id(h) << 16 | (uint32_t)k;
        }
    }
    return 0;
}

/* ---- calls ---- */
static uint32_t new_menu(int id, uint32_t title)
{
    const uint32_t n = m68k_r8(title), proc = mr_resource(T_MDEF, 0);
    uint8_t s[256];
    for (uint32_t i = 0; i <= n; i++) s[i] = (uint8_t)m68k_r8(title + i);
    const uint32_t h = mr_handle_new(TITLE + n + 2);
    if (!h) return 0;
    const uint32_t at = deref(h);
    wr(at + ID, id); wr(at + WIDTH, 0); wr(at + HEIGHT, 0);
    m68k_w32(at + PROC, proc);
    m68k_w32(at + ENABLED, 0xFFFFFFFF);
    for (uint32_t i = 0; i <= n; i++) m68k_w8(at + TITLE + i, s[i]);
    m68k_w8(at + TITLE + n + 1, 0);
    return h;
}

static void set_enabled(uint32_t h, int item, int on)
{
    if (item < 0 || item > 31) return;
    const uint32_t bit = 1u << item, flags = m68k_r32(deref(h) + ENABLED);
    m68k_w32(deref(h) + ENABLED, on ? flags | bit : flags & ~bit);
}

static void set_item_text(uint32_t h, int item, uint32_t text)
{
    uint8_t s[256];
    const uint32_t n = m68k_r8(text), at = item_at(h, item);
    if (!at) return;
    for (uint32_t i = 0; i <= n; i++) s[i] = (uint8_t)m68k_r8(text + i);
    if (!n) { s[0] = 1; s[1] = ' '; }
    replace(h, at - deref(h), m68k_r8(at) + 1, s, (uint32_t)s[0] + 1, end_of(h) - deref(h));
    dirty(h);
}

static void set_part(uint32_t h, int item, int part, int value)
{
    const uint32_t at = item_at(h, item);
    if (!at) return;
    m68k_w8(extra(at) + (uint32_t)part, (uint32_t)value & 0xFF);
    dirty(h);
}

static int menu_trap(uint16_t word)
{
    switch (word) {
    case 0xA931: { const uint32_t title = pop32(); const int id = pops(); m68k_w32(SP, new_menu(id, title)); return 1; }
    case 0xA932: mr_handle_dispose(pop32()); return 1;
    case 0xA933: { const uint32_t text = pop32(), h = pop32(); insert_items(h, text, 0, 1); return 1; }
    case 0xA826: { const int where = pops(); const uint32_t text = pop32(), h = pop32(); insert_items(h, text, where < 0 ? 0 : where, 0); return 1; }
    case 0xA952: { const int item = pops(); delete_item(pop32(), item); return 1; }
    case 0xA934: clear_bar(); return 1;
    case 0xA935: { const int before = pops(); insert_menu(pop32(), before); return 1; }
    case 0xA936: delete_menu(pops()); return 1;
    case 0xA937: if (!mr_menu_is_standard(0)) return 0; draw_bar(); return 1;
    case 0xA938: if (!mr_menu_is_standard(0)) return 0; light(pops()); return 1;
    case 0xA94C: if (!mr_menu_is_standard(0)) return 0; flash(pops()); return 1;
    case 0xA939: case 0xA93A: { const int item = pops(); set_enabled(pop32(), item, word == 0xA939); return 1; }
    case 0xA93B: m68k_w32(SP, copy_bar(m68k_r32(MENU_LIST))); return 1;         /* GetMenuBar */
    case 0xA93C: {                                              /* SetMenuBar */
        const uint32_t from = pop32();
        if (!from) return 1;
        const int n = rd(deref(from) + LAST);
        const uint32_t size = (uint32_t)(MENUS + n + TAIL);
        if (!mr_handle_resize(m68k_r32(MENU_LIST), size)) return 1;
        for (uint32_t i = 0; i < size; i += 2) m68k_w16(list() + i, i < size - TAIL ? m68k_r16(deref(from) + i) : 0);
        return 1;
    }
    case 0xA93D: return mr_menu_is_standard(0) && menu_select();
    case 0xA80B: return pop_up();
    case 0xA93E: { const int c = (int)pop16() & 0xFF; m68k_w32(SP, menu_key(c)); return 1; }
    case 0xA940: case 0xA942: case 0xA944: {                    /* SetItmIcon, SetItmStyle, SetItmMark */
        const int value = (int)pop16() & 0xFF, item = pops();
        set_part(pop32(), item, word == 0xA940 ? ICON : word == 0xA942 ? STYLE : MARK, value);
        return 1;
    }
    case 0xA93F: case 0xA941: case 0xA943: {                    /* and Get */
        const uint32_t out = pop32();
        const int item = pops();
        const uint32_t at = item_at(pop32(), item);
        if (!at) return 1;
        const uint32_t v = m68k_r8(extra(at) + (word == 0xA93F ? ICON : word == 0xA941 ? STYLE : MARK));
        m68k_w16(out, v);
        return 1;
    }
    case 0xA945: { const int on = (int)pop16() >> 8, item = pops(); set_part(pop32(), item, MARK, on ? 0x12 : 0); return 1; }
    case 0xA946: {                                              /* GetItem */
        const uint32_t out = pop32();
        const int item = pops();
        const uint32_t at = item_at(pop32(), item);
        if (at) for (uint32_t i = 0; i <= m68k_r8(at); i++) m68k_w8(out + i, m68k_r8(at + i));
        else m68k_w8(out, 0);
        return 1;
    }
    case 0xA947: { const uint32_t text = pop32(); const int item = pops(); set_item_text(pop32(), item, text); return 1; }
    case 0xA948: {
        const uint32_t h = pop32();
        Box r = { 0, 0, 0, 0 };
        int item = 0;
        define(h, M_SIZE, &r, 0, 0, &item);
        return 1;
    }
    case 0xA949: { const int id = pops(); m68k_w32(SP, find(id)); return 1; }
    case 0xA94A: wr(MENU_FLASH, pops()); return 1;
    case 0xA950: { const uint32_t h = pop32(); wr(SP, count(h)); return 1; }
    default: return 0;
    }
}

int mm_trap(uint16_t word)
{
    const uint16_t w = word & ~0x0400;
    if (!((w >= 0xA931 && w <= 0xA952) || w == 0xA80B || w == 0xA826)) return 0;
    if (!m68k_r32(MENU_LIST)) return 0;
    if (!(word & 0x0400)) return menu_trap(w);
    const uint32_t ret = m68k_r32(SP), sp = SP;
    SP += 4;
    if (!menu_trap(w)) { SP = sp; return 0; }
    SP -= 4;
    m68k_w32(SP, ret);
    return 1;
}
