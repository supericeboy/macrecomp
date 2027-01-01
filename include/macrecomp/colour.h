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
extern int cl_exact;                            /* set: always the nearest entry; else, as on a Mac, by an
                                                   inverse table, which depends on where in the table colours are */
Colour   cl_colour(uint32_t pixel);             /* and back */
uint32_t cl_device_table(void);                 /* TheGDevice's colour table, 0 if it has none */

/* From the host, which keeps track of the palettes of windows and the device's entries they
 * have been given. */
uint32_t mr_palette(uint32_t window);           /* a window's, or 0: that in use in the current port; 0 if none */
int      mr_palette_index(uint32_t palette, int entry);     /* the device's entry it has to itself, or -1 */
void     mr_device_changed(void);               /* entries of TheGDevice's colour table have new colours */

int cl_trap(uint16_t word);                     /* carries out a colour call, or returns 0 */

#ifdef __cplusplus
}
#endif
#endif
