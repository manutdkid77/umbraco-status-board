// Umbraco Cloud status board: D1 mini (ESP8266) + Nextion NX3224T028.
//
// Connects once to the Worker over a checked TLS WebSocket, sends its token in a
// header, keeps the link alive with WebSocket pings, and draws every snapshot the
// Worker sends. A tap on the screen sends "DISMISS <id>" (never for DOWN).
//
// The screen file (made once in Nextion Editor, see firmware/NEXTION.md) holds
// only an empty page and three fonts. This code draws everything else, and the
// screen reports each touch as x, y (sendxy=1).
//
// USB serial (115200 baud) is used only for logs. Secrets are never printed.

#include <ESP8266WiFi.h>
#include <ArduinoOTA.h>
#include <SoftwareSerial.h>
#include <WebSocketsClient.h>
#include <time.h>
#include "config.h"
#include "secrets.h"
#include "certs.h"

SoftwareSerial nx(PIN_NX_RX, PIN_NX_TX);
WebSocketsClient ws;
BearSSL::X509List trust;

// ---------------------------------------------------------------- state

enum Kind : uint8_t { K_DOWN, K_UNKNOWN, K_ALERT, K_TEST, K_UP, K_NONE };

struct Item {
  uint32_t id;
  Kind kind;
  char a[34];      // host, or project
  char b[34];      // alert name (ALERT, TEST)
  char code[6];    // last status code (DOWN), "-" if none yet
  uint32_t t1;     // DOWN/UP/UNKNOWN: down since. ALERT/TEST: received at
  uint32_t t2;     // UP: up at. ALERT/TEST: clears at
  uint32_t t3;     // UP: clears at
};

const int MAX_ITEMS = 12;
Item items[MAX_ITEMS];
int itemCount = 0;        // items kept (at most MAX_ITEMS)
int totalCount = 0;       // items the Worker reported
uint32_t changedAt = 0;   // Worker's time of last change
bool haveState = false;   // at least one snapshot received
bool live = false;        // WebSocket connected
time_t lostAt = 0;        // when the link was lost (for "stale")
unsigned long downSinceMs = 0;
bool otaRunning = false;

int rowItem[3] = {-1, -1, -1};  // which item each list row shows
int bigItem = -1;               // which item the big view shows
int urgency = 0;                // beacon: 0 none, 1 yellow, 2 red
unsigned long beaconMs = 0;
bool beaconPhase = false;

// ---------------------------------------------------------------- helpers

uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}

// Faded colour for the stale view (the Nextion has no transparency).
uint16_t fade(uint16_t c) {
  uint8_t r = (c >> 8) & 0xF8, g = (c >> 3) & 0xFC, b = (c << 3) & 0xF8;
  const uint8_t base = 0x2a;
  return rgb((r * 45 + base * 55) / 100, (g * 45 + base * 55) / 100, (b * 45 + base * 55) / 100);
}

const uint16_t C_NAVY = rgb(0x1b, 0x2a, 0x4a);
const uint16_t C_GREEN = rgb(0x0a, 0x7d, 0x3b);
const uint16_t C_RED = rgb(0xc6, 0x28, 0x28);
const uint16_t C_AMBER = rgb(0xf9, 0xa8, 0x25);
const uint16_t C_BLUE = rgb(0x15, 0x65, 0xc0);
const uint16_t C_GREY = rgb(0x5f, 0x66, 0x70);
const uint16_t C_DARK = rgb(0x0d, 0x15, 0x26);
const uint16_t C_WHITE = rgb(0xff, 0xff, 0xff);
const uint16_t C_INK = rgb(0x1d, 0x23, 0x30);
const uint16_t C_MUTED = rgb(0xaa, 0xb4, 0xc6);
const uint16_t C_STALEBAR = rgb(0x4a, 0x4f, 0x57);
const uint16_t C_DOT_LIVE = rgb(0x3d, 0xdc, 0x84);
const uint16_t C_DOT_LOST = rgb(0xff, 0x52, 0x52);
const uint16_t C_TINT_RED = rgb(0x3a, 0x14, 0x14);
const uint16_t C_TINT_AMBER = rgb(0x3a, 0x30, 0x10);
const uint16_t C_TINT_BLUE = rgb(0x10, 0x25, 0x3f);
const uint16_t C_TINT_GREY = rgb(0x25, 0x29, 0x2f);
const uint16_t C_TINT_GREEN = rgb(0x0e, 0x2e, 0x1c);

