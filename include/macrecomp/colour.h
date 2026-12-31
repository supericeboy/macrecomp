/* colour.h - the Color Manager's matching of colours to pixel values. */
#ifndef MACRECOMP_COLOUR_H
#define MACRECOMP_COLOUR_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { uint16_t red, green, blue; } Colour;

Colour   cl_read(uint32_t at);                  /* an RGBColor in guest memory */
uint32_t cl_pixel(Colour c);                    /* what TheGDevice shows it as */
Colour   cl_colour(uint32_t pixel);             /* and back */
uint32_t cl_device_table(void);                 /* TheGDevice's colour table, 0 if it has none */

int cl_trap(uint16_t word);                     /* carries out a colour call, or returns 0 */

#ifdef __cplusplus
}
#endif
#endif
