#pragma once

// What a wired board answers to during its setup.
#define SETUP_NAME "solidping.local"

// Leads to the setup page. On the hotspot, every name has its address, so that phones find it. On a cable, only
// SETUP_NAME does.
void dns_start(void);
void dns_stop(void);