uint16_t kindColour(Kind k) {
  switch (k) {
    case K_DOWN: return C_RED;
    case K_UNKNOWN: return C_GREY;
    case K_ALERT: return C_AMBER;
    case K_TEST: return C_BLUE;
    default: return C_GREEN;
  }
}
uint16_t kindTint(Kind k) {
  switch (k) {
    case K_DOWN: return C_TINT_RED;
    case K_UNKNOWN: return C_TINT_GREY;
    case K_ALERT: return C_TINT_AMBER;
    case K_TEST: return C_TINT_BLUE;
    default: return C_TINT_GREEN;
  }
}
// Alert steps from Umbraco Cloud arrive as the end of the name, for example
// "Deployment_completed". Completed shows green, failed and timed out red.
// Autoheal means Umbraco Cloud fixed something itself: teal HEALED, no flashing.
enum AlertTone : uint8_t { T_NORMAL, T_DONE, T_FAILED, T_HEALED };
const uint16_t C_TEAL = rgb(0x00, 0x89, 0x7b);
const uint16_t C_TINT_TEAL = rgb(0x0a, 0x2a, 0x27);
bool endsWith(const char* s, const char* end) {
  size_t a = strlen(s), b = strlen(end);
  return a >= b && !strcmp(s + a - b, end);
}
uint8_t alertTone(const Item& it) {
  if (it.kind != K_ALERT) return T_NORMAL;
  if (endsWith(it.b, "_completed")) return T_DONE;
  if (endsWith(it.b, "_failed") || endsWith(it.b, "_timed_out")) return T_FAILED;
  if (!strncmp(it.b, "DDoS", 4)) return T_FAILED;  // an attack is red, whatever the details say
  if (!strncmp(it.b, "Autoheal", 8)) return T_HEALED;
  return T_NORMAL;
}
uint16_t itemColour(const Item& it) {
  uint8_t t = alertTone(it);
  return t == T_DONE ? C_GREEN : t == T_FAILED ? C_RED : t == T_HEALED ? C_TEAL : kindColour(it.kind);
}
uint16_t itemTint(const Item& it) {
  uint8_t t = alertTone(it);
  return t == T_DONE ? C_TINT_GREEN : t == T_FAILED ? C_TINT_RED : t == T_HEALED ? C_TINT_TEAL : kindTint(it.kind);
}
uint16_t itemInk(const Item& it) { return it.kind == K_ALERT && alertTone(it) == T_NORMAL ? C_INK : C_WHITE; }
const char* itemWord(const Item& it) {
  uint8_t t = alertTone(it);
  if (t == T_FAILED && !strncmp(it.b, "DDoS", 4)) return "ATTACK";
  return t == T_DONE ? "DONE" : t == T_FAILED ? "FAILED" : t == T_HEALED ? "HEALED" : nullptr;
}

const char* kindWord(Kind k) {
  switch (k) {
    case K_DOWN: return "DOWN";
    case K_UNKNOWN: return "UNKNOWN";
    case K_ALERT: return "ALERT";
    case K_TEST: return "TEST";
    case K_UP: return "UP";
    default: return "";
  }
}

bool clockSet() { return time(nullptr) > 1700000000; }

