/* port.c - drawing ports, pixel maps and off-screen worlds (see port.h).
 *
 * The form of these records is Inside Macintosh's; what new ones contain was read from a
 * Quadra's ROM and is compared with it by tools/rom_check.py. */
#include "guest.h"
#include "macrecomp/port.h"

enum { PORT_MAP = 2, GRAF_VARS = 8, BACK_PAT = 32, PEN_PAT = 58, FILL_PAT = 62, PORT_SIZE = 108, VARS_SIZE = 46, VARS_DEVICE = 26 };
enum { MAP_BASE = 0, MAP_ROW = 4, MAP_BOUNDS = 6, MAP_VERSION = 14, MAP_PACK = 16, MAP_RES = 22, MAP_TYPE = 30, MAP_DEPTH = 32, MAP_COUNT = 34, MAP_BITS = 36, MAP_TABLE = 42, MAP_SIZE = 50 };
enum { LOOSE = 2, STILL = 1 };                  /* MAP_VERSION of a world's: its base is a handle, or an address while it is locked */
enum { DEV_TYPE = 4, DEV_TABLE = 6, DEV_RESOLUTION = 10, DEV_FLAGS = 20, DEV_MAP = 22, DEV_RECT = 34, DEV_MODE = 42, DEV_SIZE = 62 };
enum { THE_DEVICE = 0xCC8 };
enum { WORLD = 0xC001 };                        /* the version of a world's port */
enum { LOCKED = 0x80, PURGEABLE = 0x40 };
enum { NO_MEMORY = -108, BAD_BOX = -50, BAD_DEPTH = -157 };

static uint32_t at(uint32_t h) { return m68k_r32(h); }
static void put_box(uint32_t a, Box b) { wr(a, b.top); wr(a + 2, b.left); wr(a + 4, b.bottom); wr(a + 6, b.right); }
static uint32_t screen_map(uint32_t device) { return m68k_r32(at(device) + DEV_MAP); }
static uint32_t cleared(uint32_t n)             /* a handle */
{
    const uint32_t h = mr_handle_new(n);
    if (h) for (uint32_t i = 0; i < n; i++) m68k_w8(at(h) + i, 0);
    return h;
}
static uint32_t with_register(uint16_t w, uint32_t a0, int address)     /* a Memory Manager call */
{
    const M68K saved = M;
    M.a[0] = a0;
    mr_toolbox(w);
    const uint32_t r = address ? M.a[0] : M.d[0];
    M = saved;
    return r;
}
static void lock(uint32_t h, int on) { with_register(on ? 0xA029 : 0xA02A, h, 0); }

/* ---- pixel maps and patterns ---- */
static void copy_map(uint32_t from, uint32_t to) { for (uint32_t i = 0; i < MAP_SIZE; i += 2) m68k_w16(at(to) + i, m68k_r16(at(from) + i)); }
static uint32_t new_map(void)                   /* like the screen's, with an empty colour table */
{
    const uint32_t h = mr_handle_new(MAP_SIZE), table = cleared(24);
    if (!h || !table) return 0;
    copy_map(screen_map(m68k_r32(THE_DEVICE)), h);
    m68k_w32(at(h) + MAP_TABLE, table);
    return h;
}
static void dispose_table(uint32_t h) { if (h) call1(0xAA24, h); }              /* DisposeCTable */

