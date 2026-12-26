#pragma once

// What tells one board from another. Both names end with the same 4 characters, the end of the MAC address.

void name_init(void); // before wifi_init

const char *name_hotspot(void); // SolidPing-A71C: the hotspot of the setup
const char *name_network(void); // solidping-agent-m5nanoc6-a71c: the board, in the list of a router
