/* tedit.c - TextEdit (see tedit.h).
 *
 * The form of edit records, styles and scraps is Inside Macintosh's; how they behave was worked
 * out from a Quadra's ROM and is compared with it by tools/rom_check.py. */
#include "guest.h"
#include "macrecomp/tedit.h"

#include <string.h>

enum { DEST = 0, VIEW = 8, SEL_RECT = 16, LINE_HEIGHT = 24, ASCENT = 26, SEL_START = 32, SEL_END = 34, ACTIVE = 36, CLICK_LOOP = 42, CLICK_TIME = 46, CLICK_AT = 50, CARET_TIME = 52,
       CARET_ON = 56, JUST = 58, LENGTH = 60, TEXT = 62, OURS = 66, SIDE = 70, CR_ONLY = 72, FONT = 74, FACE = 76, MODE = 78, SIZE = 80, IN_PORT = 82, LINES = 94, STARTS = 96 };
enum { RUNS = 0, STYLES = 2, TABLE = 4, HEIGHTS = 8, REF_CON = 12, NULL_STYLE = 16, FIRST_RUN = 20 };   /* a style record */
enum { ST_COUNT = 0, ST_HEIGHT = 2, ST_ASCENT = 4, ST_FONT = 6, ST_FACE = 8, ST_SIZE = 10, ST_COLOUR = 12, ST_RECORD = 18 };
enum { SC_START = 2, SC_HEIGHT = 6, SC_ASCENT = 8, SC_FONT = 10, SC_FACE = 12, SC_SIZE = 14, SC_COLOUR = 16, SC_RECORD = 20 };  /* in a style scrap, from its start */
enum { DO_FONT = 1, DO_FACE = 2, DO_SIZE = 4, DO_COLOUR = 8, ADD_SIZE = 16, TOGGLE = 32 };
enum { DESK_SIZE = 0x960, SCRAP_LENGTH = 0xAB0, SCRAP = 0xAB4, DOUBLE_TIME = 0x2F0, BLINK_TIME = 0x2F4 };
enum { LEFT_KEY = 28, RIGHT_KEY = 29, UP_KEY = 30, DOWN_KEY = 31, BACKSPACE = 8, RETURN = 13 };
enum { O_FLAGS = 19, O_SIZE = 32, AUTO_VIEW = 1 };      /* the handle at OURS: a Mac has four routines first, here 0 */
enum { T_TEXT = 0x54455854, T_STYL = 0x7374796C };

typedef struct { int font, face, size; uint16_t colour[3]; } Style;

static uint32_t at(uint32_t h) { return m68k_r32(h); }
static void put_box(uint32_t a, Box b) { wr(a, b.top); wr(a + 2, b.left); wr(a + 4, b.bottom); wr(a + 6, b.right); }
static int length(uint32_t t) { return (int)m68k_r16(at(t) + LENGTH); }
static int start(uint32_t t) { return (int)m68k_r16(at(t) + SEL_START); }
static int end(uint32_t t) { return (int)m68k_r16(at(t) + SEL_END); }
static int lines(uint32_t t) { return rd(at(t) + LINES); }
static int line_start(uint32_t t, int i) { return (int)m68k_r16(at(t) + STARTS + 2 * (uint32_t)i); }
static int letter(uint32_t t, int i) { return (int)m68k_r8(at(m68k_r32(at(t) + TEXT)) + (uint32_t)i); }
static int active(uint32_t t) { return m68k_r8(at(t) + ACTIVE) != 0; }
static Box dest(uint32_t t) { return box_at(at(t) + DEST); }
static Box view(uint32_t t) { return box_at(at(t) + VIEW); }
static uint32_t ours(uint32_t t) { return at(m68k_r32(at(t) + OURS)); }
static uint32_t ticks(void) { push32(0); mr_toolbox(0xA975); return pop32(); }
static int clamp(int v, int low, int high) { return v < low ? low : v > high ? high : v; }

/* ---- styles ---- */
static int styled(uint32_t t) { return rd(at(t) + SIZE) < 0; }
static uint32_t style_handle(uint32_t t) { return m68k_r32(at(t) + FONT); }
static uint32_t style_record(uint32_t t) { return at(style_handle(t)); }
static int runs(uint32_t t) { return rd(style_record(t) + RUNS); }
static uint32_t run(uint32_t t, int i) { return style_record(t) + FIRST_RUN + 4 * (uint32_t)i; }
static int run_start(uint32_t t, int i) { return (int)m68k_r16(run(t, i)); }
static uint32_t element(uint32_t t, int i) { return at(m68k_r32(style_record(t) + TABLE)) + ST_RECORD * (uint32_t)i; }
static int run_at(uint32_t t, int offset)
{
    int i = 0;
    while (i + 1 < runs(t) && run_start(t, i + 1) <= offset) i++;
    return i;
}
static Style read_style(uint32_t a)             /* as in an ST record from its font on, or a TextStyle */
{
    return (Style){ rd(a), (int)m68k_r8(a + 2), rd(a + 4), { (uint16_t)m68k_r16(a + 6), (uint16_t)m68k_r16(a + 8), (uint16_t)m68k_r16(a + 10) } };
}
static void write_style(uint32_t a, Style s)
{
    wr(a, s.font); m68k_w8(a + 2, (uint32_t)s.face); m68k_w8(a + 3, 0); wr(a + 4, s.size);
    for (uint32_t k = 0; k < 3; k++) m68k_w16(a + 6 + 2 * k, s.colour[k]);
}
static int same(Style a, Style b) { return a.font == b.font && a.face == b.face && a.size == b.size && !memcmp(a.colour, b.colour, sizeof a.colour); }
static Style plain_style(uint32_t t) { return (Style){ rd(at(t) + FONT), (int)m68k_r8(at(t) + FACE), rd(at(t) + SIZE), { 0, 0, 0 } }; }
static Style style_of_run(uint32_t t, int i) { return read_style(element(t, rd(run(t, i) + 2)) + ST_FONT); }

/* ---- measures ---- */
typedef struct { Style s; int known, width[256], ascent, height; } Face;
static Face faces[8];
static int nfaces, set_face;                    /* set_face: which one the port has */
static Face *face_of(Style s)
{
    int i = 0;
    while (i < nfaces && !(faces[i].s.font == s.font && faces[i].s.face == s.face && faces[i].s.size == s.size)) i++;
    if (i == nfaces) {
        if (nfaces == 8) { i = 7; set_face = -1; } else nfaces++;
        faces[i].s = s; faces[i].known = 0;
        for (int c = 0; c < 256; c++) faces[i].width[c] = -1;
    }
    return &faces[i];
}
static void use(Face *f)
{
    if (set_face == (int)(f - faces)) return;
    push16(f->s.font); mr_toolbox(0xA887);
    push16(f->s.face); mr_toolbox(0xA888);
    push16(f->s.size); mr_toolbox(0xA88A);
    set_face = (int)(f - faces);
}
static int width_of(Face *f, int c)
{
    if (f->width[c] < 0) {
        use(f);
        push16(0); push16(c); mr_toolbox(0xA88D);                               /* CharWidth */
        f->width[c] = pops();
    }
    return f->width[c];
}
static Face *measured(Style s)
{
    Face *f = face_of(s);
    if (!f->known) {
        use(f);
        SP -= 8;
        call1(0xA88B, SP);                                                      /* GetFontInfo */
        f->ascent = rd(SP); f->height = rd(SP) + rd(SP + 2) + rd(SP + 6);
        SP += 8;
        f->known = 1;
    }
    return f;
}

