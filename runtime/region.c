/* region.c - QuickDraw's regions, rectangles and points (see region.h).
 *
 * Written from Inside Macintosh I, "QuickDraw"; results are compared with a Quadra's
 * ROM by tools/rom_check.py. */
#include "macrecomp/region.h"
#include "macrecomp/m68k.h"

#include <stdlib.h>
#include <string.h>

#define END 0x7FFF

static uint32_t pop16(void) { const uint32_t v = m68k_r16(SP); SP += 2; return v; }
static uint32_t pop32(void) { const uint32_t v = m68k_r32(SP); SP += 4; return v; }
static int pops(void) { return (int16_t)pop16(); }
static int rd(uint32_t a) { return (int16_t)m68k_r16(a); }
static void result(int yes) { m68k_w8(SP, yes ? 1 : 0); }           /* a Boolean's space is a word; the high byte counts */

static void put_rect(uint32_t at, int t, int l, int b, int r)
{
    m68k_w16(at, (uint32_t)t & 0xFFFF); m68k_w16(at + 2, (uint32_t)l & 0xFFFF);
    m68k_w16(at + 4, (uint32_t)b & 0xFFFF); m68k_w16(at + 6, (uint32_t)r & 0xFFFF);
}

/* ---- shapes ---- */
void shape_init(Shape *s) { memset(s, 0, sizeof *s); }
void shape_free(Shape *s) { free(s->row); free(s->first); free(s->col); shape_init(s); }
void shape_clear(Shape *s) { s->nrows = s->ncols = 0; }
int  shape_is_empty(const Shape *s) { return s->nrows == 0; }

void shape_row(Shape *s, int y, const int16_t *cols, int n)
{
    if (n <= 0) return;
    if (s->nrows + 2 > s->maxrows) {
        s->maxrows = s->maxrows ? s->maxrows * 2 : 64;
        s->row = realloc(s->row, (size_t)s->maxrows * sizeof *s->row);
        s->first = realloc(s->first, (size_t)(s->maxrows + 1) * sizeof *s->first);
    }
    if (s->ncols + n > s->maxcols) {
        s->maxcols = (s->ncols + n) * 2 + 64;
        s->col = realloc(s->col, (size_t)s->maxcols * sizeof *s->col);
    }
    s->row[s->nrows] = (int16_t)y;
    s->first[s->nrows] = s->ncols;
    memcpy(s->col + s->ncols, cols, (size_t)n * sizeof *cols);
    s->ncols += n;
    s->first[++s->nrows] = s->ncols;
}

void shape_rect(Shape *s, int top, int left, int bottom, int right)
{
    const int16_t c[2] = { (int16_t)left, (int16_t)right };
    shape_clear(s);
    if (top >= bottom || left >= right) return;
    shape_row(s, top, c, 2);
    shape_row(s, bottom, c, 2);
}

void shape_read(Shape *s, uint32_t h) { shape_read_at(s, m68k_r32(h)); }

void shape_read_at(Shape *s, uint32_t at)
{
    int16_t c[2048];
    const uint32_t size = m68k_r16(at), end = at + size;
    shape_clear(s);
    if (size <= 10) { shape_rect(s, rd(at + 2), rd(at + 4), rd(at + 6), rd(at + 8)); return; }
    for (at += 10;;) {
        const int y = rd(at);
        int n = 0;
        if (y == END || at >= end) return;
        for (at += 2; at < end && rd(at) != END; at += 2) if (n < 2048) c[n++] = (int16_t)rd(at);
        at += 2;
        shape_row(s, y, c, n);
    }
}

static void box(const Shape *s, int b[4])           /* top, left, bottom, right */
{
    b[0] = b[1] = b[2] = b[3] = 0;
    if (!s->nrows) return;
    b[0] = s->row[0];
    b[2] = s->row[s->nrows - 1];
    b[1] = END; b[3] = -END - 1;
    for (int i = 0; i < s->ncols; i++) {
        if (s->col[i] < b[1]) b[1] = s->col[i];
        if (s->col[i] > b[3]) b[3] = s->col[i];
    }
}

static int is_rect(const Shape *s)
{
    return s->nrows == 2 && s->ncols == 4 && s->col[0] == s->col[2] && s->col[1] == s->col[3];
}

