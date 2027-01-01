/* lists.h - the List Manager (PACK 0), for hosts that have mr_toolbox().
 *
 * Lists are where a Mac has them, in guest memory. A program's own 'LDEF' runs as it is. */
#ifndef MACRECOMP_LISTS_H
#define MACRECOMP_LISTS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int lm_trap(uint16_t word);         /* carries out a List Manager call, or returns 0 */

#ifdef __cplusplus
}
#endif
#endif
