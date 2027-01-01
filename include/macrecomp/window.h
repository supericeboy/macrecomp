/* window.h - the Window Manager, with the standard document and dialog windows.
 *
 * Windows, their regions and the list of them are where a Mac has them, in guest memory,
 * so a host's own Window Manager can share them with this one. Whatever else is needed is
 * called as the program would, through mr_toolbox(), from whoever does it. */
#ifndef MACRECOMP_WINDOW_H
#define MACRECOMP_WINDOW_H

#include <stdint.h>
#include "macrecomp/region.h"
#include "macrecomp/text.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- from the host ---- */
void     mr_toolbox(uint16_t word);             /* a Toolbox call, its arguments on the guest's stack */
void     mr_call(uint32_t proc);                /* a routine of the program's, likewise, until it returns */
uint32_t mr_pointer_new(uint32_t size);         /* 0: no memory */
void     mr_pointer_dispose(uint32_t pointer);

enum { WDEF_DOCUMENT, WDEF_OTHER };
int      mr_window_style(uint32_t definition);  /* what a window's definition function (a handle) is */
void     mr_front_changed(void);                /* there may be another window in front: palettes follow it */
void     mr_window_closed(uint32_t window);

int wm_trap(uint16_t word);         /* carries out a Window Manager call, or returns 0 */

#ifdef __cplusplus
}
#endif
#endif
