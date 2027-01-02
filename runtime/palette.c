/* palette.c - the Palette Manager (see palette.h).
 *
 * The form of palettes is Inside Macintosh's; which entry of the screen's table a colour gets
 * was worked out from a Quadra's ROM and is compared with it by tools/rom_check.py. */
#include "guest.h"
#include "macrecomp/palette.h"

#include <string.h>

enum { ENTRIES = 0, UPDATES = 6, FIRST = 16, ENTRY = 16 };                      /* a palette */
enum { RGB = 0, USAGE = 6, TOLERANCE = 8, STATE = 10, OWN = 12 };               /* an entry; the last two are ours */
enum { TOLERANT = 2, ANIMATED = 4, EXPLICIT = 8 };
enum { GIVEN = 0x8000 };
enum { FRONT_TOO = 0x8000, BACK_TOO = 0x4000 };                                 /* UPDATES */
enum { FIXED = 0x0800, PROTECTED = 0x8000, SHARED = 0x2000, TAKEN = 0x4000, LEFT = 0x1000 };    /* in the screen's table */
enum { MANY = 32 };
enum { T_PLTT = 0x706C7474 };

static struct { uint32_t window, palette; } attached[64];
static struct { uint32_t palette; int entry; } owner[256];
static uint32_t fallback;                       /* white and black, for windows without one */

static uint32_t at(uint32_t h) { return m68k_r32(h); }
static int size_of(uint32_t p) { return rd(at(p) + ENTRIES); }
static uint32_t entry(uint32_t p, int i) { return at(p) + FIRST + ENTRY * (uint32_t)i; }
static void write(uint32_t a, Colour c) { m68k_w16(a, c.red); m68k_w16(a + 2, c.green); m68k_w16(a + 4, c.blue); }
static int apart(Colour a, Colour b)
{
    const int r = a.red > b.red ? a.red - b.red : b.red - a.red, g = a.green > b.green ? a.green - b.green : b.green - a.green, l = a.blue > b.blue ? a.blue - b.blue : b.blue - a.blue;
    return r > g ? (r > l ? r : l) : g > l ? g : l;
}

/* ---- the screen's table ---- */
static uint32_t table;
static int entries_there;
static uint32_t spec(int i) { return table + 8 + 8 * (uint32_t)i; }
static int flags(int i) { return (int)m68k_r16(spec(i)); }
static int kept(int i) { return i == 0 || i == entries_there - 1 || flags(i) & PROTECTED; }          /* white and black */
static int find_table(void)                     /* 0 if the screen has none to change */
{
    table = cl_device_table();
    if (!table) return 0;
    entries_there = rd(table + 6) + 1;
    if (entries_there > 256) entries_there = 256;
    if (!(flags(0) & FIXED)) for (int i = 0; i < entries_there; i++) m68k_w16(spec(i), i == 0 || i == entries_there - 1 ? FIXED : 0);      /* all free at first */
    return 1;
}
static Colour standard(int i)                   /* the system's 256 colours: a cube, then red, green, blue and grey */
{
    static const uint16_t ramp[] = { 0xEEEE, 0xDDDD, 0xBBBB, 0xAAAA, 0x8888, 0x7777, 0x5555, 0x4444, 0x2222, 0x1111 };
    if (i < 215) return (Colour){ (uint16_t)(0xFFFF - 0x3333 * (i / 36)), (uint16_t)(0xFFFF - 0x3333 * (i / 6 % 6)), (uint16_t)(0xFFFF - 0x3333 * (i % 6)) };
    if (i > 254) return (Colour){ 0, 0, 0 };
    const int k = (i - 215) / 10;
    const uint16_t v = ramp[(i - 215) % 10];
    return (Colour){ k == 0 || k == 3 ? v : 0, k == 1 || k == 3 ? v : 0, k == 2 || k == 3 ? v : 0 };
}
static void new_seed(void)
{
    m68k_w32(table, m68k_r32(table) + 1);
}