static uint32_t two_colours(void)               /* white and black */
{
    const uint32_t h = cleared(24);
    if (!h) return 0;
    wr(at(h) + 2, 1); wr(at(h) + 6, 1); wr(at(h) + 16, 1);
    for (uint32_t i = 10; i < 16; i += 2) m68k_w16(at(h) + i, 0xFFFF);
    return h;
}
static uint32_t new_pattern(uint32_t high, uint32_t low)       /* eight bytes, as in a port without colours */
{
    const uint32_t h = cleared(28), map = cleared(MAP_SIZE), table = two_colours(), data = mr_handle_new(8), more = cleared(2), made = cleared(22);
    if (!h || !map || !table || !data || !more || !made) return 0;
    wr(at(map) + MAP_ROW, 1); wr(at(map) + MAP_BOUNDS + 4, 8); wr(at(map) + MAP_BOUNDS + 6, 8);
    m68k_w32(at(map) + MAP_RES, 0x480000); m68k_w32(at(map) + MAP_RES + 4, 0x480000);
    wr(at(map) + MAP_DEPTH, 1); wr(at(map) + MAP_COUNT, 1); wr(at(map) + MAP_BITS, 1);
    m68k_w32(at(map) + MAP_TABLE, table);
    m68k_w32(at(data), high); m68k_w32(at(data) + 4, low);
    m68k_w32(at(h) + 2, map); m68k_w32(at(h) + 6, data); m68k_w32(at(h) + 10, more); wr(at(h) + 14, -1); m68k_w32(at(h) + 16, made);
    m68k_w32(at(h) + 20, 0xAA55AA55); m68k_w32(at(h) + 24, 0xAA55AA55);
    return h;
}
static void dispose_pattern(uint32_t h)
{
    if (!h) return;
    const uint32_t map = m68k_r32(at(h) + 2);
    if (map) { if (m68k_r32(at(map) + MAP_TABLE)) mr_handle_dispose(m68k_r32(at(map) + MAP_TABLE)); mr_handle_dispose(map); }
    for (uint32_t k = 6; k <= 16; k += k == 10 ? 6 : 4) if (m68k_r32(at(h) + k)) mr_handle_dispose(m68k_r32(at(h) + k));
    mr_handle_dispose(h);
}