// "09:37" in local time, or "--:--".
String hhmm(time_t t) {
  if (t < 1700000000) return "--:--";
  struct tm tmv;
  localtime_r(&t, &tmv);
  char buf[6];
  snprintf(buf, sizeof(buf), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
  return String(buf);
}

// "21 min", "3 h 5 min", "2 days".
String span(long seconds) {
  if (seconds < 0) seconds = 0;
  long m = seconds / 60;
  char buf[20];
  if (m < 60) snprintf(buf, sizeof(buf), "%ld min", m);
  else if (m < 48 * 60) snprintf(buf, sizeof(buf), "%ld h %ld min", m / 60, m % 60);
  else snprintf(buf, sizeof(buf), "%ld days", m / 1440);
  return String(buf);
}

// Names arrive with "_" for spaces; keep plain ASCII and cut long ones.
String nice(const char* s, size_t max) {
  String out;
  for (const char* p = s; *p; p++) out += (*p == '_') ? ' ' : *p;
  if (out.length() > max) out = out.substring(0, max - 3) + "...";
  return out;
}

// ---------------------------------------------------------------- Nextion drawing
//
// The screen file holds only an empty page and three fonts (0: Arial 16,
// 1: Arial 24, 2: Arial 48 bold). Everything is drawn from here with "fill"
// (rectangle) and "xstr" (text in a box with its own background). Each area of
// the screen is a "region"; a region is only redrawn when its command changes,
// because 9600 baud is slow (about 1 ms per character).

enum Region {
  R_TOPBAR, R_DOT, R_TITLE, R_CLOCK,
  R_BODY, R_BIG, R_LINE1, R_LINE2,
  R_ROWS,                       // 3 rows x 4 regions: tag, name, sub, info
  R_MORE = R_ROWS + 12,
  R_BOTTOM,
  R_COUNT
};
uint32_t drawn[R_COUNT];  // hash of the last command sent per region, 0 = unknown

uint32_t fnv(const String& s) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < s.length(); i++) { h ^= (uint8_t)s[i]; h *= 16777619u; }
  return h ? h : 1;
}

void nxCmd(const String& cmd) {
  nx.print(cmd);
  nx.write(0xFF); nx.write(0xFF); nx.write(0xFF);
}

// Sends cmd if this region shows something else now. "tag" adds to the
// comparison without being sent (used so a new view repaints its background).
bool draw(int region, const String& cmd, const char* tag = "") {
  uint32_t h = fnv(cmd + tag);
  if (drawn[region] == h) return false;
  drawn[region] = h;
  nxCmd(cmd);
  return true;
}
void forget(int from, int to) { for (int i = from; i <= to; i++) drawn[i] = 0; }
void forgetScreen() { forget(0, R_COUNT - 1); }

String fillCmd(int x, int y, int w, int h, uint16_t c) {
  char buf[48];
  snprintf(buf, sizeof(buf), "fill %d,%d,%d,%d,%u", x, y, w, h, c);
  return String(buf);
}
// xcen: 0 left, 1 centre, 2 right. Text is always centred vertically.
String textCmd(int x, int y, int w, int h, int font, uint16_t ink, uint16_t bg, int xcen, String text) {
  text.replace("\"", "'");
  char buf[64];
  snprintf(buf, sizeof(buf), "xstr %d,%d,%d,%d,%d,%u,%u,%d,1,1,\"", x, y, w, h, font, ink, bg, xcen);
  return String(buf) + text + "\"";
}

int brightness = -1;
void setBrightness(int v) {
  if (v == brightness) return;
  brightness = v;
  nxCmd("dim=" + String(v));
}

const uint16_t C_BOTTOM_INK = rgb(0xc9, 0xd2, 0xe3);
const int ROW_Y0 = 28, ROW_H = 46, ROW_STEP = 47;

void drawTop(const char* title, uint16_t bar, int dot) {  // dot: 0 none, 1 live, 2 lost
  if (draw(R_TOPBAR, fillCmd(0, 0, 320, 28, bar))) forget(R_DOT, R_CLOCK);
  draw(R_DOT, fillCmd(5, 9, 10, 10, dot == 0 ? bar : (dot == 1 ? C_DOT_LIVE : C_DOT_LOST)));
  draw(R_TITLE, textCmd(18, 0, 232, 28, 0, C_WHITE, bar, 0, title));
  draw(R_CLOCK, textCmd(250, 0, 70, 28, 0, C_WHITE, bar, 1, hhmm(time(nullptr))));
}

void drawBottom(const String& text, uint16_t bar, uint16_t ink) {
  draw(R_BOTTOM, textCmd(0, 212, 320, 28, 0, ink, bar, 0, " " + text));
}

// Paints the body background when the view or its colour changes, and then
// makes every text in the body draw again.
void body(uint16_t bg, const char* view) {
  if (draw(R_BODY, fillCmd(0, 28, 320, 184, bg), view)) forget(R_BIG, R_MORE);
}

