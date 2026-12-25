# Wired W1700K recovery console • LilyGO T-QT Pro S3FN4R2

USB-C connects the **ESP** to the **physical Windows Server 2025 Hyper-V host**. The second side is a fixed 115200 baud, 8-N-1, 3.3 V TTL UART on GPIO17/18. There is no Wi-Fi, TCP listener, provisioning, authentication service, baud detection, log prefix, target reset line or remote reboot action in this firmware. Share only this USB device using [usbipd-win](https://github.com/dorssel/usbipd-win) on Windows; attach it to the independent wired Linux/OpenWrt x64 host using USB/IP. No custom Windows console service, Windows SSH service or Hyper-V USB pass-through is required. The server and USB/IP client must both remain reachable independently of the W1700K.

## Wire and power
- USB-C **data** cable from the server to the LilyGO; use server power, not the AP.
- LilyGO P2-2 GND to target GND; P2-6 GPIO18 (RX) to target TX; P2-5 GPIO17 (TX) to target RX.
- Use only a verified 3.3 V TTL console; never RS-232 or 5 V TTL. Do **not** join VCC, reset, RTS, CTS or boot pins. No existing adapter may also drive target RX. When in doubt, connect only target TX → GPIO18 and ground first (receive-only). Do not leave a driven signal connected to an unpowered device if that back-powers it.
- Board: [LilyGO schematic and pinout](https://github.com/Xinyuan-LilyGO/T-QT/blob/230f0c0ea7677fdde29ca7a49a419dbf597e6b3e/schematic/T-QT-Pro.pdf). Target pad order is **not** assumed here. The board remains blank; its display is intentionally unused.
- If you already own a USB-to-3.3 V UART adapter, that is the simpler hardware option. It normally lacks this firmware's compressed offline capture and diagnostics.

## Flash only the LilyGO (one-time, local, replaces its Wi-Fi bridge)
Disconnect target UART during programming. Put the LilyGO in ROM download mode: hold its BOOT button while connecting USB; release after the ROM COM port appears. If already powered, hold BOOT, tap RESET and release BOOT. Identify that port (not the AP). Windows PowerShell, from the extracted project:
```powershell
py -m pip install "esptool==5.7.0"
Get-FileHash .\dist\T-QT-Pro-S3FN4R2-USB-UART-v1.1.0.bin -Algorithm SHA256
py -m esptool --chip esp32s3 --port COM7 write-flash 0x0 .\dist\T-QT-Pro-S3FN4R2-USB-UART-v1.1.0.bin
```
Replace COM7. Alternatively flash directly from macOS/Linux using the same esptool command and the verified local serial device path, before connecting the ESP to Windows. Compare with `dist/SHA256SUMS.txt` in the downloadable firmware artifact. Reset the ESP normally if esptool leaves it in download mode. The **runtime** USB device is different from the ROM; its COM numbers may change. The old ESPHome web installer flashes the **Wi-Fi** version, not this wired build. This is NOT a router sysupgrade file.

## Identify and operate the ports

### Recommended: Windows USB/IP server + independent Linux client

On the Windows physical host, install `usbipd-win`, then list and share the **specific LilyGO** by its physical bus ID in an elevated PowerShell. Identify it by unplug/replug and VID/PID **303A:4002**. Binding persists across server restarts.

```powershell
usbipd list
usbipd bind --busid <ESP_BUSID>
```

Restrict the existing `usbipd` firewall rule (TCP 3240) to the specific wired USB/IP client IP. Do not expose USB/IP publicly: it has no built-in authentication or encryption. Attach on a wired Linux client, not the AP undergoing recovery.

```sh
modprobe vhci-hcd
modprobe cdc_acm
usbip list -r WINDOWS_LAN_IP
usbip attach -r WINDOWS_LAN_IP -b ESP_BUSID
usbip port
ls /dev/ttyACM*
```

For OpenWrt, install build-matching `usbip-client` (includes its `usbip` and `kmod-usbip-client` dependencies) and `kmod-usb-acm` where available; never force-install kernel modules compiled for another kernel. On HAOS 18.x, use the actual OS host shell, not a restricted app container. One client owns the whole composite USB device. Locate MI_00 by the USB interface number under `/sys/class/tty/ttyACM*/device`; MI_02 is diagnostic. Linux udev systems may also provide a stable `/dev/serial/by-id/` path. Do not assume a particular ACM number.

Then run, substituting the verified device path:

```sh
socat STDIO,rawer,escape=0x1d /dev/ttyACM0,b115200,raw,echo=0
```

This keeps terminal colors/control bytes intact (Ctrl-] exits locally); DTR must be asserted when the console opens. Reattach USB/IP after a USB reset or disconnect; it is not persistent. With no reader, the ESP buffers target output as below. No process on Windows besides usbipd is needed.

### Optional: direct Windows COM access (previous host-relay approach)
If you have instead attached the device directly to Windows, its two COM ports
can be identified as follows. Do not try to open these ports on Windows while
the device is attached over USB/IP.

```powershell
Get-PnpDevice -Class Ports -PresentOnly |
  Where-Object InstanceId -match 'VID_303A&PID_4002' |
  Select-Object FriendlyName, InstanceId
```
- **MI_00**: target console. **MI_02**: diagnostic-only (never writes to target UART). Use the interface number rather than assuming which COM number is smaller. Source descriptors use product `W1700K Recovery UART` and chip-specific serial `KIRBY-<12 uppercase hex>`. The composite child may have a Windows-generated ID; check its USB parent for the serial when multiple units are present.
- Open console with DTR **on**, RTS **off**, 115200-8N1, no hardware/software flow control and no local echo. No handshake, DTR/RTS or break signals propagate to target pins. Normal bytes pass unmodified, including ANSI escapes and control characters. OS terminal settings determine whether colors/arrows are rendered correctly. One local process should own MI_00.
- Open the terminal before restarting the AP if you want to capture the entire boot remotely. If you leave the terminal closed, the LilyGO keeps unsent output in its RAM queue, and drains it when MI_00 opens again. The earlier [optional Windows service](../windows/README.md) is not required for the USB/IP route.
- With DTR asserted on MI_02, status lines once a second report compressed storage and logical queue usage separately. `capacity` is the overall fixed archive budget, `arena` the encoded-byte arena, `records` the metadata limit, `blocks` the sealed chunks, `stored` the compressed/raw bytes in the arena, `pending` the unsealed raw bytes, and `queued` the total unsent original bytes. `captured = evicted + usb_submitted + queued`; UART driver overruns are separately reported because bytes physically never received cannot be counted exactly. `oldest_ms` and `newest_ms` are conservative uptime bounds of queued bytes, not wall-clock timestamps. Send a literal `i` to MI_02 for an incremental sealed-block index (`first_ms,last_ms,logical,stored,sent`), at most one line per 10 ms; `index_gap` means chunks drained/evicted during enumeration. No diagnostics, timestamps or metadata enter MI_00. Do not mistake the two interfaces.

## Compressed volatile backlog

- A single **1,792 KiB (1,835,008-byte) PSRAM allocation** houses the entire compressed arena, fixed index, encoder/decoder scratch and pending raw bytes. This leaves space on the 2 MiB device. The diagnostic `arena`/ `records` values reflect the actual compiled layout. If allocation fails, the whole archive uses a fixed **32 KiB fallback** (including scratch/metadata, not 32 KiB of incompressible payload).
- Independent chunks seal at up to **4 KiB**, or after approximately **five seconds on the next arrival**. Each carries first/last monotonic milliseconds since ESP boot. No periodic checkpoint, flash write or NTP/RTC dependency. Incomplete chunks remain raw and drain immediately when a host is listening. Lossless LZSS with short matches and a fixed 2 KiB rolling hash table has no dynamic allocations. Blocks that don't shrink are stored raw. The archive is a drop-oldest FIFO by compressed bytes and metadata count, not a history recorder. No second decompressed copy of the archive.
- Retention varies with content. At 115200-8N1 the UART carries up to 11,520 data bytes/s. Incompressible data fills the encoded arena after roughly 2.4 minutes of continuous output; compressible logs can stay much longer. As an illustrative verified software test, 100,000 repetitive bytes retained in the 32 KiB fallback used 13,360 stored/pending bytes. Actual router logs and hardware throughput have not been measured. Queued bytes are removed when submitted to USB, so bytes already drained from the ESP cannot be retrieved from it later. If you want a durable file, capture explicitly on the Linux client.
- Target/AP reboots: powered ESP and independent wired client can stay up. Capture starts after ESP UART initialization, so power it **before** the router. On AP power loss, avoid back-powering the unpowered target through TX.
- COM closes / USB/IP disconnects while ESP remains powered: unsent chunks persist in memory. Backlog drains oldest first when MI_00 accepts data; output already submitted to USB/host but not actually read is **not guaranteed**. Finite buffers without UART flow control cannot promise zero loss.
- ESP reset or power loss: RAM is volatile. No logs are written to flash. DTR-low, USB detach and fresh enumeration discard all pending software commands; bytes already submitted to the UART hardware can finish, but no software command queue replays across disconnect. CDC control signals do not propagate to the target.

## Build and verification
In an activated ESP-IDF **v6.1.1** environment:
```sh
idf.py set-target esp32s3
idf.py build
(cd build && python -m esptool --chip esp32s3 merge-bin -o ../factory.bin @flash_args)
cc -std=c17 -Wall -Wextra -Werror -pedantic -I main main/pump.c main/lzss.c tests/pump_test.c -o pump_test && ./pump_test
```
Dependencies are pinned by `dependencies.lock`; no cloud credentials or network settings go into the image. The downloadable Actions artifact contains the image, its integrity metadata, and the verification transcript; hardware commissioning is still required. To test the actual Windows USB and UART hardware, **disconnect both router wires**, temporarily jumper GPIO17 ↔ GPIO18, release the serial port from any other process or USB/IP client, and run (replace COM11 with MI_00):
```powershell
py -m pip install pyserial
py .\tools\loopback.py COM11 --pins-jumpered-target-disconnected
```
This deliberately transmits binary test data: never run it while wired to a live target. Remove the jumper, reconnect the target, attach USB/IP and observe normal output in the console before relying on remote recovery. UART→USB buffering can be tested independently with a powered second UART source while the COM port is closed.

References: [Espressif USB CDC example at the actual SDK tag](https://github.com/espressif/esp-idf/tree/v6.1.1/examples/peripherals/usb/device/tusb_serial_device), [pinned USB component](https://components.espressif.com/components/espressif/esp_tinyusb/versions/2.3.0).