/* ---- ports ---- */
static void init_old(uint32_t p)                /* everything but the two regions, which are there */
{
    const uint32_t vis = m68k_r32(p + VIS_RGN), clip = m68k_r32(p + CLIP_RGN), bits = m68k_r32(M.a[5]) - 122;  /* screenBits */
    for (uint32_t i = 0; i < PORT_SIZE; i += 2) m68k_w16(p + i, 0);
    const uint32_t device = m68k_r32(THE_DEVICE), map = device == m68k_r32(MAIN_DEVICE) ? bits : at(screen_map(device));
    for (uint32_t i = 0; i < 14; i += 2) m68k_w16(p + PORT_BITS + i, m68k_r16(map + i));
    if (map != bits) wr(p + PORT_BITS + MAP_ROW, (rd(map + MAP_ROW) & 0x3FFF) / rd(map + MAP_DEPTH));     /* as if for one bit */
    const Box b = box_at(bits + 6);
    put_box(p + PORT_RECT, b);
    m68k_w32(p + VIS_RGN, vis); m68k_w32(p + CLIP_RGN, clip);
    rect_rgn(vis, b.top, b.left, b.bottom, b.right);
    rect_rgn(clip, -32767, -32767, 32767, 32767);
    for (uint32_t i = 0; i < 8; i += 4) { m68k_w32(p + 40 + i, 0xFFFFFFFF); m68k_w32(p + 58 + i, 0xFFFFFFFF); }
    m68k_w32(p + 52, 0x00010001); wr(p + 56, 8); wr(p + 72, 1);
    m68k_w32(p + 80, 33); m68k_w32(p + 84, 30);                                 /* black on white */
    set_port(p);
}
static void init_colour(uint32_t p)             /* likewise: the regions, the map, patterns and variables are there */
{
    static const uint32_t stay[] = { PORT_MAP, GRAF_VARS, VIS_RGN, CLIP_RGN, BACK_PAT, PEN_PAT, FILL_PAT };
    uint32_t kept[7];
    for (int i = 0; i < 7; i++) kept[i] = m68k_r32(p + stay[i]);
    for (uint32_t i = 0; i < PORT_SIZE; i += 2) m68k_w16(p + i, 0);
    for (int i = 0; i < 7; i++) m68k_w32(p + stay[i], kept[i]);
    copy_map(screen_map(m68k_r32(THE_DEVICE)), m68k_r32(p + PORT_MAP));
    const Box b = box_at(m68k_r32(M.a[5]) - 122 + 6);                           /* screenBits' */
    m68k_w16(p + PORT_VERSION, 0xC000);
    m68k_w16(p + 14, 0x8000);                                                   /* half a pixel */
    put_box(p + PORT_RECT, b);
    rect_rgn(m68k_r32(p + VIS_RGN), b.top, b.left, b.bottom, b.right);
    rect_rgn(m68k_r32(p + CLIP_RGN), -32767, -32767, 32767, 32767);
    for (uint32_t i = 0; i < 6; i += 2) m68k_w16(p + 42 + i, 0xFFFF);
    m68k_w32(p + 52, 0x00010001); wr(p + 56, 8); wr(p + 72, 1);
    m68k_w32(p + 80, cl_pixel((Colour){ 0, 0, 0 })); m68k_w32(p + 84, cl_pixel((Colour){ 0xFFFF, 0xFFFF, 0xFFFF }));
    set_port(p);
}
static void open_old(uint32_t p)
{
    m68k_w32(p + VIS_RGN, new_rgn()); m68k_w32(p + CLIP_RGN, new_rgn());
    init_old(p);
}
static void open_colour(uint32_t p)
{
    m68k_w32(p + PORT_MAP, mr_handle_new(MAP_SIZE));
    const uint32_t vars = cleared(VARS_SIZE);
    m68k_w32(p + GRAF_VARS, vars);
    if (vars) m68k_w16(at(vars) + 24, 0x8000);
    m68k_w32(p + VIS_RGN, new_rgn()); m68k_w32(p + CLIP_RGN, new_rgn());
    m68k_w32(p + BACK_PAT, new_pattern(0, 0)); m68k_w32(p + PEN_PAT, new_pattern(0xFFFFFFFF, 0xFFFFFFFF)); m68k_w32(p + FILL_PAT, new_pattern(0xFFFFFFFF, 0xFFFFFFFF));
    init_colour(p);
}
static void close_port(uint32_t p)
{
    dispose_rgn(m68k_r32(p + VIS_RGN)); dispose_rgn(m68k_r32(p + CLIP_RGN));
    if (!(m68k_r16(p + PORT_VERSION) & 0x8000)) return;
    static const uint32_t patterns[] = { FILL_PAT, PEN_PAT, BACK_PAT };
    for (int i = 0; i < 3; i++) if (m68k_r32(p + patterns[i]) && !rd(at(m68k_r32(p + patterns[i])))) dispose_pattern(m68k_r32(p + patterns[i]));       /* others are the program's */
    mr_handle_dispose(m68k_r32(p + GRAF_VARS));
    mr_handle_dispose(m68k_r32(p + PORT_MAP));
}

/* ---- worlds ---- */
static uint32_t pixels_of(uint32_t map)         /* their handle; 0 if the pixels are not a world's */
{
    const int v = rd(at(map) + MAP_VERSION);
    const uint32_t base = m68k_r32(at(map) + MAP_BASE);
    return v == LOOSE ? base : v == STILL ? with_register(0xA128, base, 1) : 0;         /* RecoverHandle */
}
static uint32_t device_of(uint32_t world)       /* 0 if it is not one */
{
    return m68k_r16(world + PORT_VERSION) == WORLD ? m68k_r32(at(m68k_r32(world + GRAF_VARS)) + VARS_DEVICE) : 0;
}
/* One long word more than needed, so that a world can begin anywhere in the first. */
static int row_of(int width, int depth) { return ((width * depth + 30) >> 5) * 4 + 4; }