/* Goes through the text in order, knowing each character's style. */
typedef struct { uint32_t t; int run, until; Face *f; } Reader;
static Reader walk(uint32_t t) { return (Reader){ t, -1, -1, 0 }; }
static Face *face_at(Reader *w, int i)
{
    if (!styled(w->t)) { if (!w->f) w->f = face_of(plain_style(w->t)); return w->f; }
    if (w->run < 0 || i >= w->until || i < run_start(w->t, w->run)) {
        w->run = run_at(w->t, i);
        w->until = w->run + 1 < runs(w->t) ? run_start(w->t, w->run + 1) : 0x10000;
        w->f = face_of(style_of_run(w->t, w->run));
    }
    return w->f;
}
static int text_width_of(uint32_t t, int from, int to)
{
    Reader w = walk(t);
    int sum = 0;
    for (int i = from; i < to; i++) if (letter(t, i) != RETURN) sum += width_of(face_at(&w, i), letter(t, i));
    return sum;
}

static int height_of(uint32_t t, int i) { return styled(t) ? rd(at(m68k_r32(style_record(t) + HEIGHTS)) + 4 * (uint32_t)i) : rd(at(t) + LINE_HEIGHT); }
static int ascent_of(uint32_t t, int i) { return styled(t) ? rd(at(m68k_r32(style_record(t) + HEIGHTS)) + 4 * (uint32_t)i + 2) : rd(at(t) + ASCENT); }
static int top_of(uint32_t t, int i)
{
    int y = dest(t).top;
    if (!styled(t)) return y + i * rd(at(t) + LINE_HEIGHT);
    for (int k = 0; k < i; k++) y += height_of(t, k);
    return y;
}
static int line_end(uint32_t t, int i) { return i < lines(t) ? line_start(t, i + 1) : length(t); }
static int shown_end(uint32_t t, int i)         /* without the spaces and the return at the end */
{
    int e = line_end(t, i);
    while (e > line_start(t, i) && (letter(t, e - 1) == ' ' || letter(t, e - 1) == RETURN)) e--;
    return e;
}
static int left_of(uint32_t t, int i)           /* where a line starts */
{
    const Box d = dest(t);
    const int just = rd(at(t) + JUST);
    if (!just || just == -2) return d.left + 1;
    if (i >= lines(t)) return just == 1 ? d.left + ((d.right - d.left + 1) >> 1) : d.right;
    int e = line_end(t, i);
    if (e > line_start(t, i) && letter(t, e - 1) == RETURN) e--;
    if (just == 1) return d.left + ((d.right - d.left - text_width_of(t, line_start(t, i), e) + 1) >> 1);
    return d.right - text_width_of(t, line_start(t, i), shown_end(t, i));
}
static int line_of(uint32_t t, int offset)      /* past a return at the very end is a line of its own */
{
    const int n = lines(t);
    if (offset >= length(t) && length(t) && letter(t, length(t) - 1) == RETURN) return n;
    int i = 0;
    while (i + 1 < n && line_start(t, i + 1) <= offset) i++;
    return i;
}
static int x_of(uint32_t t, int i, int offset) { return left_of(t, i) + (i < lines(t) ? text_width_of(t, line_start(t, i), offset) : 0); }

/* ---- breaking into lines ---- */
static void calculate(uint32_t t)
{
    const int n = length(t), room = dest(t).right - dest(t).left - 1, whole = m68k_r8(at(t) + CR_ONLY) & 0x80;
    Reader w = walk(t);
    int count = 0, have = (int)(mr_handle_size(t) - STARTS) / 2;
    for (int i = 0; i < n;) {
        int e = i, space = -1, x = 0;
        while (e < n && letter(t, e) != RETURN) {
            const int c = letter(t, e);
            x += width_of(face_at(&w, e), c);
            if (!whole && x > room && c != ' ') break;
            e++;
            if (c == ' ') space = e;
        }
        if (e < n && letter(t, e) == RETURN) e++;
        else if (e < n && space > i) e = space;
        else if (e == i) e++;
        if (count + 2 > have) { have = count + 64; if (!mr_handle_resize(t, STARTS + 2 * (uint32_t)have)) return; }
        m68k_w16(at(t) + STARTS + 2 * (uint32_t)count++, (uint32_t)i);
        i = e;
    }
    mr_handle_resize(t, STARTS + 2 * (uint32_t)count + 8);
    m68k_w16(at(t) + STARTS + 2 * (uint32_t)count, (uint32_t)n);
    wr(at(t) + LINES, count);
    if (!styled(t)) return;
    const uint32_t table = m68k_r32(style_record(t) + HEIGHTS);
    if (!mr_handle_resize(table, 4 * (uint32_t)(count + 1))) return;
    for (int i = 0; i <= count; i++) {
        if (i && i == count) { m68k_w32(at(table) + 4 * (uint32_t)i, m68k_r32(at(table) + 4 * (uint32_t)i - 4)); break; }
        const int from = line_start(t, i), to = i < count ? line_end(t, i) : 1;
        int high = 0, above = 0;
        for (int r = run_at(t, i < count ? from : from ? from - 1 : 0); r < runs(t) && (run_start(t, r) < to || r == 0); r++) {
            const Face *f = measured(style_of_run(t, r));
            if (f->ascent > above) { high += f->ascent - above; above = f->ascent; }
            if (f->height - f->ascent > high - above) high = above + f->height - f->ascent;
        }
        wr(at(table) + 4 * (uint32_t)i, high); wr(at(table) + 4 * (uint32_t)i + 2, above);
    }
}

/* ---- drawing ---- */
typedef struct { uint32_t port, kept; int font, face, size, mode; Rgb ink; } Port;
static Port borrow(uint32_t t)                  /* the record's port, clipped to what it shows */
{
    Port p = { the_port(), new_rgn(), 0, 0, 0, 0, Black };
    const uint32_t q = m68k_r32(at(t) + IN_PORT);
    set_port(q);
    nfaces = 0; set_face = -1;
    p.font = rd(q + 68); p.face = (int)m68k_r8(q + 70); p.mode = rd(q + 72); p.size = rd(q + 74);
    if (styled(t)) {
        SP -= 6;
        call1(0xAA19, SP);                                                      /* GetForeColor */
        for (uint32_t k = 0; k < 3; k++) p.ink.v[k] = (int)m68k_r16(SP + 2 * k);
        SP += 6;
    }
    const uint32_t clip = m68k_r32(q + CLIP_RGN), r = new_rgn();
    const Box v = view(t);
    copy(clip, p.kept);
    rect_rgn(r, v.top, v.left, v.bottom, v.right);
    sect(clip, r, clip);
    dispose_rgn(r);
    return p;
}
static void give_back(uint32_t t, Port *p)
{
    copy(p->kept, m68k_r32(the_port() + CLIP_RGN));
    dispose_rgn(p->kept);
    push16(p->font); mr_toolbox(0xA887);
    push16(p->face); mr_toolbox(0xA888);
    push16(p->mode); mr_toolbox(0xA889);
    push16(p->size); mr_toolbox(0xA88A);
    if (styled(t)) fore(p->ink);
    set_port(p->port);
}