static void let_go(int i, int then)             /* an animated entry */
{
    if (!owner[i].palette) return;
    const uint32_t p = owner[i].palette;
    const int k = owner[i].entry;
    if (k < size_of(p)) { m68k_w16(entry(p, k) + STATE, m68k_r16(entry(p, k) + STATE) & ~(uint32_t)GIVEN); m68k_w16(entry(p, k) + OWN, 0); }
    owner[i].palette = 0;
    if (flags(i) & TAKEN) m68k_w16(spec(i), (uint32_t)then);
}
static void release(uint32_t p, int then) { if (find_table()) for (int i = 0; i < entries_there; i++) if (owner[i].palette == p) let_go(i, then); }

/* Entries are given out from the end, every sixteenth: those free first, then those that
 * others only share, then those others have to themselves. */
static uint8_t used[256];                       /* by the palette that is being activated */
static int spare(void)
{
    for (int pass = 0; pass < 3; pass++) {
        int i = 0;
        for (int k = 0; k < entries_there; k++) {
            i -= 16;
            if (i < 0) i += entries_there - 1;
            if (used[i] || kept(i) || (pass == 0 ? flags(i) & (SHARED | TAKEN) : pass == 1 ? flags(i) & TAKEN : 0)) continue;
            return i;
        }
    }
    return -1;
}
static void put(int i, Colour c, int how)
{
    let_go(i, 0);
    write(spec(i) + 2, c);
    m68k_w16(spec(i), (uint32_t)how);
    used[i] = 1;
}
static void own(uint32_t p, int k, int i)
{
    put(i, cl_read(entry(p, k) + RGB), TAKEN);
    owner[i].palette = p; owner[i].entry = k;
    m68k_w16(entry(p, k) + OWN, GIVEN | (uint32_t)i);
}

/* ---- windows ---- */
static uint32_t front(void)
{
    for (uint32_t w = first_window(); w; w = m68k_r32(w + 144)) if (m68k_r8(w + 110)) return w;
    return 0;
}
static int place_of(uint32_t window)            /* in the list; the first free one if it has none */
{
    int spare_place = -1;
    for (int i = 0; i < 64; i++) {
        if (attached[i].window == window) return i;
        if (!attached[i].window && spare_place < 0) spare_place = i;
    }
    return spare_place;
}
static uint32_t of_window(uint32_t window)
{
    const int i = place_of(window);
    return i >= 0 && attached[i].window == window ? attached[i].palette : 0;
}
static uint32_t new_palette(int n)
{
    const uint32_t p = mr_handle_new(FIRST + ENTRY * (uint32_t)n);
    if (p) for (uint32_t i = 0; i < FIRST + ENTRY * (uint32_t)n; i += 2) m68k_w16(at(p) + i, 0);
    if (p) wr(at(p) + ENTRIES, n);
    return p;
}
static uint32_t default_palette(void)
{
    if (fallback) return fallback;
    fallback = new_palette(2);
    if (fallback) write(entry(fallback, 0), (Colour){ 0xFFFF, 0xFFFF, 0xFFFF });
    return fallback;
}

static void tell_windows(uint32_t active)       /* the screen's colours are others now */
{
    const uint32_t port = the_port();
    for (uint32_t w = first_window(); w; w = m68k_r32(w + 144)) {
        if (!m68k_r8(w + 110)) continue;
        const uint32_t p = of_window(w);
        if (p && !(m68k_r16(at(p) + UPDATES) & (w == active ? FRONT_TOO : BACK_TOO))) continue;
        set_port(w);
        call1(0xA927, m68k_r32(w + VIS_RGN));                                   /* InvalRgn */
    }
    set_port(port);
}

static int barred(int usage)                    /* bits 8 to 13 keep an entry from some screens */
{
    const uint32_t device = at(m68k_r32(MAIN_DEVICE));
    const int depth = screen_depth(), coloured = (int)m68k_r16(device + 20) & 1;
    return usage & (0x100 << ((depth == 2 ? 0 : depth == 4 ? 2 : 4) + coloured));
}