static void describe(uint32_t map, Box b, int row, int depth, uint32_t table)
{
    const uint32_t m = at(map);
    wr(m + MAP_ROW, row | 0x8000);
    put_box(m + MAP_BOUNDS, b);
    wr(m + MAP_TYPE, depth > 8 ? 16 : 0); wr(m + MAP_DEPTH, depth);
    wr(m + MAP_COUNT, depth > 8 ? 3 : 1); wr(m + MAP_BITS, depth == 16 ? 5 : depth == 32 ? 8 : depth);
    m68k_w32(m + MAP_TABLE, table);
}
static uint32_t table_for(int depth, uint32_t given)    /* a copy of it, or the usual one */
{
    if (depth > 8) { const uint32_t h = cleared(8); if (h) m68k_w32(at(h), depth == 16 ? 15 : 24); return h; }
    if (!given) { push32(0); push16(depth); mr_toolbox(0xAA18); return pop32(); }       /* GetCTable */
    const uint32_t size = mr_handle_size(given), h = mr_handle_new(size);
    if (h) for (uint32_t i = 0; i < size; i++) m68k_w8(at(h) + i, m68k_r8(at(given) + i));
    return h;
}

static int on_screen(Box b)
{
    const Box s = box_at(at(m68k_r32(MAIN_DEVICE)) + DEV_RECT);
    return b.left < s.right && b.right > s.left && b.top < s.bottom && b.bottom > s.top;
}
static Box aligned(Box b, int depth)            /* of that size, with as many pixels before it as in a long word of the screen */
{
    return (Box){ 0, -(b.left & (32 / depth - 1)), b.bottom - b.top, b.right - b.left };
}
static int new_world(uint32_t out, int depth, Box b, uint32_t table, uint32_t device, uint32_t flags)
{
    m68k_w32(out, 0);
    (void)flags;
    if (b.right <= b.left || b.bottom <= b.top) return BAD_BOX;
    Box whole = b;
    if (!depth) {                               /* as on the screen, from its corner */
        const uint32_t map = screen_map(m68k_r32(MAIN_DEVICE));
        if (!on_screen(b)) return BAD_BOX;
        depth = rd(at(map) + MAP_DEPTH);
        table = m68k_r32(at(map) + MAP_TABLE);
        whole = aligned(b, depth);
        b = (Box){ 0, 0, b.bottom - b.top, b.right - b.left };
    }
    if (depth == 24) depth = 32;
    if (depth != 1 && depth != 2 && depth != 4 && depth != 8 && depth != 16 && depth != 32) return BAD_DEPTH;
    const uint32_t pixels = cleared((uint32_t)row_of(b.right - b.left, depth) * (uint32_t)(b.bottom - b.top) + 32);
    if (!pixels) return NO_MEMORY;
    const uint32_t colours = table_for(depth, table), world = mr_pointer_new(PORT_SIZE), map = mr_handle_new(MAP_SIZE);
    if (!colours || !world || !map) return NO_MEMORY;
    copy_map(screen_map(m68k_r32(MAIN_DEVICE)), map);
    describe(map, whole, row_of(b.right - b.left, depth), depth, colours);
    m68k_w32(at(map) + MAP_BASE, pixels);
    wr(at(map) + MAP_VERSION, LOOSE);
    if (!device) {
        const uint32_t its_map = mr_handle_new(MAP_SIZE), inverse = cleared(4);
        device = cleared(DEV_SIZE);
        if (!device || !its_map || !inverse) return NO_MEMORY;
        copy_map(map, its_map);
        m68k_w32(at(device) + DEV_TABLE, inverse); m68k_w32(at(device) + DEV_MAP, its_map);
        wr(at(device) + DEV_TYPE, depth > 8 ? 2 : 0);
        wr(at(device) + DEV_RESOLUTION, 4);
        m68k_w16(at(device) + DEV_FLAGS, depth == 1 ? 0x4000 : 0x4001);         /* in memory; has colours */
        put_box(at(device) + DEV_RECT, whole);
        m68k_w32(at(device) + DEV_MODE, 0xFFFFFFFF);
        if (depth <= 8) { push32(colours); push32(inverse); push16(4); mr_toolbox(0xAA39); }    /* MakeITable */
    }
    const uint32_t port = the_port(), was = m68k_r32(THE_DEVICE);
    m68k_w32(THE_DEVICE, device);
    open_colour(world);
    copy_map(map, m68k_r32(world + PORT_MAP));
    mr_handle_dispose(map);
    m68k_w16(world + PORT_VERSION, WORLD);
    m68k_w32(at(m68k_r32(world + GRAF_VARS)) + VARS_DEVICE, device);
    put_box(world + PORT_RECT, b);
    rect_rgn(m68k_r32(world + VIS_RGN), b.top, b.left, b.bottom, b.right);
    m68k_w32(world + 80, cl_pixel((Colour){ 0, 0, 0 })); m68k_w32(world + 84, cl_pixel((Colour){ 0xFFFF, 0xFFFF, 0xFFFF }));
    m68k_w32(THE_DEVICE, was);
    set_port(port);
    m68k_w32(out, world);
    return 0;
}
static void dispose_world(uint32_t world)
{
    const uint32_t device = device_of(world), map = m68k_r32(world + PORT_MAP), pixels = pixels_of(map), table = m68k_r32(at(map) + MAP_TABLE);
    if (!device) return;
    if (m68k_r32(THE_DEVICE) == device) m68k_w32(THE_DEVICE, m68k_r32(MAIN_DEVICE));
    if (m68k_r32(at(screen_map(device)) + MAP_BASE) == pixels || rd(at(screen_map(device)) + MAP_VERSION) == LOOSE) {           /* its own device */
        const uint32_t m = screen_map(device), inverse = m68k_r32(at(device) + DEV_TABLE);
        if (inverse) mr_handle_dispose(inverse);
        mr_handle_dispose(m);
        mr_handle_dispose(device);
    }
    if (pixels) { lock(pixels, 0); mr_handle_dispose(pixels); }
    dispose_table(table);
    close_port(world);
    mr_pointer_dispose(world);
}