static void draw_text(uint32_t t, int i)        /* a line, without what is behind it */
{
    const int from = line_start(t, i);
    int to = line_end(t, i);
    while (to > from && letter(t, to - 1) == RETURN) to--;
    if (to <= from) return;
    push16(rd(at(t) + MODE)); mr_toolbox(0xA889);
    push16(left_of(t, i)); push16(top_of(t, i) + ascent_of(t, i)); mr_toolbox(0xA893);          /* MoveTo */
    for (int k = from; k < to;) {
        int e = to;
        if (styled(t)) {
            const int r = run_at(t, k);
            const Style s = style_of_run(t, r);
            if (r + 1 < runs(t) && run_start(t, r + 1) < e) e = run_start(t, r + 1);
            use(face_of(s));
            fore((Rgb){ { s.colour[0], s.colour[1], s.colour[2] } });
        }
        else use(face_of(plain_style(t)));
        const uint32_t sp = SP;
        SP -= (uint32_t)(e - k + 1) & ~1u;
        const uint32_t text = SP;
        for (int j = k; j < e; j++) m68k_w8(text + (uint32_t)(j - k), (uint32_t)letter(t, j));
        push32(text); push16(0); push16(e - k); mr_toolbox(0xA885);             /* DrawText */
        SP = sp;
        k = e;
    }
}

static void invert(Box b)
{
    m68k_w8(0x938, m68k_r8(0x938) & 0x7F);      /* in the highlight colour */
    if (b.right > b.left && b.bottom > b.top) on_box(0xA8A4, b);
}
static void invert_range(uint32_t t, int from, int to)
{
    if (from >= to) return;
    const Box v = view(t);
    const int first = line_of(t, from);
    int last = line_of(t, to);
    if (last > first && (last == lines(t) || to == line_start(t, last))) { last--; to = length(t); }          /* nothing of the next */
    int y = top_of(t, first);
    for (int i = first; i <= last; i++) {
        const int high = height_of(t, i);
        invert((Box){ y, i == first && from > (i < lines(t) ? line_start(t, i) : 0) ? x_of(t, i, from) : v.left, y + high, i == last && to < length(t) ? x_of(t, i, to) : v.right });
        y += high;
    }
}

/* Between two lines the caret is at the end of the first, unless SIDE says otherwise. */
static int caret_line(uint32_t t)
{
    const int i = line_of(t, start(t));
    return i > 0 && i < lines(t) && !rd(at(t) + SIDE) && start(t) == line_start(t, i) ? i - 1 : i;
}
static Box caret_box(uint32_t t)
{
    const int i = caret_line(t), at_x = x_of(t, i, start(t)), x = at_x > dest(t).right && at_x > view(t).right ? view(t).right : at_x,       /* spaces may go on past the text's box */
         y = top_of(t, i);
    return (Box){ y, x - 1, y + height_of(t, i), x };
}
static void flip_caret(uint32_t t)
{
    m68k_w8(0x938, m68k_r8(0x938) | 0x80);
    on_box(0xA8A4, caret_box(t));
}
static int caret_shown(uint32_t t) { return m68k_r8(at(t) + CARET_ON) != 0; }         /* FFFF; 00FF until TEIdle has drawn it once */
static void hide_caret(uint32_t t)
{
    if (caret_shown(t)) flip_caret(t);
    wr(at(t) + CARET_ON, 0);
}
static void drop_caret(uint32_t t)               /* until TEIdle */
{
    if (!caret_shown(t)) return;
    hide_caret(t);
    wr(at(t) + CARET_ON, 255);
}
static void mark(uint32_t t, int on)            /* the selection, when it comes or goes */
{
    if (!active(t)) return;
    if (start(t) < end(t)) { invert_range(t, start(t), end(t)); return; }
    if (!on) hide_caret(t);
    else { flip_caret(t); wr(at(t) + CARET_ON, -1); }
}

static void redraw(uint32_t t, int from, int to)        /* lines, and what is behind them */
{
    const Box v = view(t);
    int y = top_of(t, from);
    for (int i = from; i < to && y < v.bottom; i++) {
        const int high = height_of(t, i);
        if (y + high > v.top) {
            on_box(0xA8A3, (Box){ y, v.left, y + high, v.right });
            if (i < lines(t)) draw_text(t, i);
        }
        y += high;
    }
}
static void redraw_all(uint32_t t)
{
    const Box v = view(t);
    on_box(0xA8A3, v);
    redraw(t, 0, lines(t));
}

/* ---- scrolling ---- */
static void scroll(uint32_t t, int across, int down)
{
    drop_caret(t);
    if (!across && !down) return;
    const Box v = view(t);
    Box d = dest(t);
    d.left += across; d.right += across; d.top += down; d.bottom += down;
    put_box(at(t) + DEST, d);
    const uint32_t region = new_rgn();
    SP -= 8;
    const uint32_t r = SP;
    put_box(r, v);
    push32(r); push16(across); push16(down); push32(region); mr_toolbox(0xA8EF);                /* ScrollRect */
    SP = r + 8;
    const uint32_t clip = m68k_r32(the_port() + CLIP_RGN), kept = new_rgn();
    copy(clip, kept);
    sect(clip, region, clip);
    redraw_all(t);
    if (active(t) && start(t) < end(t)) invert_range(t, start(t), end(t));
    copy(kept, clip);
    dispose_rgn(kept); dispose_rgn(region);
}
static int text_height(uint32_t t) { return top_of(t, lines(t)) - dest(t).top; }
static int limited(int by, int low, int high, int view_low, int view_high)      /* not past either end */
{
    if (by > 0) return view_low - low <= 0 ? 0 : by > view_low - low ? view_low - low : by;
    return view_high - high >= 0 ? 0 : by < view_high - high ? view_high - high : by;
}
static void pinned(uint32_t t, int across, int down)
{
    const Box v = view(t), d = dest(t);
    const int n = length(t), last = n && letter(t, n - 1) == RETURN ? height_of(t, lines(t)) : 0;       /* after a return */
    scroll(t, across ? limited(across, d.left, d.right, v.left, v.right) : 0, down ? limited(down, d.top, d.top + text_height(t) + last, v.top, v.bottom) : 0);
}
static void show_selection(uint32_t t)          /* where it starts, if the record was told to */
{
    if (!(m68k_r8(ours(t) + O_FLAGS) & AUTO_VIEW)) return;
    const Box v = view(t), d = dest(t);
    const int i = caret_line(t), top = top_of(t, i), any = length(t) > 0, bottom = top + height_of(t, i) * (any ? 1 : 2), x = x_of(t, i, start(t)) - 1;
    if ((any || !styled(t)) && top >= v.top && bottom < v.bottom && x >= v.left && x < v.right) return;
    int down = any ? v.bottom - bottom : !styled(t) && top < v.top ? v.top - top : 0;
    if (down > 0 && d.top + down > v.top) down = d.top < v.top ? v.top - d.top : 0;
    scroll(t, d.left < v.left ? v.left - d.left : x >= v.right ? limited(v.right - 1 - x, d.left, d.right, v.left, v.right) : 0, down);
}