// Up to three lines (big word, line 1, line 2), centred as one block in the
// body (y 28 to 212). Empty lines take no space. A different set of lines
// repaints the body, so nothing is left behind from the last layout.
void bigView(uint16_t bg, uint16_t ink, const String& big, const String& l1, const String& l2) {
  const int H_BIG = 56, H_L1 = 30, H_L2 = 24, GAP = 6, MID = 120;
  bool hb = big.length() > 0, h1 = l1.length() > 0, h2 = l2.length() > 0;
  char view[8];
  snprintf(view, sizeof(view), "big%d%d%d", hb, h1, h2);
  body(bg, view);
  int n = hb + h1 + h2;
  int total = (hb ? H_BIG : 0) + (h1 ? H_L1 : 0) + (h2 ? H_L2 : 0) + (n > 1 ? (n - 1) * GAP : 0);
  int y = MID - total / 2;
  if (hb) { draw(R_BIG, textCmd(0, y, 320, H_BIG, 2, ink, bg, 1, big)); y += H_BIG + GAP; }
  if (h1) { draw(R_LINE1, textCmd(0, y, 320, H_L1, 1, ink, bg, 1, l1)); y += H_L1 + GAP; }
  if (h2) { draw(R_LINE2, textCmd(0, y, 320, H_L2, 0, ink, bg, 1, l2)); }
}

int severity(Kind k) { return (int)k; }  // enum order is the display order

void sortItems() {
  for (int i = 1; i < itemCount; i++) {  // stable insertion sort, worst first
    Item x = items[i];
    int j = i - 1;
    while (j >= 0 && severity(items[j].kind) > severity(x.kind)) { items[j + 1] = items[j]; j--; }
    items[j + 1] = x;
  }
}

void drawItemBig(const Item& it, bool stale) {
  time_t now = time(nullptr);
  uint16_t bg = itemColour(it);
  uint16_t ink = itemInk(it);
  String big, l1, l2, bottom;
  switch (it.kind) {
    case K_DOWN:
      big = "DOWN"; l1 = nice(it.a, 24);
      l2 = String(strcmp(it.code, "-") == 0 ? "No answer yet" : (strcmp(it.code, "0") == 0 ? "No answer" : String("Error ") + it.code))
           + " - since " + hhmm(it.t1) + " (" + span(now - it.t1) + ")";
      bottom = "Checking every minute";
      break;
    case K_UNKNOWN:
      big = "UNKNOWN"; l1 = nice(it.a, 24);
      l2 = "Still failing after 24 hours";
      bottom = "Tap to dismiss";
      break;
    case K_ALERT:
      big = itemWord(it) ? itemWord(it) : "ALERT"; l1 = nice(it.b, 24);
      l2 = nice(it.a, 20) + " - " + hhmm(it.t1);
      bottom = "Tap to dismiss - clears at " + hhmm(it.t2);
      break;
    case K_TEST:
      big = "TEST"; l1 = nice(it.b, 24);
      l2 = nice(it.a, 16) + " - not a real outage";
      bottom = "Tap to dismiss - clears at " + hhmm(it.t2);
      break;
    case K_UP:
      big = "BACK UP"; l1 = nice(it.a, 24);
      l2 = "Down " + hhmm(it.t1) + " to " + hhmm(it.t2) + " (" + span((long)it.t2 - (long)it.t1) + ")";
      bottom = "Clears at " + hhmm(it.t3) + " - tap to clear now";
      break;
    default: break;
  }
  if (stale) { bg = fade(bg); ink = C_MUTED; }
  bigView(bg, ink, big, l1, l2);
  if (!stale) drawBottom(bottom, C_NAVY, C_BOTTOM_INK);
}