static void set_world(uint32_t port, uint32_t device)
{
    set_port(port);
    const uint32_t own = device_of(port);
    if (own || device) m68k_w32(THE_DEVICE, own ? own : device);
}
static int lock_pixels(uint32_t map)             /* whether they were not */
{
    if (rd(at(map) + MAP_VERSION) != LOOSE) return 0;
    const uint32_t h = m68k_r32(at(map) + MAP_BASE);
    lock(h, 1);
    m68k_w32(at(map) + MAP_BASE, at(h));
    wr(at(map) + MAP_VERSION, STILL);
    return 1;
}
static void unlock_pixels(uint32_t map)
{
    const uint32_t h = rd(at(map) + MAP_VERSION) == STILL ? pixels_of(map) : 0;
    if (!h) return;
    m68k_w32(at(map) + MAP_BASE, h);
    wr(at(map) + MAP_VERSION, LOOSE);
    lock(h, 0);
}
static uint32_t address_of(uint32_t map)
{
    const uint32_t pixels = rd(at(map) + MAP_VERSION) == LOOSE ? m68k_r32(at(map) + MAP_BASE) : 0;
    return pixels ? at(pixels) : m68k_r32(at(map) + MAP_BASE);
}

static void copy_world(uint32_t from, uint32_t to, Box part, Box into, int mode)
{
    const uint32_t maps[] = { m68k_r32(from + PORT_MAP), m68k_r32(to + PORT_MAP) }, port = the_port(), device = m68k_r32(THE_DEVICE);
    int locked[2];
    for (int i = 0; i < 2; i++) locked[i] = lock_pixels(maps[i]);
    set_world(to, 0);
    SP -= 16;
    const uint32_t r = SP;
    put_box(r, part); put_box(r + 8, into);
    push32(from + PORT_BITS); push32(to + PORT_BITS); push32(r); push32(r + 8); push16((uint32_t)mode); push32(0);
    mr_toolbox(0xA8EC);                         /* CopyBits */
    SP = r + 16;
    for (int i = 0; i < 2; i++) if (locked[i]) unlock_pixels(maps[i]);
    set_port(port);
    m68k_w32(THE_DEVICE, device);
}
static void exchange(uint32_t a, uint32_t b)
{
    const uint32_t v = m68k_r32(a);
    m68k_w32(a, m68k_r32(b));
    m68k_w32(b, v);
}