static void activate(uint32_t window)
{
    const uint32_t its = of_window(window), p = its ? its : default_palette();
    if (!p || window != front() || !find_table()) return;
    const int n = size_of(p);
    int changed = 0;
    memset(used, 0, sizeof used);
    for (int i = 0; i < entries_there; i++) if (owner[i].palette == p) used[i] = 1;             /* they stay */
    for (int i = 0; i < entries_there; i++) if (flags(i) & LEFT) {              /* what a palette has left behind */
        if (entries_there == 256) write(spec(i) + 2, standard(i));
        m68k_w16(spec(i), 0);
        changed = 1;
    }
    /* Entries that say where they want to be, then animated ones. */
    for (int k = 0; k < n; k++) {
        const int usage = (int)m68k_r16(entry(p, k) + USAGE), i = k & (entries_there - 1);
        m68k_w16(entry(p, k) + STATE, (uint32_t)usage | (m68k_r16(entry(p, k) + OWN) & GIVEN));
        if (barred(usage) || !(usage & EXPLICIT) || !(usage & (TOLERANT | ANIMATED)) || kept(i)) continue;
        const Colour c = cl_read(entry(p, k) + RGB);
        if (usage & ANIMATED) {
            if (pm_index(p, k) == i) continue;
            own(p, k, i);
            changed = 1;
        } else {
            if (used[i]) continue;
            if (apart(cl_read(spec(i) + 2), c) > rd(entry(p, k) + TOLERANCE)) { put(i, c, SHARED); changed = 1; }
            else m68k_w16(spec(i), 0);
            used[i] = 1;
        }
        m68k_w16(entry(p, k) + STATE, (uint32_t)usage | GIVEN);
    }
    for (int k = 0; k < n; k++) {
        const int usage = (int)m68k_r16(entry(p, k) + USAGE);
        if (barred(usage) || usage & EXPLICIT || !(usage & ANIMATED) || pm_index(p, k) >= 0) continue;
        const int i = spare();
        if (i < 0) break;
        own(p, k, i);
        m68k_w16(entry(p, k) + STATE, (uint32_t)usage | GIVEN);
        changed = 1;
    }
    /* Then the others: whatever is close enough will do. Else the closest entry gets the new
     * colour, if it has not been used yet. With many that have to be exact it is looked for
     * only until the first that is not there. */
    int wanting = 0, looked = 0;
    for (int k = 0; k < n; k++) {
        const int usage = (int)m68k_r16(entry(p, k) + USAGE);
        if (!(usage & TOLERANT)) continue;
        wanting += !rd(entry(p, k) + TOLERANCE);
    }
    for (int k = 0; k < n; k++) {
        const int usage = (int)m68k_r16(entry(p, k) + USAGE);
        if (barred(usage) || !(usage & TOLERANT) || m68k_r16(entry(p, k) + STATE) & GIVEN) continue;
        const Colour c = cl_read(entry(p, k) + RGB);
        const int quick = wanting > MANY && looked && !rd(entry(p, k) + TOLERANCE), last = entries_there - 1;
        int i = !quick ? (int)cl_pixel(c) : !apart(cl_read(spec(last) + 2), c) ? last : 0;
        if (apart(cl_read(spec(i) + 2), c) <= rd(entry(p, k) + TOLERANCE) && !(flags(i) & TAKEN)) { used[i] = 1; continue; }
        if (quick) i = -1;
        looked = 1;
        const int there = i >= 0 && !used[i] && !kept(i) && !(flags(i) & TAKEN);
        if (!there) i = spare();
        if (i < 0) break;
        put(i, c, SHARED | (there ? flags(i) & FIXED : 0));
        changed = 1;
    }
    if (!changed) return;
    new_seed();
    mr_device_changed();
    tell_windows(window);
}

