# Independent wired UART recovery

```text
target console ← 3.3V TTL → T-QT Pro ← USB-C → Windows physical host (usbipd-win)
                                              ↑
                           wired USB/IP client (OpenWrt x64 / Linux / HAOS)
```

This optional branch keeps the ESPHome Wi-Fi bridge and its installer unchanged.
The new firmware is a separate **ESP-IDF 6.1.1, USB CDC-only** build for
LilyGO T-QT Pro S3FN4R2. Its v1.1.0 firmware keeps a compressed, timestamped
volatile backlog, even when no serial terminal is connected.

1. Download `usb-recovery-firmware` from the branch's
   [USB recovery workflow](https://github.com/zalatnaicsongor/esphome-uart-console/actions/workflows/usb-recovery.yml).
2. Follow [firmware flashing/wiring and USB/IP client instructions](firmware/README.md).
   Flash only the ESP32. P2-5 (GPIO17 TX) → target RX; P2-6 (GPIO18 RX) ← target TX;
   P2-2 GND ↔ GND. Never connect VCC. Confirm target logic voltage.
3. On Windows, use only usbipd-win; on the independent wired Linux host, attach
   the device, identify the console MI_00 and open it using socat. MI_02 is
   diagnostics, including a timestamped block index.

The ESP has a 1.75-MiB fixed PSRAM budget for compressed/raw chunks and all
scratch/index metadata (32 KiB total fallback). No flash logging, mandatory host
capture, Wi-Fi provisioning, public TCP listener or target reboot action.
Full rings discard oldest undelivered bytes and count them. A disconnect after
USB submission cannot be made lossless; command queues do not replay.

The previously implemented [optional Windows RAM-only service](windows/README.md)
remains available in this branch, but **is not needed when using USB/IP**.
The branch does not deploy Pages or alter existing main CI.