/* Another size, depth or table for a world, which may get another address. What was in it
 * stays if that is asked for. */
static uint32_t update_world(uint32_t out, int depth, Box b, uint32_t table, uint32_t device, uint32_t flags)
{
    enum { NEW_TABLE = 1 << 16, NEW_DEPTH = 1 << 17, NEW_PLACE = 1 << 18, NEW_ROW = 1 << 19, NEW_PIXELS = 1 << 20, CLIP = 1 << 28, STRETCH = 1 << 29, DITHER = 1 << 30 };
    const uint32_t world = m68k_r32(out), map = m68k_r32(world + PORT_MAP);
    const Box is = box_at(world + PORT_RECT), asked = b;
    const int had = rd(at(map) + MAP_DEPTH), high = b.bottom - b.top, wide = b.right - b.left;
    Box whole = b;
    uint32_t done = 0, given = table;
    if (flags & ~(uint32_t)(CLIP | STRETCH | DITHER) || (flags & CLIP && flags & STRETCH) || flags == DITHER) return (uint32_t)BAD_BOX;
    if (high <= 0 || wide <= 0 || (!depth && !on_screen(b))) return (uint32_t)BAD_BOX;
    int deep = depth == 24 ? 32 : depth;
    if (!depth) {
        const uint32_t screen = screen_map(m68k_r32(MAIN_DEVICE));
        deep = rd(at(screen) + MAP_DEPTH); given = m68k_r32(at(screen) + MAP_TABLE);
        whole = aligned(asked, deep);
        b = (Box){ 0, 0, high, wide };
    }
    const Box was = box_at(at(map) + MAP_BOUNDS);
    if (was.left != (depth ? 0 : whole.left)) done |= NEW_PLACE;
    if (deep != had) done |= NEW_DEPTH;
    if (given ? m68k_r32(at(given)) != m68k_r32(at(m68k_r32(at(device_of(world)) + DEV_TABLE))) : deep <= 8 || deep != had) done |= NEW_TABLE;
    if (row_of(wide, deep) != (rd(at(map) + MAP_ROW) & 0x3FFF)) done |= NEW_ROW;
    const int other_size = is.bottom - is.top != high || is.right - is.left != wide;
    if (other_size || done & NEW_DEPTH || (done & NEW_PLACE && !(flags & (CLIP | STRETCH))) || (done & NEW_TABLE && (!(flags & (CLIP | STRETCH)) || done & NEW_PLACE || deep > 8 || was.left != whole.left || was.top != whole.top))) done |= NEW_PIXELS;
    if (other_size) done |= flags & CLIP ? CLIP : STRETCH;
    if (done) {
        SP -= 4;
        const uint32_t place = SP;
        const int error = new_world(place, depth, asked, table, device, flags);
        const uint32_t fresh = m68k_r32(place);
        SP = place + 4;
        if (error) return (uint32_t)error;
        if (flags & (CLIP | STRETCH)) {
            Box part = is, into = b;
            if (!(flags & STRETCH)) {
                part.bottom = part.top + (is.bottom - is.top < high ? is.bottom - is.top : high);
                part.right = part.left + (is.right - is.left < wide ? is.right - is.left : wide);
                into = (Box){ b.top, b.left, b.top + part.bottom - part.top, b.left + part.right - part.left };
            }
            copy_world(world, fresh, part, into, flags & DITHER ? 64 : 0);
        }
        if (done & NEW_PIXELS) {                /* the rest of the port moves to the new one */
            static const uint32_t stay[] = { PORT_MAP, VIS_RGN, PORT_RECT, PORT_RECT + 4, 80, 84 };
            const int current = the_port() == world, its = m68k_r32(THE_DEVICE) == device_of(world), locked = rd(at(map) + MAP_VERSION) == STILL;
            if (with_register(0xA069, pixels_of(map), 0) & PURGEABLE) with_register(0xA049, pixels_of(m68k_r32(fresh + PORT_MAP)), 0);
            for (uint32_t i = 0; i < PORT_SIZE; i += 4) exchange(world + i, fresh + i);
            for (int i = 0; i < 6; i++) exchange(world + stay[i], fresh + stay[i]);
            exchange(at(m68k_r32(world + GRAF_VARS)) + VARS_DEVICE, at(m68k_r32(fresh + GRAF_VARS)) + VARS_DEVICE);
            if (locked) lock_pixels(m68k_r32(fresh + PORT_MAP));
            dispose_world(world);
            if (its) m68k_w32(THE_DEVICE, device_of(fresh));
            set_world(current ? fresh : the_port(), 0);
            if (flags & CLIP) offset(m68k_r32(fresh + CLIP_RGN), b.left - is.left, b.top - is.top);
            m68k_w32(out, fresh);
            return done;
        }
        /* The same world with other colours. */
        const uint32_t to = m68k_r32(fresh + PORT_MAP), a = device_of(world), c = device_of(fresh);
        if (rd(at(map) + MAP_VERSION) == STILL) lock_pixels(to);
        exchange(at(map) + MAP_BASE, at(to) + MAP_BASE); exchange(at(map) + MAP_TABLE, at(to) + MAP_TABLE);
        exchange(at(screen_map(a)) + MAP_BASE, at(screen_map(c)) + MAP_BASE); exchange(at(screen_map(a)) + MAP_TABLE, at(screen_map(c)) + MAP_TABLE);
        exchange(at(a) + DEV_TABLE, at(c) + DEV_TABLE);
        dispose_world(fresh);
        set_world(the_port(), 0);
    }
    put_box(at(map) + MAP_BOUNDS, whole); put_box(at(screen_map(device_of(world))) + MAP_BOUNDS, whole); put_box(at(device_of(world)) + DEV_RECT, whole);
    put_box(world + PORT_RECT, b);
    rect_rgn(m68k_r32(world + VIS_RGN), b.top, b.left, b.bottom, b.right);
    offset(m68k_r32(world + CLIP_RGN), b.left - is.left, b.top - is.top);
    return done;
}

