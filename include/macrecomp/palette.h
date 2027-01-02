/* palette.h - the Palette Manager, for hosts that have mr_toolbox().
 *
 * Palettes are in guest memory, as on a Mac. Which window has which, and which entries of the
 * screen's colour table animated colours have to themselves, is kept here. */
#ifndef MACRECOMP_PALETTE_H
#define MACRECOMP_PALETTE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int      pm_trap(uint16_t word);                /* carries out a Palette Manager call, or returns 0 */
uint32_t pm_palette(uint32_t window);           /* a window's, or 0: that in use in the current port; 0 if none */
int      pm_index(uint32_t palette, int entry); /* the screen's entry it has to itself, or -1 */
void     pm_front_changed(void);                /* from the host: another window may be in front */
void     pm_window_closed(uint32_t window);
void     pm_reset(void);                        /* forgets all of it: the memory is another's now */

#ifdef __cplusplus
}
#endif
#endif