static void keep_caret(uint32_t t, int follow)  /* nothing changed: but it is there again at once */
{
    if (start(t) == end(t) && !caret_shown(t)) mark(t, 1);
    if (follow) show_selection(t);
}

/* ---- changing the text ---- */
static void forget_style(uint32_t t) { m68k_w16(at(m68k_r32(at(m68k_r32(style_record(t) + NULL_STYLE)) + 4)), 0); }

static int style_index(uint32_t t, Style s)     /* finds or makes the entry, and counts a use */
{
    const int n = rd(style_record(t) + STYLES);
    int spare = -1;
    for (int i = 0; i < n; i++) {
        const uint32_t e = element(t, i);
        if (!rd(e + ST_COUNT)) { if (spare < 0 && i) spare = i; continue; }       /* the first stays: see set_text */
        if (same(read_style(e + ST_FONT), s)) { wr(e + ST_COUNT, rd(e + ST_COUNT) + 1); return i; }
    }
    if (spare < 0) {
        if (!mr_handle_resize(m68k_r32(style_record(t) + TABLE), ST_RECORD * (uint32_t)(n + 1))) return 0;
        wr(style_record(t) + STYLES, n + 1);
        spare = n;
    }
    const Face *f = measured(s);
    const uint32_t e = element(t, spare);
    wr(e + ST_COUNT, 1); wr(e + ST_HEIGHT, f->height); wr(e + ST_ASCENT, f->ascent);
    write_style(e + ST_FONT, s);
    return spare;
}
static void unuse(uint32_t t, int i) { const uint32_t e = element(t, i); wr(e + ST_COUNT, rd(e + ST_COUNT) - 1); }

static void put_runs(uint32_t t, int i, int gone, int more)     /* makes room in the list of runs */
{
    const int n = runs(t) + 1;                  /* with the one at the end */
    if (more > gone && !mr_handle_resize(style_handle(t), FIRST_RUN + 4 * (uint32_t)(n + more - gone))) return;
    if (more > gone) for (int k = n - 1; k >= i + gone; k--) m68k_w32(run(t, k + more - gone), m68k_r32(run(t, k)));
    else for (int k = i + gone; k < n; k++) m68k_w32(run(t, k + more - gone), m68k_r32(run(t, k)));
    wr(style_record(t) + RUNS, n - 1 + more - gone);
    if (more < gone) mr_handle_resize(style_handle(t), FIRST_RUN + 4 * (uint32_t)(n + more - gone));
}
static int split(uint32_t t, int offset)        /* makes a run start there, and says which */
{
    const int r = run_at(t, offset);
    if (run_start(t, r) == offset) return r;
    put_runs(t, r + 1, 0, 1);
    m68k_w16(run(t, r + 1), (uint32_t)offset);
    wr(run(t, r + 1) + 2, rd(run(t, r) + 2));
    const uint32_t e = element(t, rd(run(t, r) + 2));
    wr(e + ST_COUNT, rd(e + ST_COUNT) + 1);
    return r + 1;
}
static void tidy(uint32_t t)                    /* joins neighbours of one style */
{
    for (int i = 1; i < runs(t);) {
        if (rd(run(t, i) + 2) != rd(run(t, i - 1) + 2)) { i++; continue; }
        unuse(t, rd(run(t, i) + 2));
        put_runs(t, i, 1, 0);
    }
    int n = rd(style_record(t) + STYLES);
    while (n > 1 && !rd(element(t, n - 1) + ST_COUNT)) n--;
    if (n != rd(style_record(t) + STYLES)) { wr(style_record(t) + STYLES, n); mr_handle_resize(m68k_r32(style_record(t) + TABLE), ST_RECORD * (uint32_t)n); }
}
static void style_range(uint32_t t, int from, int to, Style s)
{
    if (from >= to) return;
    const int a = split(t, from), b = to >= length(t) ? runs(t) : split(t, to);
    const int index = style_index(t, s);
    for (int i = a; i < b; i++) unuse(t, rd(run(t, i) + 2));
    put_runs(t, a, b - a, 1);
    m68k_w16(run(t, a), (uint32_t)from); wr(run(t, a) + 2, index);
}

static void delete(uint32_t t, int from, int to)
{
    const int n = length(t), by = to - from;
    if (by <= 0) return;
    const uint32_t h = m68k_r32(at(t) + TEXT);
    for (int i = to; i < n; i++) m68k_w8(at(h) + (uint32_t)(i - by), m68k_r8(at(h) + (uint32_t)i));
    mr_handle_resize(h, (uint32_t)(n - by));
    m68k_w16(at(t) + LENGTH, (uint32_t)(n - by));
    if (!styled(t)) return;
    int i = run_at(t, from);
    if (run_start(t, i) < from) i++;
    while (i < runs(t) && (i + 1 < runs(t) ? run_start(t, i + 1) : n) <= to) {  /* runs that go altogether */
        if (runs(t) == 1) { m68k_w16(run(t, 0), 0); break; }
        unuse(t, rd(run(t, i) + 2));
        put_runs(t, i, 1, 0);
    }
    for (int k = i; k <= runs(t); k++) {
        const int s = run_start(t, k);
        m68k_w16(run(t, k), (uint32_t)(s >= to ? s - by : s > from ? from : s));
    }
    tidy(t);
}
static void insert(uint32_t t, int where, const uint8_t *s, int n)
{
    const int size = length(t);
    if (n <= 0 || size + n > 32767) return;
    const uint32_t h = m68k_r32(at(t) + TEXT);
    if (!mr_handle_resize(h, (uint32_t)(size + n))) return;
    for (int i = size - 1; i >= where; i--) m68k_w8(at(h) + (uint32_t)(i + n), m68k_r8(at(h) + (uint32_t)i));
    for (int i = 0; i < n; i++) m68k_w8(at(h) + (uint32_t)(where + i), s[i]);
    m68k_w16(at(t) + LENGTH, (uint32_t)(size + n));
    if (!styled(t)) return;
    for (int i = 1; i <= runs(t); i++) if (run_start(t, i) >= where && (run_start(t, i) > where || i == runs(t) || where)) m68k_w16(run(t, i), (uint32_t)(run_start(t, i) + n));
}

static uint8_t *guest_bytes(uint32_t from, int n, uint8_t *to) { for (int i = 0; i < n; i++) to[i] = (uint8_t)m68k_r8(from + (uint32_t)i); return to; }
static uint8_t bytes[32768];

static void keep_style(uint32_t t, Style s)     /* for what is typed next */
{
    const uint32_t scrap = m68k_r32(at(m68k_r32(style_record(t) + NULL_STYLE)) + 4);
    const Face *f = measured(s);
    if (!mr_handle_resize(scrap, 2 + SC_RECORD)) return;
    wr(at(scrap), 1); m68k_w32(at(scrap) + SC_START, 0);
    wr(at(scrap) + SC_HEIGHT, f->height); wr(at(scrap) + SC_ASCENT, f->ascent);
    write_style(at(scrap) + SC_FONT, s);
}
static int kept_style(uint32_t t, Style *s)
{
    const uint32_t scrap = m68k_r32(at(m68k_r32(style_record(t) + NULL_STYLE)) + 4);
    if (!scrap || !rd(at(scrap))) return 0;
    *s = read_style(at(scrap) + SC_FONT);
    return 1;
}

