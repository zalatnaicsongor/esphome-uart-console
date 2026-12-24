# ESPHome UART Console · ESP32-S3

A single-client, binary-safe **UART1 ↔ TCP** bridge with an on-board browser line terminal. The firmware runs ESPHome **2026.12.2** on ESP-IDF **6.1.1**. No Home Assistant, local build, Wi-Fi secret in the repo, or serial proxy is required.

**[Install and configure over USB](https://zalatnaicsongor.github.io/esphome-uart-console/)** · [Builds and downloadable artifacts](https://github.com/zalatnaicsongor/esphome-uart-console/actions/workflows/build.yml)

## First use

1. Use a standard ESP32-S3 development board with **≥4 MiB** SPI flash. No PSRAM required. Unplug the external UART target for the first flash. These generic images are not intended for devices with flash encryption, secure boot, or an unusual flash layout.
2. Connect a data-capable USB cable to a Mac. Open the installer in **desktop Chrome or Edge**. Choose **Native USB / Serial-JTAG** for the S3 USB connector, or **USB-UART / UART0** for a CP210x/CH34x bridge. Flashing through one connector does not guarantee Improv will work there if you chose the other profile. Close other serial monitors. If needed, hold BOOT, tap RESET and release BOOT; after flashing tap RESET without BOOT and reselect the port if it re-enumerates.
3. Pick auto or fixed baud, click **Connect via USB → Install**, then **Configure Wi-Fi**. Choose a trusted 2.4 GHz WPA2/WPA3 network. The browser sends the credentials to the ESP over USB (Improv Serial); they persist on the device. No setup AP or open OTA update endpoint. Reconnect in the installer to change Wi-Fi later. Migration from the original standalone IDF build changes the flash layout and **does not import its relaycfg partition**. Back up first and use a full erase when migrating; never assume old credentials were erased by an app-only update.
4. Wire **S3 GPIO17 (TX) → target RX**, **target TX → S3 GPIO18 (RX)**, and **GND ↔ GND**. These are **3.3 V TTL**, not ±RS-232, RS-485, or 5 V; adapt voltage/interface as appropriate. Do not join the boards’ power rails. No DTR, BREAK or reset signaling.
5. Choose **Visit Device** after provisioning or find the assigned IPv4 address in DHCP. Open **http://BRIDGE_IP/** and click **Connect** (the numeric address matters). The on-board page shows its current baud and accepts lines, selectable CR/LF/CRLF or no ending, and Ctrl+C. iOS Safari can use this **local terminal**, but not the USB installer. ESP Web Tools’ USB “Logs & Console” is for the ESP itself, **not** the attached target UART.

### From macOS Terminal

```sh
nc 192.168.1.42 3333          # use the bridge's actual IPv4 address
# Optional: immediate keys, including Ctrl+C, with Ctrl+] to exit:
socat STDIO,raw,echo=0,escape=0x1d TCP:192.168.1.42:3333
```

Raw TCP is byte-preserving; do not use a Telnet client that negotiates options or interprets 0xFF. The browser is a UTF-8 **line console**, not a VT100 emulator or binary upload tool. Its explicit Connect consumes the same single UART session as nc. Disconnect one before using the other. An abandoned browser session expires after about 15 seconds without polling. A busy raw client is not evicted. Target data is rendered as text, never HTML.

### Auto-baud and buffering

The default is UART1, 115200 baud, 8N1 with no hardware flow control. Auto uses the S3 RX pulse detector and the original scanner: roughly one-second windows, no probe bytes, two non-space printable characters with corroborating timing or stronger clean-text evidence. Supports common rates 1200 through 1 Mbaud; very slow rates can saturate the pulse counter and need repeated text. A lone boot banner, arbitrary binary or noise is not reliable. **Your first transmitted byte while searching locks the configured fallback** and is forwarded intact. Opening the browser/connecting nc without sending does not force lock. Once locked the rate persists until reset. Initial bytes at unconfirmed settings may be dropped; use the **fixed 115200** image for binary protocols.

The original nonblocking, bounded pump retains short writes in both directions. No pre-session replay. Wi-Fi loss closes the session; reconnect manually. A write-half-close leaves a two-second reply window after physical UART TX drains, with a 30-second stalled-write cap. Flow control is off by default; sustained UART data can still overflow on a stalled LAN. A detected UART frame/parity/FIFO overrun ends the session rather than pretending continuity.

### Network boundary

Both listeners require an RFC1918 station IPv4 and peers on that same subnet. Raw TCP binds the assigned IP; HTTP binds the station interface and checks the actual local/peer address. **Neither port authenticates or encrypts LAN clients**. Any permitted peer can read/write the connected target. Use an isolated, trusted LAN; do not port-forward, proxy to the Internet, or deploy on a shared untrusted WLAN. The web session token prevents tab mixups, not an authorized-LAN attacker. The browser requires the actual numeric local Host, exact same Origin and a custom request header for commands. No cross-origin access. No remote OTA, SSH or Web API is enabled. DHCP should use an actual private subnet, not 100.64/10 or link-local.

### Build or customize

```sh
python3.12 -m venv .venv && . .venv/bin/activate
pip install -r requirements.txt
esphome compile uart-console.yaml                 # native USB, auto
esphome -s usb_console UART0 -s detect_baud false compile uart-console.yaml
# local install (choose the correct USB profile first):
esphome -s usb_console UART0 run uart-console.yaml --device /dev/cu.usbserial-YOURPORT
```

The `uart_console` external component owns hardware UART1; do not assign it to a second ESPHome `uart:` bus. ESPHome owns Wi-Fi, NVS, logging, and Improv. Change `tx_pin`, `rx_pin`, `tcp_port`, `baud_rate`, `autobaud`, `parity: none/even/odd`, `stop_bits: 1/2`, and optionally **both** `rts_pin` / `cts_pin` in the YAML. Check the board schematic, flash/PSRAM, strapping and console pins before rewiring. The target UART is independent of the USB/USB-UART provisioning port. Fixed images set `autobaud: false`.

### CI and installer hosting

Push to `main`, open a PR, or manually run **Build ESP32-S3 console and installer**. Host tests run first; a matrix builds native-auto, native-fixed, uart0-auto and uart0-fixed. Each firmware artifact contains one **merged factory .bin** flashed at address 0. The portable **usb-installer-site** artifact includes all four, one manifest per profile, verified SHA256SUMS, build revision and the self-hosted ESP Web Tools 10.5.2 distribution. No network credentials or private flash dumps. GitHub artifacts expire after 14 days.

To publish the installer, set **Settings → Pages → Build and deployment → Source: GitHub Actions**, then run the workflow on main. Deploy needs Pages permissions but the build and downloads do not. If Pages is off, unzip `usb-installer-site` and run `python3 -m http.server 8000 --bind 127.0.0.1` in it; open `http://localhost:8000/` on the Mac. Web Serial needs HTTPS or localhost. This public static site flashes via USB; it never relays the target console through GitHub. All actual target I/O remains on your LAN.

### Verification and loopback

```sh
python3 tools/embed.py --check
python3 tests/host_auto.py .
python3 tests/host_pump.py components/uart_console/relay.c
python3 tests/host_tcp.py .
python3 tests/host_terminal.py .
```

Host tests exercise the real scanner and pump with simulated UART hardware, forced short writes, real localhost TCP, and the HTTP session handler with simulated IDF requests. They cannot verify RF, physical USB, polarity, timing or the actual target board. For a hardware smoke test, disconnect the target; short **only the ESP’s GPIO17 to GPIO18**, start in fixed 115200 (or reboot auto), and run `python3 tools/loopback.py BRIDGE_IP`. Remove the jumper when finished. Browser case: repeat the loopback with **Connect → send a line**; it should echo once. Disconnect and verify nc takes over.

Sources: [ESPHome Improv Serial](https://esphome.io/components/improv_serial/), [ESP Web Tools](https://esphome.github.io/esp-web-tools/), [ESP-IDF S3 UART](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/peripherals/uart.html).
