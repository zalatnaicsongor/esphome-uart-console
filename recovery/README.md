# Independent wired UART recovery

```text
target console ← 3.3V TTL → T-QT Pro ← USB-C → Windows Server physical host
                                              ↑
                                       wired LAN / trusted SSH jump
```

This optional branch keeps the ESPHome Wi-Fi bridge and its installer unchanged.
The new firmware is a separate **ESP-IDF 6.1.1, USB CDC-only** build for
LilyGO T-QT Pro S3FN4R2. The host relay is a separate x64 Windows service with
a local-only named pipe and scoped OpenSSH forced command.

1. Download `usb-recovery-firmware` and `usb-recovery-windows-x64` from the
   branch's [USB recovery workflow](https://github.com/zalatnaicsongor/esphome-uart-console/actions/workflows/usb-recovery.yml).
2. Follow [firmware flashing and wiring](firmware/README.md). Flash only the
   ESP32. P2-5 (GPIO17 TX) → target RX; P2-6 (GPIO18 RX) ← target TX;
   P2-2 GND ↔ GND. Never connect VCC. Confirm target logic voltage.
3. Follow [Windows commissioning](windows/README.md) to identify CDC port
   MI_00 (console), install the RAM-only service, configure access and verify
   the actual hardware path before relying on recovery.

| Stage | Capture retention while powered |
| --- | --- |
| ESP | 1.75 MiB PSRAM FIFO; 32 KiB fallback if needed; diagnostics on MI_02 |
| Windows | bounded 32 MiB serial-buffer budget, timestamped compressed chunks with raw fallback |
| Remote operator | unconsumed scrollback from the last 10 min + live stream; older retained output is available by explicit on-demand client export |

The Windows service writes **no serial-byte journal or log files**. Host RAM
is volatile and ordinary OS paging/dumps can persist it. Only an intentional
client-side export creates files. Full rings discard oldest bytes and report
loss; UART reception itself cannot be guaranteed when hardware buffers
overflow. Keyboard commands are not queued for replay after disconnect.

No Wi-Fi provisioning, public TCP listener, firmware auto-flashing, VM USB
pass-through, hidden routing or embedded credentials. Read the host
installation guide's security/acceptance steps and recovery limitations before
enabling access. The branch does not deploy Pages or alter existing main CI.