static int world_call(int selector)
{
    switch (selector) {
    case 0: case 3: {                           /* NewGWorld, UpdateGWorld(&world, depth, box, table, device, flags) */
        const uint32_t flags = pop32(), device = pop32(), table = pop32(), box = pop32();
        const int depth = pops();
        const uint32_t out = pop32();
        if (selector) m68k_w32(SP, update_world(out, depth, box_at(box), table, flags & 2 ? device : 0, flags));
        else wr(SP, new_world(out, depth, box_at(box), table, flags & 2 ? device : 0, flags));
        return 1;
    }
    case 1: lock_pixels(pop32()); result(1); return 1;
    case 2: unlock_pixels(pop32()); return 1;
    case 4: dispose_world(pop32()); return 1;
    case 5: { const uint32_t device = pop32(), port = pop32(); m68k_w32(port, the_port()); m68k_w32(device, m68k_r32(THE_DEVICE)); return 1; }
    case 6: { const uint32_t device = pop32(); set_world(pop32(), device); return 1; }
    case 7: { const uint32_t t = pop32(); if (t) { push32(0); mr_toolbox(0xAA28); const uint32_t seed = pop32(); m68k_w32(at(t), seed); } return 1; }   /* CTabChanged */
    case 8: case 9: case 10: pop32(); return 1;
    case 11: case 12: {                         /* AllowPurgePixels, NoPurgePixels */
        const uint32_t h = pixels_of(pop32());
        if (h) with_register(selector == 11 ? 0xA049 : 0xA04A, h, 0);
        return 1;
    }
    case 13: {                                  /* GetPixelsState */
        const uint32_t map = pop32(), h = pixels_of(map);
        m68k_w32(SP, h ? with_register(0xA069, h, 0) & (LOCKED | PURGEABLE) : 0);
        return 1;
    }
    case 14: {                                  /* SetPixelsState */
        const uint32_t state = pop32(), map = pop32(), h = pixels_of(map);
        if (!h) return 1;
        with_register(state & PURGEABLE ? 0xA049 : 0xA04A, h, 0);
        if (state & LOCKED) lock_pixels(map); else unlock_pixels(map);
        return 1;
    }
    case 15: m68k_w32(SP + 4, address_of(m68k_r32(SP))); SP += 4; return 1;                     /* GetPixBaseAddr */
    case 18: m68k_w32(SP + 4, device_of(m68k_r32(SP)) ? device_of(m68k_r32(SP)) : m68k_r32(MAIN_DEVICE)); SP += 4; return 1;
    case 19: pop32(); result(1); return 1;      /* QDDone */
    case 20: m68k_w32(SP, 0x130); return 1;     /* OffscreenVersion */
    case 22: pop32(); result(0); return 1;      /* PixMap32Bit */
    case 23: { const uint32_t world = pop32(); m68k_w32(SP, m68k_r32(world + PORT_MAP)); return 1; }
    default: return 0;
    }
}

