/* appletalk.h - AppleTalk for lifted programs: the .MPP and .ATP drivers.
 *
 * Covers what an application calls directly: DDP sockets with their listeners,
 * NBP names, and ATP requests. The network is LocalTalk over UDP (LToUDP), so
 * copies of a program find each other on a LAN with no setup, and so do other
 * LToUDP speakers (Mini vMac builds, AppleTalk routers).
 *
 * The host calls at_trap() with every Toolbox trap, before its own handler, and
 * at_poll() where the program may be interrupted: socket listeners and completion
 * routines are guest code and run from there, or inside at_trap(). */
#ifndef MACRECOMP_APPLETALK_H
#define MACRECOMP_APPLETALK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AT_GUEST_BYTES 1024

/* Joins the network and starts choosing a node number, which takes about half a second and
 * goes on in at_poll(). `block` is AT_GUEST_BYTES of guest memory for the driver's
 * globals; port B is marked free for AppleTalk. Returns 0, or -1 if there is no
 * network: opening .MPP then fails, as with AppleTalk turned off. */
int at_start(uint32_t block);

/* Handles _Open of .MPP and .ATP and _Control and _Close on them; `word` is the
 * whole trap word. Returns 0 if the trap is not for AppleTalk. */
int at_trap(uint16_t word);

/* Receives, runs listeners and completions, repeats and times out requests. */
void at_poll(void);

int at_node(void);          /* our node number; 0 while there is none */

/* ---- the link (ltoudp.c) ----
 * MR_LTOUDP_IF=<IPv4 address> picks the network interface; 127.0.0.1 stays on this
 * machine. By default it is the one that multicast is routed to. */
int  ltoudp_open(void);
void ltoudp_close(void);
void ltoudp_send(const uint8_t *packet, int size);
int  ltoudp_receive(uint8_t *packet, int size);     /* its size; 0: nothing waiting */
uint32_t ltoudp_clock(void);                        /* milliseconds */
void ltoudp_wait(int ms);                           /* until a packet arrives, at most ms */

#ifdef __cplusplus
}
#endif
#endif
