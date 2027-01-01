/* dialogs.h - the Dialog Manager and TETextBox, for hosts that have mr_toolbox().
 *
 * (dialog.c is the simple one of the runtime's own Toolbox.) Dialogs, their item lists and
 * what is in them are where a Mac has them, in guest memory. Editable text is TextEdit's. */
#ifndef MACRECOMP_DIALOGS_H
#define MACRECOMP_DIALOGS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int dm_trap(uint16_t word);         /* carries out a Dialog Manager call or TETextBox, or returns 0 */

#ifdef __cplusplus
}
#endif
#endif