/* Puts text in place of from..to and shows the result. The selection is where it was told to be. */
static void replace(uint32_t t, int from, int to, const uint8_t *s, int n, int start_after, int end_after, uint32_t styles, int follow)
{
    Port p = borrow(t);
    if (from == to && !n) { keep_caret(t, follow); give_back(t, &p); return; }
    Style next = { 0 };
    const int fresh = styled(t) && kept_style(t, &next);
    mark(t, 0);
    int first_of_run = 0;                       /* then what comes instead has its style */
    if (styled(t) && !fresh && from < to && run_start(t, run_at(t, from)) == from) { first_of_run = 1; next = style_of_run(t, run_at(t, from)); }
    const int first = line_of(t, from), before = lines(t), high = text_height(t);
    delete(t, from, to);
    insert(t, from, s, n);
    if (styled(t) && n) {
        if ((fresh || first_of_run) && !styles) style_range(t, from, from + n, next);
        if (styles) {
            const int count = rd(at(styles));
            for (int i = 0; i < count; i++) {
                const uint32_t e = at(styles) + SC_RECORD * (uint32_t)i;
                const int a = (int)m68k_r32(e + SC_START), b = i + 1 < count ? (int)m68k_r32(e + SC_RECORD + SC_START) : n;
                style_range(t, from + clamp(a, 0, n), from + clamp(b, 0, n), read_style(e + SC_FONT));
            }
        }
        forget_style(t);
    }
    else if (first_of_run) keep_style(t, next);
    calculate(t);
    m68k_w16(at(t) + SEL_START, (uint32_t)start_after); m68k_w16(at(t) + SEL_END, (uint32_t)end_after);
    const int again = first > 0 ? first - 1 : 0;
    (void)before;
    redraw(t, again, lines(t));
    const Box v = view(t);
    const int left = top_of(t, lines(t)), was = dest(t).top + high;
    if (left < v.bottom && was > left) on_box(0xA8A3, (Box){ left, v.left, was + 64 < v.bottom ? was + 64 : v.bottom, v.right });
    if (follow == 2) wr(at(t) + SIDE, 255);
    mark(t, 1);
    if (follow) show_selection(t);
    give_back(t, &p);
}

/* ---- finding characters ---- */
static int side, under;                         /* -1: in the left half of the character found; the character there, or the line's last */
static int offset_at(uint32_t t, int v, int h)
{
    side = under = 0;
    const int n = lines(t);
    int i = 0, y = dest(t).top;
    if (v < y) { side = -1; return 0; }
    while (i < n && v >= y + height_of(t, i)) y += height_of(t, i++);
    if (i >= n) { under = length(t) > 0 ? length(t) - 1 : 0; return length(t); }
    int k = line_start(t, i), x = left_of(t, i);
    int e = line_end(t, i);
    if (e > k && letter(t, e - 1) == RETURN) e--;
    Reader w = walk(t);
    int inside = 0;
    while (k < e) {
        const int wide = width_of(face_at(&w, k), letter(t, k));
        under = k;
        if (h <= x + wide / 2) { side = -1; break; }
        if (h <= x + wide) { k++; inside = 1; break; }
        x += wide;
        k++;
    }
    if (k == e && under < e - 1 + (e == line_start(t, i))) under = e;
    if (k == e && !inside && h > x + 3 && e < line_end(t, i)) under = e;       /* the return */
    if (k == line_start(t, i)) side = -1;
    return k;
}
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_letter(int c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c >= 128 || c == '\''; }
static int kind_at(uint32_t t, int i)           /* 2: part of a word or number */
{
    const int c = letter(t, i);
    if (is_digit(c) || is_letter(c)) return 2;
    if (c == ' ') return 1;
    if (i < 1 || i + 1 >= length(t)) return 0;
    const int a = letter(t, i - 1), b = letter(t, i + 1);
    return ((c == '.' || c == ',') && is_digit(a) && is_digit(b)) || (c == '-' && is_letter(a) && is_letter(b)) ? 2 : 0;
}
static void word_around(uint32_t t, int i, int *from, int *to)
{
    const int n = length(t);
    if (i >= n) { *from = *to = n; return; }
    const int kind = kind_at(t, i);
    *from = i; *to = i + 1;
    if (!kind) return;
    while (*from > 0 && kind_at(t, *from - 1) == kind) --*from;
    while (*to < n && kind_at(t, *to) == kind) ++*to;
}

static void select_range(uint32_t t, int from, int to)
{
    const int a = start(t), b = end(t);
    if (from == a && to == b) return;
    if (!active(t) || a == b || from == to) {
        mark(t, 0);
        m68k_w16(at(t) + SEL_START, (uint32_t)from); m68k_w16(at(t) + SEL_END, (uint32_t)to);
        mark(t, 1);
        return;
    }
    invert_range(t, a < from ? a : from, a < from ? from : a);                  /* only what differs */
    invert_range(t, b < to ? b : to, b < to ? to : b);
    m68k_w16(at(t) + SEL_START, (uint32_t)from); m68k_w16(at(t) + SEL_END, (uint32_t)to);
}

static void place(uint32_t t, int from, int to) /* with the caret on the side that was clicked */
{
    const int now = side;
    if (start(t) == end(t) && caret_shown(t) && now != rd(at(t) + SIDE)) { hide_caret(t); wr(at(t) + SIDE, now); if (from == start(t) && to == from) mark(t, 1); }
    wr(at(t) + SIDE, now);
    select_range(t, from, to);
}

static void click(uint32_t t, int v, int h, int extend)
{
    Port p = borrow(t);
    int i = offset_at(t, v, h), from = i, to = i;
    const uint32_t now = ticks();
    const int twice = !extend && now - m68k_r32(at(t) + CLICK_TIME) < m68k_r32(DOUBLE_TIME) && (int)m68k_r16(at(t) + CLICK_AT) == i;
    int low = i, high = i;                      /* what stays selected */
    if (styled(t)) forget_style(t);
    if (twice) { word_around(t, under, &from, &to); low = from; high = to; }
    if (extend) {
        low = high = i < start(t) ? end(t) : start(t);
        from = i < low ? i : low; to = i > high ? i : high;
    }
    place(t, from, to);
    if (active(t) && start(t) == end(t) && !caret_shown(t)) mark(t, 1);
    for (;;) {
        const uint32_t loop = m68k_r32(at(t) + CLICK_LOOP);
        if (loop) {                             /* goes on while it leaves 1 in D0 */
            const M68K saved = M;
            M.a[3] = at(t); M.d[0] = 1;
            mr_call(loop);
            const int stop = !(M.d[0] & 0xFF);
            M = saved;
            if (stop) break;
        }
        if (!still_down()) break;
        mouse(&v, &h);
        const Box b = view(t);
        if (!loop && m68k_r8(ours(t) + O_FLAGS) & AUTO_VIEW && (v < b.top || v >= b.bottom)) pinned(t, 0, v < b.top ? height_of(t, 0) : -height_of(t, 0));
        i = offset_at(t, v, h);
        from = to = i;
        int other;
        if (twice && i < low) word_around(t, i, &from, &other);
        if (twice && i > high) word_around(t, i - 1, &other, &to);
        place(t, from < low ? from : low, to > high ? to : high);
    }
    m68k_w32(at(t) + CLICK_TIME, ticks());
    m68k_w16(at(t) + CLICK_AT, (uint32_t)i);
    give_back(t, &p);
}