int shape_write(const Shape *s, uint32_t h)
{
    int b[4];
    const int plain = !s->nrows || is_rect(s);
    const uint32_t size = plain ? 10 : 10 + 4 * (uint32_t)s->nrows + 2 * (uint32_t)s->ncols + 2;
    if (!mr_handle_resize(h, size)) return 0;
    uint32_t at = m68k_r32(h);
    box(s, b);
    m68k_w16(at, size);
    for (uint32_t i = 0; i < 4; i++) m68k_w16(at + 2 + 2 * i, (uint32_t)b[i] & 0xFFFF);
    if (plain) return 1;
    at += 10;
    for (int i = 0; i < s->nrows; i++) {
        m68k_w16(at, (uint16_t)s->row[i]); at += 2;
        for (int k = s->first[i]; k < s->first[i + 1]; k++) { m68k_w16(at, (uint16_t)s->col[k]); at += 2; }
        m68k_w16(at, END); at += 2;
    }
    m68k_w16(at, END);
    return 1;
}

/* Stays within what a region can hold: one that covers everything still does. */
static int16_t moved(int v, int by) { v += by; return (int16_t)(v > END - 1 ? END - 1 : v < -END ? -END : v); }

void shape_offset(Shape *s, int dh, int dv)
{
    for (int i = 0; i < s->nrows; i++) s->row[i] = moved(s->row[i], dv);
    for (int i = 0; i < s->ncols; i++) s->col[i] = moved(s->col[i], dh);
}

/* a xor b, both ascending; the result too. */
static int xor_columns(int16_t *out, const int16_t *a, int na, const int16_t *b, int nb)
{
    int i = 0, k = 0, n = 0;
    while (i < na || k < nb) {
        if (k >= nb || (i < na && a[i] < b[k])) out[n++] = a[i++];
        else if (i >= na || b[k] < a[i]) out[n++] = b[k++];
        else { i++; k++; }
    }
    return n;
}

void walk_start(Walk *w, const Shape *s) { w->s = s; w->next = w->n = 0; }

int walk_to(Walk *w, int y)
{
    int16_t t[2048];
    const Shape *s = w->s;
    while (w->next < s->nrows && s->row[w->next] <= y) {
        const int f = s->first[w->next], n = s->first[w->next + 1] - f;
        if (w->n + n <= 2048) {
            w->n = xor_columns(t, w->on, w->n, s->col + f, n);
            memcpy(w->on, t, (size_t)w->n * sizeof *t);
        }
        w->next++;
    }
    return w->next < s->nrows ? s->row[w->next] : END;
}

static int combine_columns(int16_t *out, const int16_t *a, int na, const int16_t *b, int nb, int op)
{
    int i = 0, k = 0, n = 0, was = 0;
    while (i < na || k < nb) {
        const int x = k >= nb || (i < na && a[i] <= b[k]) ? a[i] : b[k];
        if (i < na && a[i] == x) i++;
        if (k < nb && b[k] == x) k++;
        const int in_a = i & 1, in_b = k & 1;
        const int is = op == SECT ? in_a & in_b : op == UNION ? in_a | in_b : op == DIFF ? in_a & !in_b : in_a ^ in_b;
        if (is != was) { out[n++] = (int16_t)x; was = is; }
    }
    return n;
}

void shape_combine(Shape *out, const Shape *a, const Shape *b, int op)
{
    static Walk wa, wb;
    int16_t now[4096], before[4096], change[8192];
    int nb = 0;
    shape_clear(out);
    walk_start(&wa, a);
    walk_start(&wb, b);
    for (int y = a->nrows && (!b->nrows || a->row[0] < b->row[0]) ? a->row[0] : b->nrows ? b->row[0] : END; y != END;) {
        const int ya = walk_to(&wa, y), yb = walk_to(&wb, y);
        const int n = combine_columns(now, wa.on, wa.n, wb.on, wb.n, op);
        shape_row(out, y, change, xor_columns(change, before, nb, now, n));
        memcpy(before, now, (size_t)n * sizeof *now);
        nb = n;
        y = ya < yb ? ya : yb;
    }
}

