// Settings that are not secret. Secrets go in secrets.h.
#pragma once

// The Worker (no token here: the token is sent in a header from secrets.h).
// The Worker's address goes in config.local.h (not shared), for example:
//   #define WORKER_HOST "umbraco-status-board.<your-subdomain>.workers.dev"
#if __has_include("config.local.h")
#include "config.local.h"
#endif
#ifndef WORKER_HOST
#warning "No config.local.h: set WORKER_HOST to your Worker's address"
#define WORKER_HOST "umbraco-status-board.<your-subdomain>.workers.dev"
#endif
#define WORKER_PORT 443
#define WORKER_PATH "/ws"

// Local time for the screen (POSIX TZ format). India Standard Time = UTC+5:30.
#define TIMEZONE "IST-5:30"
#define NTP_SERVER_1 "time.cloudflare.com"
#define NTP_SERVER_2 "pool.ntp.org"

// Over-the-air updates: the board's name on the network.
#define OTA_HOSTNAME "status-board"

// Nextion screen on a software serial port, so USB stays free for logs and flashing.
// D5 receives from the screen's TX; D6 sends to the screen's RX.
#define PIN_NX_RX D5
#define PIN_NX_TX D6
#define NX_BAUD 9600

// Keep-alive: WebSocket ping frames (Cloudflare answers them without waking the Worker).
#define PING_EVERY_MS 30000
#define PONG_TIMEOUT_MS 10000
#define PINGS_MISSED_BEFORE_DROP 2
#define RECONNECT_EVERY_MS 15000

// If the link stays down this long, restart cleanly (frees fragmented memory).
#define RESTART_AFTER_DOWN_MS (3UL * 60UL * 1000UL)

// Screen brightness (0 to 100): full while anything is red or grey, dimmer when all is fine.
#define BRIGHT_ALERT 100
#define BRIGHT_CALM 50

// Beacon for alerts: red (DOWN or FAILED) swaps red and blue bars like a police
// light; yellow (other alerts) pulses amber. Bar height in pixels, speed in ms,
// and the backlight level between flashes.
#define BEACON_BAR 6
#define BEACON_RED_MS 400
#define BEACON_YELLOW_MS 900
#define BEACON_DIM 35
