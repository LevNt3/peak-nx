/* bp_net.c -- the port plays offline: PEAK's online play needs Steam lobbies, which do not exist here.
 * Sockets answer "no network" (bp_net_shim.c), so nothing waits for a connection. MIT. */
#include <stddef.h>
#include <stdint.h>
#include "bp_net.h"

void   bp_net_init(void) {}
int    bp_net_is_offline(void) { return 1; }
int    bp_net_online(void) { return 0; }
int    bp_net_reachability(void) { return 0; }
void   bp_net_request_online_next_boot(void) {}
int    bp_net_ca_count(void) { return 0; }
size_t bp_net_ca_der(int index, uint8_t *out, size_t cap) { (void)index; (void)out; (void)cap; return 0; }