/* ---- region calls ---- */
static Shape A, B, C;

static void combine(int op)
{
    const uint32_t to = pop32(), b = pop32(), a = pop32();
    shape_read(&A, a);
    shape_read(&B, b);
    shape_combine(&C, &A, &B, op);
    shape_write(&C, to);
}

static void set_rect(uint32_t h, int top, int left, int bottom, int right)
{
    shape_rect(&C, top, left, bottom, right);
    shape_write(&C, h);
}

/* Moves every left edge right by `d` and every right edge left, dropping what closes
 * up (or, with d negative, joining what meets), on each row of the shape. */
static void inset_columns(Shape *out, const Shape *in, int d)
{
    static Walk w;
    int16_t now[4096], before[4096], change[8192];
    int nb = 0;
    shape_clear(out);
    walk_start(&w, in);
    for (int y = in->nrows ? in->row[0] : END; y != END;) {
        const int next = walk_to(&w, y);
        int n = 0;
        for (int i = 0; i + 1 < w.n; i += 2) {
            const int l = w.on[i] + d, r = w.on[i + 1] - d;
            if (l >= r) continue;
            if (n && l <= now[n - 1]) now[n - 1] = (int16_t)r;
            else { now[n++] = (int16_t)l; now[n++] = (int16_t)r; }
        }
        shape_row(out, y, change, xor_columns(change, before, nb, now, n));
        memcpy(before, now, (size_t)n * sizeof *now);
        nb = n;
        y = next;
    }
}

/* The same downwards: a point stays if it is in the shape d rows up and d rows down. */
static void inset_rows(Shape *out, const Shape *in, int d)
{
    Shape up, down;
    if (!d) { shape_clear(out); shape_combine(out, in, in, SECT); return; }
    shape_init(&up); shape_init(&down);
    shape_combine(&up, in, in, SECT);
    shape_combine(&down, in, in, SECT);
    /* Eroding by |d| rows a row at a time joins with every row in between. */
    for (int i = 0; i < abs(d); i++) {
        Shape a, b;
        shape_init(&a); shape_init(&b);
        shape_combine(&a, &up, &up, SECT); shape_combine(&b, &up, &up, SECT);
        shape_offset(&a, 0, 1); shape_offset(&b, 0, -1);
        shape_combine(&down, &a, &b, d > 0 ? SECT : UNION);
        shape_combine(&a, &down, &up, d > 0 ? SECT : UNION);
        { const Shape t = up; up = a; a = t; }
        shape_free(&a); shape_free(&b);
    }
    shape_combine(out, &up, &up, SECT);
    shape_free(&up); shape_free(&down);
}

void shape_inset(Shape *out, const Shape *in, int dh, int dv)
{
    Shape t;
    shape_init(&t);
    inset_columns(&t, in, dh);
    inset_rows(out, &t, dv);
    shape_free(&t);
}

static void inset(uint32_t h, int dh, int dv)
{
    Shape t;
    const uint32_t at = m68k_r32(h);
    if (m68k_r16(at) <= 10) {
        set_rect(h, rd(at + 2) + dv, rd(at + 4) + dh, rd(at + 6) - dv, rd(at + 8) - dh);
        return;
    }
    shape_init(&t);
    shape_read(&A, h);
    inset_columns(&t, &A, dh);
    if (shape_is_empty(&t) && dv < 0) {     /* the ROM goes on with an empty rectangle */
        shape_free(&t);
        shape_write(&t, h);
        put_rect(m68k_r32(h) + 2, dv, 0, -dv, 0);
        return;
    }
    inset_rows(&C, &t, dv);
    shape_free(&t);
    shape_write(&C, h);
}

static int equal(uint32_t a, uint32_t b)
{
    a = m68k_r32(a); b = m68k_r32(b);
    const uint32_t n = m68k_r16(a);
    for (uint32_t i = 0; i < n; i += 2) if (m68k_r16(a + i) != m68k_r16(b + i)) return 0;
    return 1;
}