static void key(uint32_t t, int c)
{
    const int a = start(t), b = end(t), n = length(t);
    if (c >= LEFT_KEY && c <= DOWN_KEY) {
        Port p = borrow(t);
        int to = a;
        if (c == LEFT_KEY) to = a > 0 ? a - 1 : 0;
        else if (c == RIGHT_KEY) to = b < n ? b + 1 : n;
        side = 0;
        if (c == UP_KEY || c == DOWN_KEY) {
            const int i = caret_line(t), x = x_of(t, i, a) - 1;
            if (c == UP_KEY) to = i ? offset_at(t, top_of(t, i - 1), x) : 0;
            else to = i < lines(t) ? offset_at(t, top_of(t, i + 1), x) : n;
        }
        const int beside = side;
        if (styled(t)) forget_style(t);
        mark(t, 0);
        m68k_w16(at(t) + SEL_START, (uint32_t)to); m68k_w16(at(t) + SEL_END, (uint32_t)to);
        wr(at(t) + SIDE, beside);
        show_selection(t);
        mark(t, 1);
        give_back(t, &p);
        return;
    }
    if (c == BACKSPACE) {
        if (a == b && !a) return;
        const int from = a < b ? a : a - 1;
        replace(t, from, b, 0, 0, from, from, 0, 2);
        return;
    }
    const uint8_t s = (uint8_t)c;
    replace(t, a, b, &s, 1, a + 1, a + 1, 0, 2);
}

/* ---- making and closing ---- */
static uint32_t new_record(Box d, Box v, int with_styles)
{
    const uint32_t t = mr_handle_new(STARTS + 8), text = mr_handle_new(0), own = mr_handle_new(O_SIZE), port = the_port();
    if (!t || !text || !own) return 0;
    for (uint32_t i = 0; i < STARTS + 8; i += 2) m68k_w16(at(t) + i, 0);
    for (uint32_t i = 0; i < O_SIZE; i += 2) m68k_w16(at(own) + i, 0);
    put_box(at(t) + DEST, d); put_box(at(t) + VIEW, v);
    m68k_w32(at(t) + TEXT, text); m68k_w32(at(t) + OURS, own); m68k_w32(at(t) + IN_PORT, port);
    wr(at(t) + FONT, rd(port + 68)); m68k_w8(at(t) + FACE, m68k_r8(port + 70)); wr(at(t) + MODE, rd(port + 72)); wr(at(t) + SIZE, rd(port + 74));
    nfaces = 0; set_face = -1;
    const Style s = plain_style(t);
    const Face *f = measured(s);
    wr(at(t) + LINE_HEIGHT, f->height); wr(at(t) + ASCENT, f->ascent);
    if (!with_styles) return t;
    const uint32_t record = mr_handle_new(FIRST_RUN + 8), table = mr_handle_new(ST_RECORD), heights = mr_handle_new(4), null = mr_handle_new(8), scrap = mr_handle_new(2 + SC_RECORD);
    if (!record || !table || !heights || !null || !scrap) return 0;
    wr(at(record) + RUNS, 1); wr(at(record) + STYLES, 1);
    m68k_w32(at(record) + TABLE, table); m68k_w32(at(record) + HEIGHTS, heights); m68k_w32(at(record) + REF_CON, 0); m68k_w32(at(record) + NULL_STYLE, null);
    m68k_w32(at(null), 0); m68k_w32(at(null) + 4, scrap); wr(at(scrap), 0);
    m68k_w32(at(record) + FIRST_RUN, 0); wr(at(record) + FIRST_RUN + 4, 1); wr(at(record) + FIRST_RUN + 6, -1);
    wr(at(table) + ST_COUNT, 1); wr(at(table) + ST_HEIGHT, f->height); wr(at(table) + ST_ASCENT, f->ascent);
    SP -= 6;
    call1(0xAA19, SP);
    Style c = s;
    for (uint32_t k = 0; k < 3; k++) c.colour[k] = (uint16_t)m68k_r16(SP + 2 * k);
    SP += 6;
    write_style(at(table) + ST_FONT, c);
    wr(at(heights), f->height); wr(at(heights) + 2, f->ascent);
    m68k_w32(at(t) + FONT, record);
    wr(at(t) + SIZE, -1); wr(at(t) + LINE_HEIGHT, -1); wr(at(t) + ASCENT, -1);
    return t;
}
static void dispose(uint32_t t)
{
    if (styled(t)) {
        const uint32_t record = style_handle(t), null = m68k_r32(at(record) + NULL_STYLE);
        mr_handle_dispose(m68k_r32(at(null) + 4)); mr_handle_dispose(null);
        mr_handle_dispose(m68k_r32(at(record) + TABLE)); mr_handle_dispose(m68k_r32(at(record) + HEIGHTS));
        mr_handle_dispose(record);
    }
    mr_handle_dispose(m68k_r32(at(t) + OURS)); mr_handle_dispose(m68k_r32(at(t) + TEXT));
    mr_handle_dispose(t);
}

static void set_text(uint32_t t, uint32_t from, int n)
{
    const uint32_t h = m68k_r32(at(t) + TEXT);
    n = clamp(n, 0, 32767);
    guest_bytes(from, n, bytes);
    if (!mr_handle_resize(h, (uint32_t)n)) return;
    for (int i = 0; i < n; i++) m68k_w8(at(h) + (uint32_t)i, bytes[i]);
    m68k_w16(at(t) + LENGTH, (uint32_t)n);
    m68k_w16(at(t) + SEL_START, (uint32_t)n); m68k_w16(at(t) + SEL_END, (uint32_t)n);
    Port p = borrow(t);
    if (styled(t)) {
        put_runs(t, 1, runs(t) - 1, 0);         /* all in the style the record was made with */
        wr(style_record(t) + STYLES, 1);
        mr_handle_resize(m68k_r32(style_record(t) + TABLE), ST_RECORD);
        wr(element(t, 0) + ST_COUNT, 1);
        m68k_w16(run(t, 0), 0); wr(run(t, 0) + 2, 0); m68k_w16(run(t, 1), (uint32_t)(n + 1)); wr(run(t, 1) + 2, -1);
        forget_style(t);
    }
    calculate(t);
    give_back(t, &p);
}