void drawRow(int r, const Item& it, bool stale) {
  uint16_t tagBg = itemColour(it), tint = itemTint(it);
  uint16_t tagInk = itemInk(it), ink = C_WHITE;
  if (stale) { tagBg = fade(tagBg); tint = fade(tint); ink = C_MUTED; }
  String name, sub, info;
  switch (it.kind) {
    case K_DOWN: name = nice(it.a, 22); sub = "since " + hhmm(it.t1); info = strcmp(it.code, "-") == 0 ? "" : String(it.code); break;
    case K_UNKNOWN: name = nice(it.a, 22); sub = "since " + hhmm(it.t1); info = "tap x"; break;
    case K_UP: name = nice(it.a, 22); sub = "back at " + hhmm(it.t2); info = "tap x"; break;
    default: name = nice(it.b, 22); sub = nice(it.a, 14) + " - " + hhmm(it.t1); info = "tap x"; break;
  }
  if (stale && it.kind != K_DOWN) info = "";
  int y = ROW_Y0 + r * ROW_STEP, base = R_ROWS + r * 4;
  draw(base + 0, textCmd(0, y, 72, ROW_H, 0, tagInk, tagBg, 1, itemWord(it) ? itemWord(it) : kindWord(it.kind)));
  draw(base + 1, textCmd(72, y, 184, 23, 0, ink, tint, 0, " " + name));
  draw(base + 2, textCmd(72, y + 23, 184, 23, 0, ink, tint, 0, " " + sub));
  draw(base + 3, textCmd(256, y, 64, ROW_H, 0, ink, tint, 2, info + " "));
}

void clearRow(int r) {
  int y = ROW_Y0 + r * ROW_STEP, base = R_ROWS + r * 4;
  if (draw(base + 0, fillCmd(0, y, 320, ROW_H, C_DARK))) forget(base + 1, base + 3);
}

void drawStatus() {
  if (otaRunning) return;
  bool stale = haveState && !live;
  bigItem = -1;
  for (int r = 0; r < 3; r++) rowItem[r] = -1;

  if (stale) drawTop("STALE", C_STALEBAR, 2);
  else drawTop("STATUS BOARD", C_NAVY, 1);

  if (itemCount == 0) {
    bigView(stale ? fade(C_GREEN) : C_GREEN, stale ? C_MUTED : C_WHITE, "ALL OK", "No alerts", "");
    if (!stale) drawBottom("Live - updated " + hhmm(changedAt), C_NAVY, C_BOTTOM_INK);
  } else if (itemCount == 1 && totalCount == 1) {
    bigItem = 0;
    drawItemBig(items[0], stale);
  } else {
    body(C_DARK, "list");
    int shown = itemCount < 3 ? itemCount : 3;
    for (int r = 0; r < 3; r++) {
      if (r < shown) { rowItem[r] = r; drawRow(r, items[r], stale); }
      else clearRow(r);
    }
    int more = totalCount - shown;
    draw(R_MORE, textCmd(0, 169, 320, 43, 0, C_MUTED, C_DARK, 1, more > 0 ? "+" + String(more) + " more" : ""));
    if (!stale) drawBottom("Tap a row to dismiss it", C_NAVY, C_BOTTOM_INK);
  }
  if (stale) drawBottom("No link since " + hhmm(lostAt) + " - retrying", C_STALEBAR, C_WHITE);

  bool serious = false;
  int level = 0;
  for (int i = 0; i < itemCount; i++) {
    const Item& it = items[i];
    if (it.kind == K_DOWN || it.kind == K_UNKNOWN) serious = true;
    if (it.kind == K_DOWN || (it.kind == K_ALERT && alertTone(it) == T_FAILED)) level = 2;
    else if (it.kind == K_ALERT && alertTone(it) == T_NORMAL && level < 1) level = 1;
  }
  setUrgency(stale ? 0 : level);
  if (urgency == 0) setBrightness(serious ? BRIGHT_ALERT : BRIGHT_CALM);
}

// ---------------------------------------------------------------- beacon
//
// Red (DOWN or FAILED): two thin bars at the top and bottom of the body swap
// red and blue like a police light, and the backlight pulses. Yellow (other
// alerts): a slower amber pulse. The bars are sent straight to the screen,
// outside the redraw cache, so stopping redraws the whole screen.

void setUrgency(int level) {
  if (level == urgency) return;
  int was = urgency;
  urgency = level;
  beaconMs = 0;
  if (was != 0 && level == 0) {  // wipe the bars and restore the brightness
    forgetScreen();
    brightness = -1;
    drawStatus();
  }
}

