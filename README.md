# Umbraco Cloud status board

A small touch screen on the desk that shows Umbraco Cloud alerts: green when all is well, orange while a deployment runs, red when something fails.

![The finished board in a bamboo tray, showing ALL OK](docs/images/board-in-tray.jpg)

The full story is in the article [A desk screen for Umbraco Cloud alerts](https://www.nathanielnunes.com/blog/umbraco-cloud-alerts-desk-screen-esp8266-cloudflare-worker).

## Video

[![Video: the board going from ALL OK to a flashing red FAILED](docs/images/video-still.jpg)](https://youtube.com/shorts/y-_C1ZrUPgQ)

A 30-second video of a deployment starting, finishing and failing. Click the picture to watch it on YouTube.

## How it works

```
Umbraco Cloud webhook  ->  Cloudflare Worker (Durable Object)  ->  WebSocket  ->  D1 mini  ->  Nextion screen
```

- The Worker checks the webhook's secret, keeps the current alerts and pushes them to the board.
- The board shows one big status, or a list when several alerts are open. Tap an alert to dismiss it.
- Red alerts flash, and deployment steps (started, completed, failed) replace each other.

| Started | Completed | Failed |
|---|---|---|
| ![A deployment starting](docs/images/board-deployment-started.jpg) | ![The same deployment, completed](docs/images/board-deployment-done.jpg) | ![Two red FAILED rows](docs/images/board-failed-rows.jpg) |

## Parts

| Part | Notes |
|---|---|
| LOLIN D1 mini (ESP8266) | any ESP8266 board should work |
| Nextion NX3224T028_011 | 2.8 inch, 320 x 240 |
| The screen's 4-wire cable | pushes straight onto the D1 mini's pins |
| A microSD card, 32 GB or smaller | to load the screen file once |
| A USB cable and a phone charger | for power |

## Wiring

| Screen | D1 mini |
|---|---|
| +5V | 5V |
| GND | G |
| TX | D5 |
| RX | D6 |

Go by the labels printed on the boards, not the wire colours.

| Screen plug | D1 mini |
|---|---|
| ![The screen's plug with its printed labels](docs/images/wiring-labels.jpg) | ![The D1 mini with the wires on D5 and D6](docs/images/d1-mini-d5-d6.jpg) |

## Set it up

### 1. The Worker

```
npm install
npx wrangler secret put WEBHOOK_SECRET
npx wrangler secret put BOARD_TOKEN
npx wrangler deploy
```

Choose your `workers.dev` subdomain in the Cloudflare dashboard before the first deploy.

### 2. Umbraco Cloud

In the portal, under **Alerting & Notifications**, add `https://<your-worker>/webhook` as a webhook recipient on the rules you want (Deployment, Hostname monitor failed, Autoheal triggered, DDoS attack). Paste the same value as `WEBHOOK_SECRET` into **Signing secret**, save, then use **Send test**.

### 3. The screen

Copy `firmware/nextion/statusboard.tft` to the root of a FAT32 microSD card, put it in the screen and power it on. Take the card out when it says the update succeeded. The editor file is `statusboard.HMI`.

### 4. The board

Create two files next to `firmware/statusboard/statusboard.ino`. Both are ignored by git.

`config.local.h`:

```cpp
#define WORKER_HOST "umbraco-status-board.<your-subdomain>.workers.dev"
```

`secrets.h`:

```cpp
#define WIFI_SSID "..."
#define WIFI_PASSWORD "..."
#define BOARD_TOKEN "..."   // the same value as the Worker's BOARD_TOKEN
#define OTA_PASSWORD "..."
```

Then build and upload with Arduino CLI (ESP8266 core 3.1.2, WebSockets library by Links2004):

```
arduino-cli lib install WebSockets
arduino-cli compile --fqbn esp8266:esp8266:d1_mini:xtal=160 firmware/statusboard
arduino-cli upload --fqbn esp8266:esp8266:d1_mini:xtal=160 -p COM3 firmware/statusboard
```

Change `COM3` to your board's port. Other settings, such as the time zone and brightness, are in `config.h`.

## Test it

`npm run test:local` runs the checks against `npx wrangler dev`. It needs a `.dev.vars` file with `WEBHOOK_SECRET` and `BOARD_TOKEN`.

`node test/send-steps.mjs` sends a deployment's started, completed and failed steps to the deployed Worker, so you can watch the board change. Add `ddos` or `autoheal` to try those alerts. It asks for the webhook secret, so it never sits in a file.

## Credit

The idea came from Paul Seal's [Claude usage display](https://codeshare.co.uk/blog/building-a-claude-usage-display-with-a-circuit-playground-express/).
