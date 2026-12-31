/* text.h - QuickDraw text with bitmap fonts (FOND with NFNT or FONT resources).
 *
 * The host supplies the font resources, so they can come from any Mac System file, Fonts
 * folder or the program itself. A call that needs an outline or scaled font, fractional
 * widths or a port draw.c does not do is refused before it has any effect. */
#ifndef MACRECOMP_TEXT_H
#define MACRECOMP_TEXT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* From the host's Resource Manager: a handle to the loaded resource, 0 if there is none. */
uint32_t mr_resource(uint32_t type, int id);

/* Set by the host to be told of text about to be drawn (after = 0) and drawn. */
extern void (*tx_drawing)(int after, int count, uint32_t text);

int tx_trap(uint16_t word);         /* carries out a text call, or returns 0 */

#ifdef __cplusplus
}
#endif
#endif