void beacon() {
  if (urgency == 0 || otaRunning) return;
  unsigned long every = urgency == 2 ? BEACON_RED_MS : BEACON_YELLOW_MS;
  if (beaconMs && millis() - beaconMs < every) return;
  beaconMs = millis();
  beaconPhase = !beaconPhase;
  uint16_t top, bottom;
  if (urgency == 2) { top = beaconPhase ? C_RED : C_BLUE; bottom = beaconPhase ? C_BLUE : C_RED; }
  else { top = bottom = beaconPhase ? C_AMBER : C_DARK; }
  nxCmd(fillCmd(0, 28, 320, BEACON_BAR, top));
  nxCmd(fillCmd(0, 212 - BEACON_BAR, 320, BEACON_BAR, bottom));
  nxCmd("dim=" + String(beaconPhase ? BRIGHT_ALERT : BEACON_DIM));
  brightness = -1;  // the next normal brightness change is always sent
}

// Start-up screen: one line per step.
void drawStartup(const char* wifi, const char* clock, const char* worker, const char* bottom) {
  drawTop("STATUS BOARD", C_NAVY, 0);
  char l2[64];
  snprintf(l2, sizeof(l2), "Wi-Fi %s  Clock %s  Worker %s", wifi, clock, worker);
  bigView(C_DARK, C_WHITE, "", "Connecting...", l2);
  drawBottom(bottom, C_NAVY, C_BOTTOM_INK);
}

// Puts the screen in a known state: first page, no replies, touch positions on.
void screenInit() {
  nxCmd("");            // end anything half-sent
  nxCmd("bkcmd=0");     // no replies to commands
  nxCmd("page 0");      // clears the screen
  nxCmd("sendxy=1");    // report every touch as x, y
  forgetScreen();
  brightness = -1;
}

// ---------------------------------------------------------------- snapshot

Kind parseKind(const char* s) {
  if (!strcmp(s, "DOWN")) return K_DOWN;
  if (!strcmp(s, "UNKNOWN")) return K_UNKNOWN;
  if (!strcmp(s, "ALERT")) return K_ALERT;
  if (!strcmp(s, "TEST")) return K_TEST;
  if (!strcmp(s, "UP")) return K_UP;
  return K_NONE;
}

void copyField(char* dst, size_t n, const char* src) {
  strncpy(dst, src ? src : "", n - 1);
  dst[n - 1] = 0;
}

// Returns false if the message is not a snapshot; then nothing changes.
bool parseSnapshot(char* msg) {
  char* save1;
  char* line = strtok_r(msg, "\n", &save1);
  if (!line) return false;
  int count; unsigned long at;
  if (sscanf(line, "SNAP %d %lu", &count, &at) != 2 || count < 0) return false;

  int n = 0;
  while ((line = strtok_r(nullptr, "\n", &save1)) && n < MAX_ITEMS) {
    char* f[8] = {0};
    int nf = 0;
    char* save2;
    for (char* t = strtok_r(line, " ", &save2); t && nf < 8; t = strtok_r(nullptr, " ", &save2)) f[nf++] = t;
    if (nf < 3) continue;
    Item it = {};
    it.id = strtoul(f[0], nullptr, 10);
    it.kind = parseKind(f[1]);
    if (it.id == 0 || it.kind == K_NONE) continue;
    copyField(it.a, sizeof(it.a), f[2]);
    copyField(it.code, sizeof(it.code), "-");
    switch (it.kind) {
      case K_DOWN: if (nf < 5) continue; copyField(it.code, sizeof(it.code), f[3]); it.t1 = strtoul(f[4], nullptr, 10); break;
      case K_UNKNOWN: if (nf < 4) continue; it.t1 = strtoul(f[3], nullptr, 10); break;
      case K_UP: if (nf < 6) continue; it.t1 = strtoul(f[3], nullptr, 10); it.t2 = strtoul(f[4], nullptr, 10); it.t3 = strtoul(f[5], nullptr, 10); break;
      default: if (nf < 6) continue; copyField(it.b, sizeof(it.b), f[3]); it.t1 = strtoul(f[4], nullptr, 10); it.t2 = strtoul(f[5], nullptr, 10); break;
    }
    items[n++] = it;
  }
  itemCount = n;
  totalCount = count > n ? count : n;
  changedAt = at;
  haveState = true;
  sortItems();
  return true;
}

