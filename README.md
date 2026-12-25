# ESPHome UART Console · ESP32-S3

A native ESPHome **UART ↔ TCP** bridge with an on-board browser line terminal.
ESPHome **2026.12.2**, ESP-IDF **6.1.1**. The official
[`uart`](https://esphome.io/components/uart/) and
[`uart_tcp`](https://esphome.io/components/uart_tcp/) components own the
serial interface and raw TCP server. Only the local browser adapter is custom;
it is an ordinary TCP client of the same server. No Home Assistant needed.

**[Install and configure over USB](https://zalatnaicsongor.github.io/esphome-uart-console/)**
· [Builds and downloadable artifacts](https://github.com/zalatnaicsongor/esphome-uart-console/actions/workflows/build.yml)

## Independent wired recovery (USB-only branch)

**[USB recovery firmware + USB/IP setup](recovery/README.md)** uses the
same T-QT Pro but with USB-C connected to the wired physical Windows host.
It does not rely on the target AP's Wi-Fi. The ESP retains a bounded
compressed RAM backlog with uptime timestamps. Use usbipd-win on the physical
Windows host and the independently wired Linux/OpenWrt USB/IP client; the
previous Windows service remains optional. Never expose USB/IP publicly.
The wired firmware has its own build artifacts and is not the Wi-Fi image offered by the original installer below.

## LilyGO T-QT Pro S3FN4R2

**[Install the T-QT Pro firmware over USB-C](https://zalatnaicsongor.github.io/esphome-uart-console/?profile=t-qt-pro-n4r2)**. Select the **S3FN4R2 (4 MB flash, 2 MB quad PSRAM)**, not the N8 variant. Flash the board and provision Wi-Fi over its native USB-C port. Disconnect the target while flashing. If the Mac does not see a serial port, hold the **left BOOT/IO0** button while plugging in USB, then release. After flashing, reset normally.

With the **display facing you and USB-C down**, use the **right side header P2**:

| Board connection | Connect to target |
| --- | --- |
| P2 pin 5, **17** (TX) | RX |
| P2 pin 6, **18** (RX) | TX |
| P2 pin 2, **GND** | GND |

Use **3.3 V logic** and independently power the target. Leave 5 V and 3V3 disconnected. This mapping keeps USB D−/D+ (GPIO19/20), the display, buttons and on-package memory free. The display is not initialized. The rear four-pin plug is **not** this profile's default target port: its signals are UART0 (GPIO43 TX / GPIO44 RX), and the ROM can emit boot text on GPIO43 before ESPHome starts. For a target that tolerates this, you may set `target_tx_pin: GPIO43` and `target_rx_pin: GPIO44` in a custom build; keep the logger on `USB_SERIAL_JTAG` and do not connect the plug's power rail.

Hardware references: [LilyGO N4R2 pinout](https://github.com/Xinyuan-LilyGO/T-QT/blob/main/image/pinmap_en.jpg), [Pro schematic, P2 / U4 / CNC1](https://github.com/Xinyuan-LilyGO/T-QT/blob/main/schematic/T-QT-Pro.pdf), [LilyGO board variants](https://github.com/Xinyuan-LilyGO/T-QT#readme).

## First use

1. Use a standard ESP32-S3 development board with **≥4 MiB** SPI flash. No
   PSRAM required. Unplug the external UART target for the first flash.
   These images are not intended for secure-boot or flash-encrypted devices.
2. On a Mac, open the installer in **desktop Chrome or Edge** with a data
   cable. Select the connector you are plugged into: **Native USB / Serial-JTAG**
   or **USB-UART / UART0** (e.g. CP210x/CH34x bridge). If no port appears, hold
   BOOT, tap RESET and release BOOT; after flashing tap RESET without BOOT.
3. Click **Connect via USB → Install**, then **Configure Wi-Fi**, selecting a
   trusted 2.4 GHz WPA2/WPA3 network. Improv Serial sends credentials directly
   over USB; they persist on the device. Reconnect in the installer to change
   Wi-Fi later. Back up before flashing and erase when migrating from the
   original standalone IDF build (its `relaycfg` partition is not imported).
4. Wire **GPIO17 (TX) → target RX**, **target TX → GPIO18 (RX)**, and
   **GND ↔ GND**. These pins are **3.3 V TTL**, not ±RS-232, RS-485 or 5 V.
   Do not join the boards' power rails. No DTR, BREAK or reset signaling.
5. Choose **Visit Device** after provisioning or obtain the device IP from
   DHCP. Open **http://BRIDGE_IP/** and click **Connect**. Use the actual numeric
   IPv4, not a hostname. iOS Safari can use this LAN terminal, but not the USB
   installer. ESP Web Tools' USB logs are the ESP itself, not the target UART.

### Interactive serial terminal on macOS (Terminal.app / iTerm2)

**No reflash, browser, Homebrew, or Python required.** Close any browser console
session, then use the bridge's **LAN IP** (example below; substitute yours).
Download the [UART terminal helper](https://raw.githubusercontent.com/zalatnaicsongor/esphome-uart-console/main/tools/uart-console)
once, then start a session:

```sh
curl -fLo uart-console https://raw.githubusercontent.com/zalatnaicsongor/esphome-uart-console/main/tools/uart-console
sh ./uart-console 192.168.1.42
```

If you cloned this repo, just run `./tools/uart-console 192.168.1.42`.
Port **3333** is the default; optionally pass a different port after the host.
The helper uses only macOS's built-in Bash, `stty` and `cat`. It sets your terminal to raw
mode, disables local echo and restores it when you leave. **Ctrl+C** goes to
the UART target. **Ctrl+]** disconnects locally. Enter transmits a single CR;
arrows and other escape sequences pass through unchanged. The Mac renders
ANSI colors, cursor movement and full-screen output **if the target emits
them**. The bridge doesn't invent colors. There is no SSH or Telnet negotiation
of terminal type or window size. If needed, set `TERM` and `stty rows … cols …`
in the *remote* shell to match your local emulator (not all targets support this).

**If you already have socat**, the standard one-liner is equivalent for
interactive use:

```sh
socat STDIO,rawer,escape=0x1d TCP4:192.168.1.42:3333,nodelay
```

Plain `nc 192.168.1.42 3333` is useful for pipes, but a normal interactive TTY
buffers keystrokes until Enter and intercepts Ctrl+C. Don't use a Telnet
client on this raw port: its negotiation bytes can reach your serial target.

The default is **115200 baud, 8N1**. Raw TCP preserves bytes in an active
session; Telnet option negotiation is not supported. The browser is a UTF-8
line console, with CR/LF/CRLF or no suffix and Ctrl+C. It is not a full-screen
VT100 emulator or binary upload tool. It renders target output as text,
never HTML.

Native `uart_tcp` serves **one active client**. Disconnect nc before
connecting the browser, and vice versa. A new raw connection can wait in
the TCP accept backlog; it is not attached to the existing session. The
browser checks ESPHome's connected sensor and normally reports a busy
session immediately, but simultaneous connects may queue. An abandoned
browser session expires after about 15 seconds without polling. Connecting
does not send any UART bytes.

The upstream bridge discards UART bytes buffered before a new connection.
It uses paced writes and TCP backpressure; sustained UART data can still
overflow buffers on a stalled LAN. TCP EOF closes immediately, so keep the
socket open while expecting a target reply; no special write-half-close
grace or autobaud is implemented.

### Network boundaries

- Native `uart_tcp` listens on port 3333 with an IPv4 source allowlist:
  10/8, 172.16/12, 192.168/16. **This is not a same-subnet restriction**;
  routed private networks are allowed. Narrow `allowed_ips` to your own
  trusted subnet if possible.
- HTTP port 80 is only for a private station IPv4 and peers on that same
  subnet. Commands require the numeric local Host, exact same Origin,
  a custom request header and a short-lived, per-session token.
- Neither interface authenticates or encrypts authorized LAN clients.
  Anyone on an allowed LAN can read/write the target; never port-forward
  or expose this to untrusted networks. No setup AP or open OTA/API endpoint.

### Build or customize

```sh
python3.12 -m venv .venv && . .venv/bin/activate
pip install -r requirements.txt
esphome compile t-qt-pro-n4r2.yaml                 # LilyGO T-QT Pro FN4R2
esphome compile uart-console.yaml                 # generic native USB
esphome -s usb_console UART0 compile uart-console.yaml
esphome -s target_baud 57600 compile uart-console.yaml
# Local installation (choose the correct USB connector):
esphome -s usb_console UART0 run uart-console.yaml --device /dev/cu.usbserial-YOURPORT
```

Change `uart:` pins, parity, data bits, stop bits or RX buffer using standard
ESPHome configuration. The `target_baud` and `tcp_port` substitutions keep
the browser's display and connection target in sync with `uart:` and
`uart_tcp:`. ESPHome assigns the hardware UART and prevents conflicting
consumers. The target uses different pins from the provisioning console.

### CI and installer

Push to `main`, open a PR or manually run **Build ESP32-S3 console and
installer**. It tests the browser adapter then compiles the generic native USB,
generic UART0 USB bridge and LilyGO T-QT Pro N4R2 profiles. Each firmware artifact contains one merged
factory image, flashed at address 0. The portable **usb-installer-site**
artifact includes all three images, manifests, verified checksums, build revision and the
self-hosted ESP Web Tools 10.5.2 distribution. Artifacts expire after 14 days.

For the public installer, set **Settings → Pages → Build and deployment →
Source: GitHub Actions**, then run the workflow on main. If Pages is off,
unzip the portable installer, run `python3 -m http.server 8000 --bind 127.0.0.1`
in it and open `http://localhost:8000/` on the Mac. Web Serial needs HTTPS or
localhost. The static installer never relays the target console through GitHub.

### Verification

```sh
python3 tools/embed.py --check
python3 tests/host_terminal.py .
python3 tests/native_terminal.py
node --check site/terminal.js
```

The native terminal test runs the real helper in a pseudoterminal against a
loopback TCP peer and checks immediate keys, ANSI and 8-bit bytes, control
keys, local echo, both disconnect paths and terminal restoration.
The HTTP host test exercises the actual HTTP request handler with simulated IDF
requests and real localhost TCP, including binary round-trip, busy/ownership
checks, session expiry, and request-origin validation. Native UART and raw TCP
are implemented upstream in ESPHome. For a hardware smoke test, disconnect
your target and short **only GPIO17 to GPIO18**, then run
`python3 tools/loopback.py BRIDGE_IP`. Remove the jumper when finished.
Browser: connect, send a line and verify the echo. Disconnect the browser,
then repeat using nc. RF, USB and physical UART need real hardware to verify.

See [ESPHome Improv Serial](https://esphome.io/components/improv_serial/)
and [ESP Web Tools](https://esphome.github.io/esp-web-tools/).
