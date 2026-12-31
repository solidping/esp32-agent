#pragma once

// How this board does, sent to CONFIG_AGENT_REPORT_URL a few minutes after the start, then every 4 hours. Only when
// its owner chose so on the setup page. It names the board by a random number, and says nothing about its network, its
// server or its checks: what it says is in README.md.

// Counts the crashes of this version. Call it after start_init and settings_init.
void report_init(void);

// Sends the report when it is time. For the task of the updates only: TLS runs on it, and a new firmware says nothing
// before it is kept.
void report_tick(void);