// ---------------------------------------------------------------- blue LED
// The D1 mini's own LED (D4, lit when LOW): fast blink while not connected,
// one flash per update from the Worker, two flashes for a tap.

uint8_t ledToggles = 0;
unsigned long ledNextMs = 0;
bool ledLit = false;

void led(bool on) {
  digitalWrite(LED_BUILTIN, on ? LOW : HIGH);
  ledLit = on;
}
void flashLed(uint8_t times) {
  led(false);
  ledToggles = times * 2;
  ledNextMs = 0;
}
void updateLed() {
  unsigned long now = millis();
  if (now < ledNextMs) return;
  if (ledToggles) {
    led(!ledLit);
    ledNextMs = now + (ledLit ? 60 : 140);
    if (--ledToggles == 0) led(false);
    return;
  }
  if (!live) {
    led(!ledLit);
    ledNextMs = now + 150;
    return;
  }
  if (ledLit) led(false);
}

// ---------------------------------------------------------------- WebSocket

void onSocket(WStype_t type, uint8_t* payload, size_t length) {
  switch (type) {
    case WStype_CONNECTED:
      live = true;
      Serial.printf("[ws] connected, free memory %u\n", ESP.getFreeHeap());
      break;
    case WStype_DISCONNECTED:
      if (live) {
        live = false;
        lostAt = time(nullptr);
        downSinceMs = millis();
        Serial.println("[ws] disconnected");
        drawStatus();
      }
      break;
    case WStype_TEXT: {
      // The library ends text messages with a zero byte, so they can be read in place.
      char first[24];
      snprintf(first, sizeof(first), "%.20s", (const char*)payload);
      if (parseSnapshot((char*)payload)) {
        Serial.printf("[ws] snapshot: %d item(s)\n", totalCount);
        flashLed(1);
        drawStatus();
      } else {
        Serial.printf("[ws] ignored: %s\n", first);
      }
      (void)length;
      break;
    }
    default:
      break;
  }
}

// ---------------------------------------------------------------- touch
//
// With sendxy=1 the screen sends 0x67 xH xL yH yL event FF FF FF for each touch
// (event 1 = press, 0 = release). After it restarts it sends 0x88 FF FF FF.

uint8_t rx[9];
unsigned long lastTapMs = 0;
bool screenRestarted = false;

void dismiss(int idx) {
  if (idx < 0 || idx >= itemCount || !live) return;
  if (items[idx].kind == K_DOWN) return;  // DOWN clears itself
  char cmd[24];
  snprintf(cmd, sizeof(cmd), "DISMISS %lu", (unsigned long)items[idx].id);
  ws.sendTXT(cmd);
  flashLed(2);
  Serial.printf("[tap] %s\n", cmd);
}

void onTouch(int x, int y) {
  if (millis() - lastTapMs < 500) return;  // one tap, not a bounce
  lastTapMs = millis();
  Serial.printf("[tap] at %d,%d\n", x, y);
  if (y < ROW_Y0 || y >= 212) return;      // top and bottom bars do nothing
  if (bigItem >= 0) { dismiss(bigItem); return; }
  int r = (y - ROW_Y0) / ROW_STEP;
  if (r >= 0 && r < 3) dismiss(rowItem[r]);
}

void readScreen() {
  while (nx.available()) {
    memmove(rx, rx + 1, sizeof(rx) - 1);
    rx[8] = (uint8_t)nx.read();
    if (rx[8] != 0xFF || rx[7] != 0xFF || rx[6] != 0xFF) continue;
    if (rx[0] == 0x67 && rx[5] == 0) onTouch((rx[1] << 8) | rx[2], (rx[3] << 8) | rx[4]);
    else if (rx[5] == 0x88) screenRestarted = true;
  }
}

// ---------------------------------------------------------------- setup and loop