/* ---- for the host ---- */
void pm_reset(void) { memset(attached, 0, sizeof attached); memset(owner, 0, sizeof owner); fallback = 0; }
uint32_t pm_palette(uint32_t window)
{
    if (!window) window = the_port();
    const uint32_t p = of_window(window);
    return p ? p : default_palette();
}
int pm_index(uint32_t p, int k)
{
    const int i = (int)m68k_r16(entry(p, k) + OWN);
    return i & GIVEN && owner[i & 255].palette == p && owner[i & 255].entry == k ? i & 255 : -1;
}
void pm_front_changed(void) { const uint32_t w = front(); if (w) activate(w); }
void pm_window_closed(uint32_t window)
{
    const int i = place_of(window);
    if (i >= 0 && attached[i].window == window) attached[i].window = attached[i].palette = 0;
}

/* ---- calls ---- */
static int updates_of(int given)                /* a Boolean, or one of the constants */
{
    if (!(given & 0x8000)) return given >> 8 ? FRONT_TOO | BACK_TOO : FRONT_TOO;
    return (given & 0x4000 ? FRONT_TOO : 0) | (given & 0x2000 ? BACK_TOO : 0);
}
static void attach(uint32_t window, uint32_t p, int updates)
{
    const int i = place_of(window);
    if (i < 0) return;
    const uint32_t was = attached[i].window == window ? attached[i].palette : 0;
    attached[i].window = window; attached[i].palette = p;
    int elsewhere = 0;
    for (int k = 0; k < 64; k++) if (attached[k].window && attached[k].palette == was) elsewhere = 1;
    if (was && was != p && !elsewhere) release(was, LEFT);
    if (!p) { attached[i].window = 0; return; }
    m68k_w16(at(p) + UPDATES, (uint32_t)updates | (m68k_r16(at(p) + UPDATES) & 0x3FFF));
    pm_front_changed();
}

static int valid(uint32_t p, int i) { return p && i >= 0 && i < size_of(p); }

