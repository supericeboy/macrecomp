/* port.h - drawing ports, pixel maps and off-screen worlds, for hosts that have mr_toolbox().
 *
 * All of them are in guest memory, as on a Mac. */
#ifndef MACRECOMP_PORT_H
#define MACRECOMP_PORT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int pt_trap(uint16_t word);         /* carries out a call about ports or worlds, or returns 0 */

#ifdef __cplusplus
}
#endif
#endif