/* ---- calls ---- */
static int port_trap(uint16_t w)
{
    switch (w) {
    case 0xA86D: init_old(pop32()); return 1;
    case 0xA86F: open_old(pop32()); return 1;
    case 0xA87D: case 0xAA02: close_port(pop32()); return 1;
    case 0xAA00: open_colour(pop32()); return 1;
    case 0xAA01: init_colour(pop32()); return 1;
    case 0xAA03: m68k_w32(SP, new_map()); return 1;
    case 0xAA04: { const uint32_t h = pop32(); if (h) { dispose_table(m68k_r32(at(h) + MAP_TABLE)); mr_handle_dispose(h); } return 1; }
    case 0xAA05: {                              /* CopyPixMap */
        const uint32_t to = pop32(), from = pop32(), table = m68k_r32(at(to) + MAP_TABLE), colours = m68k_r32(at(from) + MAP_TABLE);
        copy_map(from, to);
        m68k_w32(at(to) + MAP_TABLE, table);
        const uint32_t size = colours ? mr_handle_size(colours) : 0;
        if (table && size && mr_handle_resize(table, size)) for (uint32_t i = 0; i < size; i++) m68k_w8(at(table) + i, m68k_r8(at(colours) + i));
        return 1;
    }
    case 0xAA06: {                              /* SetPortPix */
        const uint32_t map = pop32();
        if (m68k_r16(the_port() + PORT_VERSION) & 0x8000) m68k_w32(the_port() + PORT_MAP, map);
        return 1;
    }
    case 0xAA28: m68k_w32(0xD28, m68k_r32(0xD28) + 1); m68k_w32(SP, m68k_r32(0xD28)); return 1;          /* GetCTSeed */
    case 0xAA31: { const uint32_t device = pop32(); m68k_w32(THE_DEVICE, device); return 1; }   /* SetGDevice */
    case 0xAB1D: return world_call((int)(M.d[0] & 0xFFFF));
    default: return 0;
    }
}

int pt_trap(uint16_t word)
{
    const uint16_t w = word & ~0x0400;
    if (!(w == 0xA86D || w == 0xA86F || w == 0xA87D || (w >= 0xAA00 && w <= 0xAA06) || w == 0xAA28 || w == 0xAA31 || w == 0xAB1D)) return 0;
    const uint32_t ret = m68k_r32(SP), sp = SP;
    if (word & 0x0400) SP += 4;
    if (!port_trap(w)) { SP = sp; return 0; }
    if (word & 0x0400) { SP -= 4; m68k_w32(SP, ret); }
    return 1;
}