static int palette_trap(uint16_t w)
{
    switch (w) {
    case 0xAA91: {                                              /* NewPalette(entries, colours, usage, tolerance) */
        const int tolerance = pops(), usage = pops();
        const uint32_t colours = pop32();
        const int n = pops();
        const uint32_t p = new_palette(n);
        for (int i = 0; p && i < n; i++) {
            if (colours && i <= rd(at(colours) + 6)) write(entry(p, i), cl_read(at(colours) + 10 + 8 * (uint32_t)i));
            wr(entry(p, i) + USAGE, usage); wr(entry(p, i) + TOLERANCE, tolerance);
        }
        m68k_w32(SP, p);
        return 1;
    }
    case 0xAA92: {                                              /* GetNewPalette */
        const uint32_t from = mr_resource(T_PLTT, pops());
        const int n = from ? size_of(from) : 0;
        const uint32_t p = from ? new_palette(n) : 0;
        for (int i = 0; p && i < n; i++) for (uint32_t k = 0; k < 10; k += 2) m68k_w16(entry(p, i) + k, m68k_r16(entry(from, i) + k));
        m68k_w32(SP, p);
        return 1;
    }
    case 0xAA93: {                                              /* DisposePalette */
        const uint32_t p = pop32();
        if (!p || p == fallback) return 1;
        release(p, LEFT);
        for (int i = 0; i < 64; i++) if (attached[i].palette == p) attached[i].window = attached[i].palette = 0;
        mr_handle_dispose(p);
        return 1;
    }
    case 0xAA94: activate(pop32()); return 1;
    case 0xAA95: { const int updates = updates_of((int)pop16()); const uint32_t p = pop32(); attach(pop32(), p, updates); return 1; }
    case 0xAA96: {                                              /* GetPalette */
        const uint32_t window = pop32();
        m68k_w32(SP, window == 0xFFFFFFFF ? default_palette() : of_window(window));
        return 1;
    }
    case 0xAA99: {                                              /* AnimateEntry(window, entry, colour) */
        const Colour c = cl_read(pop32());
        const int k = pops();
        const uint32_t p = of_window(pop32());
        if (!valid(p, k) || !(m68k_r16(entry(p, k) + USAGE) & ANIMATED)) return 1;
        write(entry(p, k), c);
        if (pm_index(p, k) < 0 || !find_table()) return 1;
        write(spec(pm_index(p, k)) + 2, c);
        mr_device_changed();
        return 1;
    }
    case 0xAA9C: {                                              /* SetEntryColor(palette, entry, colour) */
        const Colour c = cl_read(pop32());
        const int k = pops();
        const uint32_t p = pop32();
        if (valid(p, k)) write(entry(p, k), c);
        return 1;
    }
    case 0xAA9D: {                                              /* GetEntryUsage(palette, entry, &usage, &tolerance) */
        const uint32_t tolerance = pop32(), usage = pop32();
        const int k = pops();
        const uint32_t p = pop32();
        if (!valid(p, k)) return 1;
        wr(usage, rd(entry(p, k) + USAGE)); wr(tolerance, rd(entry(p, k) + TOLERANCE));
        return 1;
    }
    case 0xAA9E: {                                              /* SetEntryUsage(palette, entry, usage, tolerance) */
        const int tolerance = pops(), usage = pops(), k = pops();
        const uint32_t p = pop32();
        if (!valid(p, k)) return 1;
        if (usage != -1) wr(entry(p, k) + USAGE, usage);
        if (tolerance != -1) wr(entry(p, k) + TOLERANCE, tolerance);
        return 1;
    }
    case 0xAA9F: {                                              /* CTab2Palette(colours, palette, usage, tolerance) */
        const int tolerance = pops(), usage = pops();
        const uint32_t p = pop32(), colours = pop32();
        if (!p || !colours) return 1;
        const int n = rd(at(colours) + 6) + 1;
        release(p, LEFT);
        if (!mr_handle_resize(p, FIRST + ENTRY * (uint32_t)n)) return 1;
        wr(at(p) + ENTRIES, n);
        for (int i = 0; i < n; i++) {
            write(entry(p, i), cl_read(at(colours) + 10 + 8 * (uint32_t)i));
            wr(entry(p, i) + USAGE, usage); wr(entry(p, i) + TOLERANCE, tolerance); m68k_w16(entry(p, i) + STATE, 0); m68k_w32(entry(p, i) + OWN, 0);
        }
        return 1;
    }
    case 0xAAA0: {                                              /* Palette2CTab(palette, colours) */
        const uint32_t colours = pop32(), p = pop32();
        if (!p || !colours) return 1;
        const int n = size_of(p);
        if (!mr_handle_resize(colours, 8 + 8 * (uint32_t)n)) return 1;
        wr(at(colours) + 6, n - 1);
        for (int i = 0; i < n; i++) { wr(at(colours) + 8 + 8 * (uint32_t)i, i); write(at(colours) + 10 + 8 * (uint32_t)i, cl_read(entry(p, i))); }
        return 1;
    }
    case 0xAAA1: {                                              /* CopyPalette(from, to, first, into, count) */
        const int count = pops(), into = pops(), first = pops();
        const uint32_t to = pop32(), from = pop32();
        if (!from || !to || into < 0 || first < 0) return 1;
        if (size_of(to) < into + count) { if (!mr_handle_resize(to, FIRST + ENTRY * (uint32_t)(into + count))) return 1; wr(at(to) + ENTRIES, into + count); }
        for (int i = 0; i < count && first + i < size_of(from); i++) {
            for (uint32_t k = 0; k < 10; k += 2) m68k_w16(entry(to, into + i) + k, m68k_r16(entry(from, first + i) + k));
            m68k_w16(entry(to, into + i) + STATE, 0); m68k_w32(entry(to, into + i) + OWN, 0);
        }
        return 1;
    }
    default: return 0;
    }
}

int pm_trap(uint16_t word)
{
    const uint16_t w = word & ~0x0400;
    if (w < 0xAA91 || w > 0xAAA1) return 0;
    const uint32_t ret = m68k_r32(SP), sp = SP;
    if (word & 0x0400) SP += 4;
    if (!palette_trap(w)) { SP = sp; return 0; }
    if (word & 0x0400) { SP -= 4; m68k_w32(SP, ret); }
    return 1;
}
