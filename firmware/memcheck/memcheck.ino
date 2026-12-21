// Memory check for the status board (plan step 5, "test this first").
//
// 1. Joins Wi-Fi and sets the clock (certificates cannot be checked without it).
// 2. Asks Cloudflare whether it supports a smaller TLS buffer (MFLN).
// 3. Opens a properly checked TLS connection to the Worker, first with the
//    default 16 KB buffer, then with small buffers if MFLN is supported,
//    and prints free memory at each point.
// It sends no token: the Worker just answers 404 to "GET /".
//
// Output: Serial at 115200 baud.

#include <ESP8266WiFi.h>
#include <WiFiClientSecure.h>
#include <time.h>
#include "secrets.h"
#include "certs.h"

#if __has_include("config.local.h")
#include "config.local.h"
#endif
#ifndef WORKER_HOST
#warning "No config.local.h: set WORKER_HOST to your Worker's address"
#define WORKER_HOST "umbraco-status-board.<your-subdomain>.workers.dev"
#endif
static const char HOST[] = WORKER_HOST;
static const uint16_t PORT = 443;

BearSSL::X509List trust;

void mem(const char* label) {
  Serial.printf("[mem] %-26s free=%5u  biggest block=%5u  fragmentation=%u%%\n",
                label, ESP.getFreeHeap(), ESP.getMaxFreeBlockSize(), ESP.getHeapFragmentation());
}

void tryConnect(const char* name, int rx, int tx) {
  Serial.printf("\n--- TLS test: %s\n", name);
  BearSSL::WiFiClientSecure client;
  client.setTrustAnchors(&trust);
  if (rx > 0) client.setBufferSizes(rx, tx);
  mem("before connect");
  uint32_t t0 = millis();
  if (!client.connect(HOST, PORT)) {
    char err[96] = {0};
    int code = client.getLastSSLError(err, sizeof(err));
    Serial.printf("connect FAILED after %u ms, TLS error %d: %s\n", millis() - t0, code, err);
    mem("after failed connect");
    return;
  }
  Serial.printf("connected in %u ms, certificate checked\n", millis() - t0);
  mem("connected");
  client.printf("GET / HTTP/1.1\r\nHost: %s\r\nConnection: close\r\nUser-Agent: status-board-memcheck\r\n\r\n", HOST);
  String status = client.readStringUntil('\n');
  status.trim();
  Serial.printf("Worker answered: %s\n", status.c_str());
  mem("after request");
  client.stop();
  mem("after close");
}

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n\n=== status board memory check ===");
  mem("start");

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("Wi-Fi: connecting");
  for (int i = 0; i < 60 && WiFi.status() != WL_CONNECTED; i++) {
    delay(500);
    Serial.print('.');
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.printf("\nWi-Fi FAILED (status %d). Check the name and password in secrets.h.\n", WiFi.status());
    return;
  }
  Serial.printf("\nWi-Fi OK, signal %d dBm\n", WiFi.RSSI());
  mem("Wi-Fi up");

  configTime(0, 0, "time.cloudflare.com", "pool.ntp.org");
  Serial.print("Clock: syncing");
  time_t now = time(nullptr);
  for (int i = 0; i < 60 && now < 1700000000; i++) {
    delay(500);
    Serial.print('.');
    now = time(nullptr);
  }
  if (now < 1700000000) {
    Serial.println("\nClock FAILED: no time from the internet.");
    return;
  }
  Serial.printf("\nClock OK: %s", asctime(gmtime(&now)));
  mem("clock set");

  trust.append(ISRG_ROOT_X1);
  trust.append(ISRG_ROOT_X2);
  mem("certificates loaded");

  Serial.println("\n--- MFLN probe (can the buffer be smaller?)");
  int smallest = 0;
  const int sizes[] = {512, 1024, 2048, 4096};
  for (int s : sizes) {
    bool ok = BearSSL::WiFiClientSecure::probeMaxFragmentLength(HOST, PORT, s);
    Serial.printf("MFLN %4d: %s\n", s, ok ? "supported" : "not supported");
    if (ok && smallest == 0) smallest = s;
  }

  tryConnect("default buffers (16 KB receive)", 0, 0);
  if (smallest) {
    char name[48];
    snprintf(name, sizeof(name), "small buffers (%d bytes)", smallest);
    tryConnect(name, smallest, 512);
  } else {
    Serial.println("\nMFLN not supported: the board must cope with the 16 KB buffer.");
  }

  Serial.println("\n=== done ===");
}

void loop() {}
