/* tedit.h - TextEdit, with and without styles, for hosts that have mr_toolbox().
 *
 * Edit records are where a Mac has them, in guest memory. */
#ifndef MACRECOMP_TEDIT_H
#define MACRECOMP_TEDIT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int te_trap(uint16_t word);         /* carries out a TextEdit call, or returns 0 */

#ifdef __cplusplus
}
#endif
#endif