static int covers(const Shape *s, int top, int left, int bottom, int right)
{
    static Walk w;
    if (left >= right) return 0;
    walk_start(&w, s);
    for (int y = top; y < bottom;) {
        const int next = walk_to(&w, y);
        for (int i = 0; i + 1 < w.n; i += 2) if (w.on[i] < right && w.on[i + 1] > left) return 1;
        y = next;
    }
    return 0;
}

/* In place, so an empty region keeps what its box says. */
void rg_offset(uint32_t h, int dh, int dv)
{
    uint32_t at = m68k_r32(h);
    const uint32_t end = at + m68k_r16(at);
    for (uint32_t k = 2; k < 10; k += 2) m68k_w16(at + k, (uint32_t)(rd(at + k) + (k & 2 ? dv : dh)) & 0xFFFF);
    for (at += 10; at < end && rd(at) != END; at += 2) {
        m68k_w16(at, (uint32_t)(rd(at) + dv) & 0xFFFF);
        for (at += 2; at < end && rd(at) != END; at += 2) m68k_w16(at, (uint32_t)(rd(at) + dh) & 0xFFFF);
    }
}

void rg_copy(uint32_t from, uint32_t to)
{
    const uint32_t size = m68k_r16(m68k_r32(from));
    if (from == to || !mr_handle_resize(to, size)) return;
    const uint32_t a = m68k_r32(from), b = m68k_r32(to);
    for (uint32_t i = 0; i < size; i += 2) m68k_w16(b + i, m68k_r16(a + i));
}

static int region_trap(uint16_t w)
{
    switch (w) {
    case 0xA8D8: {                                              /* NewRgn */
        const uint32_t h = mr_handle_new(10);
        if (h) set_rect(h, 0, 0, 0, 0);
        m68k_w32(SP, h);
        return 1;
    }
    case 0xA8D9: mr_handle_dispose(pop32()); return 1;          /* DisposeRgn */
    case 0xA8DC: {                                              /* CopyRgn */
        const uint32_t to = pop32(), from = pop32();
        rg_copy(from, to);
        return 1;
    }
    case 0xA8DD: set_rect(pop32(), 0, 0, 0, 0); return 1;       /* SetEmptyRgn */
    case 0xA8DE: {                                              /* SetRectRgn(rgn, left, top, right, bottom) */
        const int b = pops(), r = pops(), t = pops(), l = pops();
        set_rect(pop32(), t, l, b, r);
        return 1;
    }
    case 0xA8DF: {                                              /* RectRgn */
        const uint32_t r = pop32();
        set_rect(pop32(), rd(r), rd(r + 2), rd(r + 4), rd(r + 6));
        return 1;
    }
    case 0xA8E0: {                                              /* OffsetRgn */
        const int dv = pops(), dh = pops();
        rg_offset(pop32(), dh, dv);
        return 1;
    }
    case 0xA8E1: { const int dv = pops(), dh = pops(); inset(pop32(), dh, dv); return 1; }
    case 0xA8E2: {                                              /* EmptyRgn */
        const uint32_t at = m68k_r32(pop32());
        result(rd(at + 2) >= rd(at + 6) || rd(at + 4) >= rd(at + 8));
        return 1;
    }
    case 0xA8E3: { const uint32_t b = pop32(), a = pop32(); result(equal(a, b)); return 1; }
    case 0xA8E4: combine(SECT); return 1;
    case 0xA8E5: combine(UNION); return 1;
    case 0xA8E6: combine(DIFF); return 1;
    case 0xA8E7: combine(XOR); return 1;
    case 0xA8E8: {                                              /* PtInRgn(pt, rgn) */
        const uint32_t h = pop32();
        const int v = pops(), x = pops();
        shape_read(&A, h);
        result(covers(&A, v, x, v + 1, x + 1));
        return 1;
    }
    case 0xA8E9: {                                              /* RectInRgn(rect, rgn) */
        const uint32_t h = pop32(), r = pop32();
        shape_read(&A, h);
        result(covers(&A, rd(r), rd(r + 2), rd(r + 4), rd(r + 6)));
        return 1;
    }
    default: return 0;
    }
}

/* ---- rectangles and points ---- */
static int least(int a, int b) { return a < b ? a : b; }
static int most(int a, int b) { return a > b ? a : b; }
static int empty(uint32_t r) { return rd(r) >= rd(r + 4) || rd(r + 2) >= rd(r + 6); }