/* ---- the scrap ---- */
static uint32_t styles_of(uint32_t t, int from, int to)         /* a style scrap of part of the text */
{
    const int a = run_at(t, from), b = to > from ? run_at(t, to - 1) : a;
    const uint32_t h = mr_handle_new(2 + SC_RECORD * (uint32_t)(b - a + 1));
    if (!h) return 0;
    wr(at(h), b - a + 1);
    for (int i = a; i <= b; i++) {
        const uint32_t e = at(h) + SC_RECORD * (uint32_t)(i - a), s = element(t, rd(run(t, i) + 2));
        m68k_w32(e + SC_START, (uint32_t)(i == a ? 0 : run_start(t, i) - from));
        wr(e + SC_HEIGHT, rd(s + ST_HEIGHT)); wr(e + SC_ASCENT, rd(s + ST_ASCENT));
        for (uint32_t k = 0; k < 12; k += 2) m68k_w16(e + SC_FONT + k, m68k_r16(s + ST_FONT + k));
    }
    return h;
}
static void to_desk(uint32_t type, uint32_t from, uint32_t n)
{
    push32(0); push32(n); push32(type); push32(from); mr_toolbox(0xA9FE);       /* PutScrap */
    pop32();
}
static void copy_out(uint32_t t)
{
    const int a = start(t), n = end(t) - a;
    const uint32_t h = m68k_r32(SCRAP);
    if (!n || !h || !mr_handle_resize(h, (uint32_t)n)) return;
    for (int i = 0; i < n; i++) m68k_w8(at(h) + (uint32_t)i, (uint32_t)letter(t, a + i));
    m68k_w16(SCRAP_LENGTH, (uint32_t)n);
    if (!styled(t)) return;
    push32(0); mr_toolbox(0xA9FC); pop32();                                     /* ZeroScrap */
    to_desk(T_TEXT, at(h), (uint32_t)n);
    const uint32_t s = styles_of(t, a, end(t));
    if (s) { to_desk(T_STYL, at(s), 2 + SC_RECORD * (uint32_t)rd(at(s))); mr_handle_dispose(s); }
}
static uint32_t from_desk(uint32_t type, int *n)
{
    if (!m68k_r32(DESK_SIZE)) return 0;
    const uint32_t h = mr_handle_new(0);
    SP -= 4;
    const uint32_t offset = SP;
    push32(0); push32(h); push32(type); push32(offset); mr_toolbox(0xA9FD);     /* GetScrap */
    *n = (int32_t)pop32();
    SP = offset + 4;
    if (*n >= 0) return h;
    mr_handle_dispose(h);
    return 0;
}

/* ---- calls about styles ---- */
static int has_all(uint32_t t, int from, int to, int *mode, Style *out)         /* what is the same everywhere */
{
    Style s, first;
    const int a = run_at(t, from), b = to > from ? run_at(t, to - 1) : a;
    if (from >= to && kept_style(t, &s)) first = s;
    else first = style_of_run(t, to > from || !from ? a : run_at(t, from - 1));
    int all = DO_FONT | DO_FACE | DO_SIZE | DO_COLOUR;
    int face = first.face;
    for (int i = a + 1; i <= b; i++) {
        s = style_of_run(t, i);
        if (s.font != first.font) all &= ~DO_FONT;
        face &= s.face;
        if (s.face != first.face && !(face && first.face)) all &= ~DO_FACE;
        if (s.size != first.size) all &= ~DO_SIZE;
        if (memcmp(s.colour, first.colour, sizeof s.colour)) all &= ~DO_COLOUR;
    }
    if (all & DO_FACE) first.face = face;
    const int asked = *mode;
    *mode &= all;
    *out = first;
    return *mode == asked;
}
static Style changed(Style s, int mode, Style to)
{
    if (mode & DO_FONT) s.font = to.font;
    if (mode & DO_FACE) s.face = !to.face ? 0 : mode & TOGGLE ? s.face ^ to.face : s.face | to.face;
    if (mode & ADD_SIZE) s.size += to.size; else if (mode & DO_SIZE) s.size = to.size;
    if (mode & DO_COLOUR) memcpy(s.colour, to.colour, sizeof s.colour);
    return s;
}
static void set_style(uint32_t t, int mode, uint32_t given, int show)
{
    if (!styled(t)) return;
    const int a = start(t), b = end(t);
    const Style to = given ? read_style(given) : (Style){ 0 };
    Port p = borrow(t);
    if (a == b) {
        Style s;
        if (!kept_style(t, &s)) s = style_of_run(t, run_at(t, a > 0 ? a - 1 : 0));
        keep_style(t, changed(s, mode, to));
        if (show) keep_caret(t, 1);
        give_back(t, &p);
        return;
    }
    if (show) mark(t, 0);
    for (int k = a; k < b;) {
        const int r = run_at(t, k), e = r + 1 < runs(t) && run_start(t, r + 1) < b ? run_start(t, r + 1) : b;
        style_range(t, k, e, changed(style_of_run(t, r), mode, to));
        k = e;
    }
    tidy(t);
    if (show) { calculate(t); redraw_all(t); mark(t, 1); show_selection(t); }
    give_back(t, &p);
}

static int styles_call(int selector)
{
    switch (selector) {
    case 0: {                                                                   /* TEStylePaste */
        const uint32_t t = pop32();
        int n = 0, m = 0;
        if (!styled(t)) { call1(0xA9DB, t); return 1; }                         /* TEPaste */
        const uint32_t text = from_desk(T_TEXT, &n);
        if (!text || !n) return 1;
        const uint32_t styles = from_desk(T_STYL, &m);
        n = clamp(n, 0, 32767);
        guest_bytes(at(text), n, bytes);
        const int a = start(t);
        replace(t, a, end(t), bytes, n, a + n, a + n, styles, 1);
        mr_handle_dispose(text);
        if (styles) mr_handle_dispose(styles);
        return 1;
    }
    case 1: { const uint32_t t = pop32(); const int show = pop16() >> 8 != 0; const uint32_t s = pop32(); set_style(t, pops(), s, show); return 1; }
    case 3: {                                                                   /* TEGetStyle */
        const uint32_t t = pop32(), ascent = pop32(), height = pop32(), out = pop32();
        const int i = pops(), r = run_at(t, clamp(i, 0, length(t)));
        if (!styled(t)) return 1;
        write_style(out, style_of_run(t, r));
        wr(height, rd(element(t, rd(run(t, r) + 2)) + ST_HEIGHT)); wr(ascent, rd(element(t, rd(run(t, r) + 2)) + ST_ASCENT));
        return 1;
    }
    case 4: { const uint32_t t = pop32(); m68k_w32(SP, styled(t) ? style_handle(t) : 0); return 1; }
    case 6: { const uint32_t t = pop32(); m68k_w32(SP, styled(t) && start(t) < end(t) ? styles_of(t, start(t), end(t)) : 0); return 1; }
    case 7: {                                                                   /* TEStyleInsert */
        const uint32_t t = pop32(), styles = pop32();
        const int n = (int)clamp((int)pop32(), 0, 32767), a = start(t), b = end(t);
        guest_bytes(pop32(), n, bytes);
        replace(t, a, a, bytes, n, a + n, b + n, styled(t) ? styles : 0, 0);
        return 1;
    }
    case 8: {                                                                   /* TEGetPoint */
        const uint32_t t = pop32();
        const int o = clamp(pops(), 0, length(t));
        Port p = borrow(t);
        const int i = line_of(t, o);
        wr(SP, top_of(t, i) + height_of(t, i)); wr(SP + 2, x_of(t, i, o) - (i == lines(t) && rd(at(t) + JUST) == -1));
        give_back(t, &p);
        return 1;
    }
    case 9: {                                                                   /* TEGetHeight */
        const uint32_t t = pop32();
        int first = (int)pop32(), last = (int)pop32();                          /* in either order */
        const int n = lines(t);
        if (first > last) { const int k = first; first = last; last = k; }
        if (!n && first <= 1) { m68k_w32(SP, (uint32_t)height_of(t, 0)); return 1; }
        const int a = first < 1 ? 1 : first, b = clamp(last, 1, n ? n : 1);
        if (a > n) { m68k_w32(SP, 0); return 1; }
        m68k_w32(SP, (uint32_t)(top_of(t, b) - top_of(t, a - 1)));
        return 1;
    }
    case 10: {                                                                  /* TEContinuousStyle */
        const uint32_t t = pop32(), out = pop32(), mode = pop32();
        int m = rd(mode);
        Style s;
        if (!styled(t)) return 0;
        const int yes = has_all(t, start(t), end(t), &m, &s);
        wr(mode, m);
        write_style(out, s);
        result(yes);
        return 1;
    }
    default: return 0;
    }
}

