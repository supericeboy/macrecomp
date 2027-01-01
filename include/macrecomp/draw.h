/* draw.h - QuickDraw's lines and shapes, in black and white or colour ports.
 *
 * Draws straight into the bitmap or pixel map of the current port, in guest memory. A
 * call that needs something this does not do (a picture or region being recorded, a
 * port with its own drawing procedures, colour patterns, arithmetic modes) is refused
 * before it has any effect, so that a host with another QuickDraw can take it. */
#ifndef MACRECOMP_DRAW_H
#define MACRECOMP_DRAW_H

#include <stdint.h>
#include "macrecomp/region.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Set by the host to be told what changed: the bitmap's base address, and a rectangle
 * counted from its top left corner. */
extern void (*dr_drew)(uint32_t base, int top, int left, int bottom, int right);

int  dr_ready(void);                                /* the current port is one this can draw in */
void dr_paint(const Shape *s, int mode);            /* in it, in the fore colour; a source mode */

/* Makes a region of a round rectangle. */
void dr_round(uint32_t region, int top, int left, int bottom, int right, int width, int height);

int dr_trap(uint16_t word);         /* carries out a drawing call, or returns 0 */

#ifdef __cplusplus
}
#endif
#endif
