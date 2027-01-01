/* control.h - the Control Manager, with the standard buttons, check boxes, radio buttons
 * and scroll bars. Controls are where a Mac has them, in guest memory; those with a
 * definition function of their own are drawn and tried by it. */
#ifndef MACRECOMP_CONTROL_H
#define MACRECOMP_CONTROL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { CDEF_BUTTONS, CDEF_SCROLL_BAR, CDEF_OTHER };
int mr_control_style(uint32_t definition);      /* from the host: what a definition function (a handle) is */

int cm_trap(uint16_t word);         /* carries out a Control Manager call, or returns 0 */

#ifdef __cplusplus
}
#endif
#endif
