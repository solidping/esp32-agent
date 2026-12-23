#pragma once

// The setup page and its small API, served on the hotspot only.
void portal_start(void);
void portal_stop(void);

// Refreshes the list of networks that the page shows.
void portal_scan(void);
