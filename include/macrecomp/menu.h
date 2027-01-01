/* menu.h - the Menu Manager, with the standard menu bar and menus.
 *
 * The menu list and the menus are where a Mac has them, in guest memory. Menus with a
 * definition procedure of their own are drawn and tracked by it. A program with
 * hierarchical menus is left to the host as far as choosing from them goes. */
#ifndef MACRECOMP_MENU_H
#define MACRECOMP_MENU_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* From the host: whether a definition procedure (a handle, 0 for that of the bar in use) is the system's. */
int mr_menu_is_standard(uint32_t definition);

int mm_trap(uint16_t word);         /* carries out a Menu Manager call, or returns 0 */

#ifdef __cplusplus
}
#endif
#endif