static int rect_trap(uint16_t w)
{
    switch (w) {
    case 0xA8A7: {                                              /* SetRect(r, left, top, right, bottom) */
        const int b = pops(), r = pops(), t = pops(), l = pops();
        put_rect(pop32(), t, l, b, r);
        return 1;
    }
    case 0xA8A8: {                                              /* OffsetRect */
        const int dv = pops(), dh = pops();
        const uint32_t r = pop32();
        put_rect(r, rd(r) + dv, rd(r + 2) + dh, rd(r + 4) + dv, rd(r + 6) + dh);
        return 1;
    }
    case 0xA8A9: {                                              /* InsetRect */
        const int dv = pops(), dh = pops();
        const uint32_t r = pop32();
        /* Not made (0,0,0,0) if that empties it, whatever Inside Macintosh says. */
        put_rect(r, rd(r) + dv, rd(r + 2) + dh, rd(r + 4) - dv, rd(r + 6) - dh);
        return 1;
    }
    case 0xA8AA: {                                              /* SectRect */
        const uint32_t to = pop32(), b = pop32(), a = pop32();
        const int t = most(rd(a), rd(b)), l = most(rd(a + 2), rd(b + 2)), q = least(rd(a + 4), rd(b + 4)), r = least(rd(a + 6), rd(b + 6));
        const int some = t < q && l < r;
        if (some) put_rect(to, t, l, q, r); else put_rect(to, 0, 0, 0, 0);
        result(some);
        return 1;
    }
    case 0xA8AB: {                                              /* UnionRect */
        const uint32_t to = pop32(), b = pop32(), a = pop32();
        put_rect(to, least(rd(a), rd(b)), least(rd(a + 2), rd(b + 2)), most(rd(a + 4), rd(b + 4)), most(rd(a + 6), rd(b + 6)));
        return 1;
    }
    case 0xA8AC: {                                              /* Pt2Rect */
        const uint32_t to = pop32();
        const int v2 = pops(), h2 = pops(), v1 = pops(), h1 = pops();
        put_rect(to, least(v1, v2), least(h1, h2), most(v1, v2), most(h1, h2));
        return 1;
    }
    case 0xA8AD: {                                              /* PtInRect(pt, r) */
        const uint32_t r = pop32();
        const int v = pops(), h = pops();
        result(v >= rd(r) && v < rd(r + 4) && h >= rd(r + 2) && h < rd(r + 6));
        return 1;
    }
    case 0xA8AE: { const uint32_t r = pop32(); result(empty(r)); return 1; }
    case 0xA8A6: {                                              /* EqualRect */
        const uint32_t b = pop32(), a = pop32();
        result(m68k_r32(a) == m68k_r32(b) && m68k_r32(a + 4) == m68k_r32(b + 4));
        return 1;
    }
    case 0xA87E: case 0xA87F: {                                 /* AddPt, SubPt(src, &dst) */
        const uint32_t to = pop32();
        const int v = pops(), h = pops(), sign = w == 0xA87E ? 1 : -1;
        m68k_w16(to, (uint32_t)(rd(to) + sign * v) & 0xFFFF);
        m68k_w16(to + 2, (uint32_t)(rd(to + 2) + sign * h) & 0xFFFF);
        return 1;
    }
    case 0xA880: {                                              /* SetPt(pt, h, v) */
        const uint32_t v = pop16(), h = pop16(), to = pop32();
        m68k_w16(to, v); m68k_w16(to + 2, h);
        return 1;
    }
    case 0xA881: { const uint32_t b = pop32(), a = pop32(); result(a == b); return 1; }
    default: return 0;
    }
}

int rg_trap(uint16_t word)
{
    if (!(word & 0x0800)) return 0;
    if (!(word & 0x0400)) return region_trap(word) || rect_trap(word);
    const uint32_t ret = m68k_r32(SP), sp = SP;
    SP += 4;
    if (!region_trap((uint16_t)(word & ~0x0400)) && !rect_trap((uint16_t)(word & ~0x0400))) { SP = sp; return 0; }
    SP -= 4;
    m68k_w32(SP, ret);
    return 1;
}