char extraHeaders[160];

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== status board ===");
  pinMode(LED_BUILTIN, OUTPUT);
  led(false);

  nx.begin(NX_BAUD);
  delay(2000);          // the screen needs about a second to start when both power up together
  screenInit();
  setBrightness(BRIGHT_ALERT);
  drawStartup("...", "...", "...", "Starting up");

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.hostname(OTA_HOSTNAME);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("[wifi] connecting");
  while (WiFi.status() != WL_CONNECTED) {
    for (int i = 0; i < 10; i++) { updateLed(); delay(50); }
    Serial.print('.');
    if (millis() > 60000) {
      drawStartup("FAIL", "...", "...", "Check Wi-Fi name and password");
      Serial.println("\n[wifi] failed, restarting in 30 s");
      delay(30000);
      ESP.restart();
    }
  }
  Serial.printf("\n[wifi] ok, signal %d dBm\n", WiFi.RSSI());
  drawStartup("OK", "...", "...", "Setting the clock");

  ArduinoOTA.setHostname(OTA_HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([]() {
    otaRunning = true;
    ws.disconnect();  // free memory for the update
    drawTop("STATUS BOARD", C_NAVY, 0);
    bigView(C_DARK, C_WHITE, "", "Updating...", "Do not unplug");
    drawBottom("Over-the-air update", C_NAVY, C_WHITE);
  });
  ArduinoOTA.onError([](ota_error_t e) { Serial.printf("[ota] error %u, restarting\n", e); delay(1000); ESP.restart(); });
  ArduinoOTA.begin();

  configTime(TIMEZONE, NTP_SERVER_1, NTP_SERVER_2);
  Serial.print("[clock] syncing");
  while (!clockSet()) {
    for (int i = 0; i < 10; i++) { updateLed(); delay(50); }
    Serial.print('.');
    ArduinoOTA.handle();
    if (millis() > 120000) {
      drawStartup("OK", "FAIL", "...", "No time from the internet");
      Serial.println("\n[clock] failed, restarting in 30 s");
      delay(30000);
      ESP.restart();
    }
  }
  Serial.printf("\n[clock] ok, %s\n", hhmm(time(nullptr)).c_str());
  drawStartup("OK", "OK", "...", "Connecting to the Worker");

  trust.append(ISRG_ROOT_X1);
  trust.append(ISRG_ROOT_X2);
  trust.append(GTS_ROOT_R4);

  snprintf(extraHeaders, sizeof(extraHeaders), "x-board-token: %s", BOARD_TOKEN);
  ws.setExtraHeaders(extraHeaders);
  ws.onEvent(onSocket);
  ws.setReconnectInterval(RECONNECT_EVERY_MS);
  ws.enableHeartbeat(PING_EVERY_MS, PONG_TIMEOUT_MS, PINGS_MISSED_BEFORE_DROP);
  ws.beginSslWithCA(WORKER_HOST, WORKER_PORT, WORKER_PATH, &trust, "");
  downSinceMs = millis();
  Serial.printf("[ws] connecting, free memory %u\n", ESP.getFreeHeap());
}

int lastMinute = -1;

void loop() {
  ArduinoOTA.handle();
  if (otaRunning) return;
  ws.loop();
  readScreen();
  updateLed();
  beacon();

  // The screen lost power or restarted: set it up again and redraw everything.
  if (screenRestarted) {
    screenRestarted = false;
    Serial.println("[screen] restarted, redrawing");
    screenInit();
    if (haveState) drawStatus();
    else drawStartup("OK", "OK", "...", "Connecting to the Worker");
  }

  // Redraw once a minute for the clock and "how long" texts.
  time_t now = time(nullptr);
  struct tm tmv;
  localtime_r(&now, &tmv);
  if (tmv.tm_min != lastMinute) {
    lastMinute = tmv.tm_min;
    if (haveState) drawStatus();
    else draw(R_CLOCK, textCmd(250, 0, 70, 28, 0, C_WHITE, C_NAVY, 1, hhmm(now)));
  }

  // Never connected yet, or the link stays down: restart cleanly after a while.
  if (!live && millis() - downSinceMs > RESTART_AFTER_DOWN_MS) {
    Serial.println("[ws] down too long, restarting");
    delay(200);
    ESP.restart();
  }
}