static int edit_trap(uint16_t word)
{
    switch (word) {
    case 0xA9D2: case 0xA83E: { const uint32_t v = pop32(), d = pop32(); m68k_w32(SP, new_record(box_at(d), box_at(v), word == 0xA83E)); return 1; }
    case 0xA9CD: dispose(pop32()); return 1;
    case 0xA9CF: { const uint32_t t = pop32(); const int n = (int)pop32(); set_text(t, pop32(), n); return 1; }
    case 0xA9CB: { const uint32_t t = pop32(); m68k_w32(SP, m68k_r32(at(t) + TEXT)); return 1; }
    case 0xA9D0: { const uint32_t t = pop32(); Port p = borrow(t); calculate(t); give_back(t, &p); return 1; }
    case 0xA9D1: {                                                              /* TESetSelect */
        const uint32_t t = pop32();
        int b = clamp((int)pop32(), 0, length(t)), a = clamp((int)pop32(), 0, length(t));
        if (a > b) a = b;
        Port p = borrow(t);
        mark(t, 0);
        m68k_w16(at(t) + SEL_START, (uint32_t)a); m68k_w16(at(t) + SEL_END, (uint32_t)b);
        wr(at(t) + SIDE, 0);
        mark(t, 1);
        show_selection(t);
        if (styled(t)) forget_style(t);
        give_back(t, &p);
        return 1;
    }
    case 0xA9D3: {                                                              /* TEUpdate */
        const uint32_t t = pop32(), r = pop32();
        const Box u = box_at(r);
        Port p = borrow(t);
        const uint32_t clip = m68k_r32(the_port() + CLIP_RGN), part = new_rgn();
        rect_rgn(part, u.top, u.left, u.bottom, u.right);
        sect(clip, part, clip);
        dispose_rgn(part);
        for (int i = 0; i < lines(t); i++) draw_text(t, i);
        if (active(t) && start(t) < end(t)) invert_range(t, start(t), end(t));
        else if (caret_shown(t)) flip_caret(t);
        give_back(t, &p);
        return 1;
    }
    case 0xA9D8: case 0xA9D9: {                                                 /* TEActivate, TEDeactivate */
        const uint32_t t = pop32();
        const int on = word == 0xA9D8;
        if (active(t) == on) return 1;
        Port p = borrow(t);
        if (!on) mark(t, 0);
        m68k_w8(at(t) + ACTIVE, on ? 0xFF : 0);
        if (on && start(t) < end(t)) mark(t, 1);
        else if (on) wr(at(t) + CARET_ON, 255);
        give_back(t, &p);
        return 1;
    }
    case 0xA9DA: {                                                              /* TEIdle */
        const uint32_t t = pop32();
        if (!active(t) || start(t) != end(t)) return 1;
        const uint32_t now = ticks();
        if (now < m68k_r32(at(t) + CARET_TIME)) return 1;
        Port p = borrow(t);
        const int shown = caret_shown(t);
        flip_caret(t);
        wr(at(t) + CARET_ON, shown ? 255 : -1);
        m68k_w32(at(t) + CARET_TIME, now + m68k_r32(BLINK_TIME));
        give_back(t, &p);
        return 1;
    }
    case 0xA9D4: { const uint32_t t = pop32(); const int extend = pop16() >> 8 != 0, v = pops(), h = pops(); click(t, v, h, extend); return 1; }
    case 0xA9DC: { const uint32_t t = pop32(); key(t, (int)pop16() & 0xFF); return 1; }
    case 0xA9D5: copy_out(pop32()); return 1;
    case 0xA9D6: { const uint32_t t = pop32(); copy_out(t); replace(t, start(t), end(t), 0, 0, start(t), start(t), 0, 1); return 1; }
    case 0xA9D7: { const uint32_t t = pop32(); replace(t, start(t), end(t), 0, 0, start(t), start(t), 0, 1); return 1; }
    case 0xA9DB: {                                                              /* TEPaste */
        const uint32_t t = pop32();
        const int n = (int)m68k_r16(SCRAP_LENGTH), a = start(t);
        if (!n && styled(t)) return 1;
        guest_bytes(at(m68k_r32(SCRAP)), n & 0x7FFF, bytes);
        replace(t, a, end(t), bytes, n & 0x7FFF, a + (n & 0x7FFF), a + (n & 0x7FFF), 0, 1);
        return 1;
    }
    case 0xA9DE: {                                                              /* TEInsert */
        const uint32_t t = pop32();
        const int n = clamp((int)pop32(), 0, 32767), a = start(t), b = end(t);
        guest_bytes(pop32(), n, bytes);
        replace(t, a, a, bytes, n, a + n, b + n, 0, 0);
        return 1;
    }
    case 0xA9DF: { const uint32_t t = pop32(); wr(at(t) + JUST, pops()); return 1; }
    case 0xA9DD: case 0xA812: {                                                 /* TEScroll, TEPinScroll */
        const uint32_t t = pop32();
        const int down = pops(), across = pops();
        Port p = borrow(t);
        if (word == 0xA9DD) scroll(t, across, down); else pinned(t, across, down);
        give_back(t, &p);
        return 1;
    }
    case 0xA811: { const uint32_t t = pop32(); Port p = borrow(t); show_selection(t); give_back(t, &p); return 1; }
    case 0xA813: { const uint32_t t = pop32(); const int on = pop16() >> 8 != 0; m68k_w8(ours(t) + O_FLAGS, (m68k_r8(ours(t) + O_FLAGS) & ~(uint32_t)AUTO_VIEW) | (on ? AUTO_VIEW : 0)); return 1; }
    case 0xA83C: {                                                              /* TEGetOffset */
        const uint32_t t = pop32();
        const int v = pops(), h = pops();
        Port p = borrow(t);
        m68k_w16(SP, (uint32_t)offset_at(t, v, h));
        give_back(t, &p);
        return 1;
    }
    case 0xA83D: return styles_call(pops());
    default: return 0;
    }
}

int te_trap(uint16_t word)
{
    const uint16_t w = word & ~0x0400;
    if (!((w >= 0xA9CB && w <= 0xA9DF && w != 0xA9CC && w != 0xA9CE) || w == 0xA811 || w == 0xA812 || w == 0xA813 || (w >= 0xA83C && w <= 0xA83E))) return 0;
    const uint32_t ret = m68k_r32(SP), sp = SP;
    if (word & 0x0400) SP += 4;
    if (!edit_trap(w)) { SP = sp; return 0; }
    if (word & 0x0400) { SP -= 4; m68k_w32(SP, ret); }
    return 1;
}
