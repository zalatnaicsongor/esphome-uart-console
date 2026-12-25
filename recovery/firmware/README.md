# Wired W1700K recovery console • LilyGO T-QT Pro S3FN4R2

USB-C connects the **ESP** to the **physical Windows Server 2025 Hyper-V host**. The second side is a fixed 115200 baud, 8-N-1, 3.3 V TTL UART on GPIO17/18. There is no Wi-Fi, TCP listener, provisioning, authentication service, baud detection, log prefix, target reset line or remote reboot action in this firmware. Your server's separate, access-controlled console relay provides remote access. The server and its wired management path must stay up independently of the W1700K. Hyper-V COM/VM pass-through is unnecessary.

## Wire and power
- USB-C **data** cable from the server to the LilyGO; use server power, not the AP.
- LilyGO P2-2 GND to target GND; P2-6 GPIO18 (RX) to target TX; P2-5 GPIO17 (TX) to target RX.
- Use only a verified 3.3 V TTL console; never RS-232 or 5 V TTL. Do **not** join VCC, reset, RTS, CTS or boot pins. No existing adapter may also drive target RX. When in doubt, connect only target TX → GPIO18 and ground first (receive-only). Do not leave a driven signal connected to an unpowered device if that back-powers it.
- Board: [LilyGO schematic and pinout](https://github.com/Xinyuan-LilyGO/T-QT/blob/230f0c0ea7677fdde29ca7a49a419dbf597e6b3e/schematic/T-QT-Pro.pdf). Target pad order is **not** assumed here. The board remains blank; its display is intentionally unused.
- If you already own a USB-to-3.3 V UART adapter, that is the simpler hardware option. It normally lacks this firmware's offline capture and diagnostics.

## Flash only the LilyGO (one-time, local, replaces its Wi-Fi bridge)
Disconnect target UART during programming. Put the LilyGO in ROM download mode: hold its BOOT button while connecting USB; release after the ROM COM port appears. If already powered, hold BOOT, tap RESET and release BOOT. Identify that port (not the AP). Windows PowerShell, from the extracted project:
```powershell
py -m pip install "esptool==5.7.0"
Get-FileHash .\dist\T-QT-Pro-S3FN4R2-USB-UART-v1.0.0.bin -Algorithm SHA256
py -m esptool --chip esp32s3 --port COM7 write-flash 0x0 .\dist\T-QT-Pro-S3FN4R2-USB-UART-v1.0.0.bin
```
Replace COM7. Compare with `dist/SHA256SUMS.txt` in the downloadable firmware artifact. Reset the ESP normally if esptool leaves it in download mode. The **runtime** USB device is different from the ROM; its COM numbers may change. The old ESPHome web installer flashes the **Wi-Fi** version, not this wired build. This is NOT a router sysupgrade file.

## Identify and operate the ports
```powershell
Get-PnpDevice -Class Ports -PresentOnly |
  Where-Object InstanceId -match 'VID_303A&PID_4002' |
  Select-Object FriendlyName, InstanceId
```
- **MI_00**: target console. **MI_02**: read-only diagnostics. Use the interface number rather than assuming which COM number is smaller. Source descriptors use product `W1700K Recovery UART` and chip-specific serial `KIRBY-<12 uppercase hex>`. The composite child may have a Windows-generated ID; check its USB parent for the serial when multiple units are present.
- Open console with DTR **on**, RTS **off**, 115200-8N1, no hardware/software flow control and no local echo. No handshake, DTR/RTS or break signals propagate to target pins. Normal bytes pass unmodified, including ANSI escapes and control characters. OS terminal settings determine whether colors/arrows are rendered correctly. One local process should own MI_00.
- Run the host capture service continuously **before** restarting the AP. The companion Windows relay retains the serial-byte backlog only in RAM; see [Windows setup](../windows/README.md). Remote terminal attachment is not required for capture. Do not expose a raw COM/TCP port publicly.
- With DTR asserted on MI_02 a plain line appears once per second: capacity, queued, captured, evicted, usb_submitted, fifo_overruns, rx_pressure, frame_errors, parity_errors. Writing on MI_02 has no effect on the target. Counters start anew on ESP reset.

## What survives a disconnect?
1. AP reboots: powered ESP and Windows capture stay up. Capture starts after the ESP's own UART initialization, so power it **before** the router.
2. Remote terminal detaches, but host still reads COM: the Windows host continues retaining received bytes in its bounded in-memory archive (compressed, timestamped chunks); no need to fit that output in device RAM.
3. COM closes or the host stalls while ESP has power: a 1,835,008-byte FIFO retains target output (~159 seconds at continuous 115200-8N1; typically longer for boot messages). If PSRAM is absent or allocation fails, capacity is 32,768 bytes (~2.84 seconds); MI_02 reports the actual capacity. When full, oldest output is discarded and counted. Backlog drains oldest first when MI_00 accepts data; output already submitted to USB or cached by Windows but not read by the process is **not guaranteed**. Finite buffers and a three-wire UART without flow control cannot promise zero loss.
4. Device or server USB power goes away: ESP RAM is volatile. Use a protected/UPS-backed host and a continuously running capture service. This does not log to ESP flash.
5. Host→target input: pending software commands are discarded across DTR-low, new USB enumeration or detach. Bytes already accepted by the UART hardware can finish; there is no reconnect replay. If an operator disconnects but a persistent host agent owns COM, that agent is responsible for not queueing old operator input.

## Build and verification
In an activated ESP-IDF **v6.1.1** environment:
```sh
idf.py set-target esp32s3
idf.py build
(cd build && python -m esptool --chip esp32s3 merge-bin -o ../factory.bin @flash_args)
cc -std=c17 -Wall -Wextra -Werror -pedantic -I main main/pump.c tests/pump_test.c -o pump_test && ./pump_test
```
Dependencies are pinned by `dependencies.lock`; no cloud credentials or network settings go into the image. The downloadable Actions artifact contains the image, its integrity metadata, and the verification transcript; hardware commissioning is still required. To test the actual Windows USB and UART hardware, **disconnect both router wires**, temporarily jumper GPIO17 ↔ GPIO18, close the relay service to release COM, and run (replace COM11 with MI_00):
```powershell
py -m pip install pyserial
py .\tools\loopback.py COM11 --pins-jumpered-target-disconnected
```
This deliberately transmits binary test data: never run it while wired to a live target. Remove the jumper, reconnect the target, start the relay and observe normal output before relying on remote recovery. UART→USB buffering can be tested independently with a powered second UART source while the COM port is closed.

References: [Espressif USB CDC example at the actual SDK tag](https://github.com/espressif/esp-idf/tree/v6.1.1/examples/peripherals/usb/device/tusb_serial_device), [pinned USB component](https://components.espressif.com/components/espressif/esp_tinyusb/versions/2.3.0).
