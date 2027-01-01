/* guest.h - what the managers written on top of the rest of the Toolbox share: arguments on
 * the guest's stack, calls through mr_toolbox(), regions, ports and colours. */
#ifndef MACRECOMP_GUEST_H
#define MACRECOMP_GUEST_H

#include "macrecomp/window.h"
#include "macrecomp/colour.h"
#include "macrecomp/m68k.h"

#ifdef __GNUC__
#pragma GCC diagnostic ignored "-Wunused-function"
#endif

static uint32_t pop16(void) { const uint32_t v = m68k_r16(SP); SP += 2; return v; }
static uint32_t pop32(void) { const uint32_t v = m68k_r32(SP); SP += 4; return v; }
static int pops(void) { return (int16_t)pop16(); }
static int rd(uint32_t a) { return (int16_t)m68k_r16(a); }
static void wr(uint32_t a, int v) { m68k_w16(a, (uint32_t)v & 0xFFFF); }
static void push16(int v) { SP -= 2; wr(SP, v); }
static void push32(uint32_t v) { SP -= 4; m68k_w32(SP, v); }
static void result(int yes) { m68k_w8(SP, yes ? 1 : 0); }

enum { PORT_BITS = 2, PORT_VERSION = 6, PORT_RECT = 16, VIS_RGN = 24, CLIP_RGN = 28, MAIN_DEVICE = 0x8A4, WMGR_CPORT = 0xD2C };

/* ---- the Toolbox ---- */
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

/* ---- drawing ---- */
typedef struct { int v[3]; } Rgb;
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

static Rgb halfway(Rgb a, Rgb ground)            /* what the device has nearest to half way between them */
{
    const Colour half = { (uint16_t)((a.v[0] + ground.v[0] + 1) / 2), (uint16_t)((a.v[1] + ground.v[1] + 1) / 2), (uint16_t)((a.v[2] + ground.v[2] + 1) / 2) };
    const Colour c = cl_colour(cl_pixel(half));
    return (Rgb){ { c.red, c.green, c.blue } };
}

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

static Box box_at(uint32_t r) { const Box b = { rd(r), rd(r + 2), rd(r + 4), rd(r + 6) }; return b; }

static void text_plain(void)                    /* the system font, the pen as in a new port */
{
    push16(0); mr_toolbox(0xA887);
    push16(0); mr_toolbox(0xA888);
    push16(1); mr_toolbox(0xA889);
    push16(0); mr_toolbox(0xA88A);
    mr_toolbox(0xA89E);
}
/* Calls the routine in a handle, its arguments on the stack; it must not move meanwhile. */
static void call_handle(uint32_t h)
{
    const M68K saved = M;
    M.a[0] = h; mr_toolbox(0xA069);             /* HGetState */
    const uint32_t state = M.d[0];
    M = saved; M.a[0] = h; mr_toolbox(0xA029);  /* HLock */
    M = saved;
    mr_call(m68k_r32(h));
    const M68K now = M;
    M.a[0] = h; M.d[0] = state; mr_toolbox(0xA06A);     /* HSetState */
    M = now;
}

/* ---- the mouse ---- */
static void mouse(int *v, int *h)               /* in the port's coordinates */
{
    push32(0);
    call1(0xA972, SP);
    *v = rd(SP); *h = rd(SP + 2);
    SP += 4;
}
static int still_down(void) { return asks(0xA973); }
static void pause(uint32_t ticks)
{
    const M68K saved = M;
    M.a[0] = ticks;
    mr_toolbox(0xA03B);                         /* Delay */
    M = saved;
}
static uint32_t first_window(void) { return m68k_r32(0x9D6); }

static int text_width(uint32_t text) { push16(0); call1(0xA88C, text); return pops(); }
static void text_at(int v, int h, uint32_t text) { push16(h); push16(v); mr_toolbox(0xA893); call1(0xA884, text); }

#endif
