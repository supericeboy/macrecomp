/* toolutil.h - the parts of the Toolbox that only compute: fixed-point arithmetic,
 * SANE, string comparison and conversion, dates, colour conversion.
 *
 * They use nothing but guest memory, so they work with this runtime and with a host's
 * own Toolbox (MACRECOMP_HOST) alike. */
#ifndef MACRECOMP_TOOLUTIL_H
#define MACRECOMP_TOOLUTIL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Carries out the trap and returns 1, or returns 0 and changes nothing if it is not
 * one of these (some packages have calls that need other managers). An auto-pop trap
 * leaves its return address on the stack. */
int tu_trap(uint16_t word);

/* ---- SANE extended numbers (sane.c) ---- */
typedef struct {
    int s;              /* sign: 1 negative */
    int e;              /* biased exponent; 0x7FFF infinity (m 0) or NaN */
    uint64_t m;         /* the value is m * 2^(e - 16383 - 63) */
} Ext;

Ext  ext_read(uint32_t a);                      /* 10 bytes of guest memory */
void ext_write(uint32_t a, Ext x);
Ext  ext_from_double(double v);
double ext_to_double(Ext x);
int  sane_fp68k(int op, uint32_t dst, uint32_t src, uint32_t src2);     /* 0: not done here */
int  sane_elems(int op, uint32_t dst, uint32_t src, uint32_t src2);
int  sane_operands(int elems, int op);          /* how many addresses the call pushes */

#ifdef __cplusplus
}
#endif
#endif
