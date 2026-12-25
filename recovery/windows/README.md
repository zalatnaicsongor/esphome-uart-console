# W1700K wired recovery: Windows Server 2025 x64 host

`W1700K UART ←3.3 V TTL→ LilyGO T-QT Pro ←USB data cable→ Windows host ←wired LAN→ x64 gateway`. Run on the **physical host**, not a Hyper-V guest. The AP's Wi-Fi is not involved. A physical cable, functioning independently powered board/host, correctly commissioned Windows account/COM and an already-authorized jump route are prerequisites. Nothing here flashes or changes the W1700K, changes the host network, or exposes a public port.

## Install on the host (elevated Windows PowerShell, not a VM)

1. Flash the [companion **dual CDC** firmware](../firmware/README.md) to the LilyGO; close any flasher, ESPhome dashboard, IDE or serial monitor. Connect its USB-C **data** cable to the wired Windows host. Do not feed USB or target VCC into the target's TTL header. Two USB serial ports should appear. Use Windows' in-box usbser driver. Identify by unplug/replug and parent identity, not COM number alone:

   ```powershell
   Get-PnpDevice -Class Ports -PresentOnly | Format-Table FriendlyName,InstanceId -Auto
   # To inspect a selected child's USB parent (one layer up if necessary):
   Get-PnpDeviceProperty -InstanceId '<child instance ID>' -KeyName DEVPKEY_Device_Parent
   ```

   Firmware VID/PID = **303A:4002**. Target console = **MI_00**; diagnostics = **MI_02**, never use it as the console. The parent USB serial is `KIRBY-<12 uppercase hex>`. A child may have a Windows-generated instance suffix. Record the parent/port pair. The service re-enumerates the *present* commissioned instance on every reopen and follows COM renumbering; if replugging into a different USB socket changes its instance ID, recommission rather than guessing. DTR on; RTS off; 115200-8N1 with no flow control.

2. Use a dedicated, local, non-admin Windows account (example `uartconsole`, **not** a Hyper-V administrator, Remote Desktop user, or member of other privileged groups). If you need to create it: `New-LocalUser -Name uartconsole -Password (Read-Host 'Unique local password' -AsSecureString)`. Do not send that password. SSH for this account must be key-only. Reuse an existing restricted, non-admin account only if its other work won't be disrupted.

3. From the extracted package, after comparing the package SHA-256 with the separately delivered value:
   ```powershell
   # COM7 is an EXAMPLE. Substitute the actual data COM and the *wired* jump router IPv4.
   .\install.ps1 -Port COM7 -Operator uartconsole -JumpIPv4 10.77.0.1 -MemoryMiB 32
   & "$env:ProgramData\W1700K-UART\uart-relay.exe" status
   ```
   Installer checks the EXE hash and MI_00, creates a **LocalService** Windows service `W1700KUart` at automatic startup, and applies explicit local ACLs. The serial journal is RAM only; no capture directory, serial log file, or spool is created. It **does not** install/enable SSH, change a firewall, create an account/key, configure a tunnel, or deploy anything to the router. For unsigned scripts subject to downloaded-file restrictions, inspect contents and use Unblock-File only on individual reviewed scripts, not a system-wide policy bypass. This version ships unsigned; sources and pinned checksums are included. Keep Windows hosts patched.

4. Only continue once local `status` reports `USBPresent: true`, a nonempty RAM stream ID, and `RXBytes` increasing when the target emits output. Do not reboot the router just to prove this.

## LAN-only access, through the existing authenticated gateway

The service listens on **no TCP/UDP port**. Its Windows named pipe rejects remote pipe clients. An explicit ACL permits the nominated Windows SID, LocalService and administrators; the client checks the pipe owner. Only Windows OpenSSH on the wired host is reached from the existing x64 gateway; do **not** open any router NAT/WAN/global-IPv6 port or publish a new Windows tunnel. From Windows' point of view the SSH client must originate at the specific private jump IP. A properly authenticated off-site person can still reach it *through* that hop; disable the authorized jump access if “local” means no off-site users whatsoever.

- Server 2025 includes OpenSSH, but its service may be disabled. Confirm `Get-Service sshd`. Configure before enabling. Use the designated Windows user's `%USERPROFILE%\.ssh\authorized_keys` and install the **public** half only of a separate console key (no passwords/private keys, no agent forwarding). Do not use the system's administrators_authorized_keys file. Inspect existing allow/deny group policy and the SSH service's actual listen address.
- Scope the Windows Defender Firewall **SSH** ingress to the x64 router's wired source IP and the Windows host's dedicated wired IP/interface. Do not add a narrow allow rule alongside an existing broad allow: it would still allow others. Example, only if this host's existing `OpenSSH-Server-In-TCP` rule is dedicated to this path and you have local console access:
  ```powershell
  $jump = '<x64-router-private-IPv4>'
  $hostIP = '<Windows-wired-private-IPv4>'
  Get-NetFirewallRule -Name 'OpenSSH-Server-In-TCP' | Get-NetFirewallAddressFilter
  Get-NetFirewallRule -Name 'OpenSSH-Server-In-TCP' | Get-NetFirewallAddressFilter |
    Set-NetFirewallAddressFilter -LocalAddress $hostIP -RemoteAddress $jump
  ```
  Review **all** other effective inbound rules that allow sshd.exe / TCP 22, including IPv6, Group Policy and preexisting broad rules. Preserve intentional access for unrelated accounts by planning separate rules rather than blindly rewriting them. No new firewall rule for UART is needed.
- Append this block for the one local account to the end of `%ProgramData%\ssh\sshd_config` (use lowercase Windows account name; adapt the trusted absolute host install path if different). Keep a local admin shell and backup for rollback:
  ```sshconfig
  Match User uartconsole
      AuthenticationMethods publickey
      PasswordAuthentication no
      PermitTTY no
      DisableForwarding yes
      ForceCommand C:/ProgramData/W1700K-UART/uart-relay.exe ssh
  ```
  Windows default ProgramData path contains no spaces. The forced executable first checks server-provided SSH_CONNECTION against the configured private jump IPv4, then matches **literal** commands `status`, `history`, `read <id> <offset> <count>`, `attach`. No client-provided string is sent to a shell. Missing source/command is refused. Ensure the program/config parent directories remain admin-owned and nonwritable by this account. No PTY, general-purpose login or forwarding on this Windows account. SSH forwarding on the already-approved x64 jump is separate. Only grant the gateway the specific route to Windows SSH when possible. Do not reuse the router host key/credential as the Windows host key/credential.
- Validate the *installed* Windows OpenSSH build/config before enabling access. Example using your verified private IPs:
  ```powershell
  $sshd="$env:WINDIR\System32\OpenSSH\sshd.exe"
  & $sshd -t; if($LASTEXITCODE){throw 'Invalid SSH config; do not activate'}
  & $sshd -T -C "user=uartconsole,host=localhost,addr=$jump,laddr=$hostIP,lport=22" |
    Select-String 'forcecommand|disableforwarding|permittty|authenticationmethods|passwordauthentication'
  ssh-keygen -lf "$env:ProgramData\ssh\ssh_host_ed25519_key.pub"
  ```
  Only after those pass and firewall policy is scoped, enable/start sshd (or carefully reload the existing service). Verify the Windows SSH host key fingerprint out-of-band before trusting it. On the management workstation use the existing Cloudflare Access-authenticated x64 SSH alias as a jump host:
  ```sshconfig
  Host w1700k-console
      HostName <Windows-wired-private-IPv4>
      User uartconsole
      ProxyJump <existing-authenticated-x64-ssh-alias>
      IdentityFile ~/.ssh/w1700k-console
      IdentitiesOnly yes
      ForwardAgent no
      StrictHostKeyChecking yes
  ```
  Provision the verified Windows host key in known_hosts; identify the correct x64 alias/public key independently. No passwords, Access tokens, private keys or router data are bundled here.
- Acceptance gates, in order: from another ordinary LAN IP, direct Windows SSH must be blocked by firewall; from the authorized x64 hop, `ssh -T w1700k-console status` must succeed; `ssh -T w1700k-console whoami` must be **rejected**, not return a username; port-forward requests must be refused; only then give the restricted Windows public-key authorization to the chosen operator. Check Windows Event Viewer > OpenSSH > Operational for auth failures. Do not remove admin access to fix a configuration mistake. If there is no verified wired management route or Windows account enablement, you do not yet have a remote console.

## Terminal and RAM-only drain

- macOS/Linux terminal: `python3 terminal.py w1700k-console` for raw, ANSI-preserving, interactive target IO (**Ctrl-] exits locally**; Ctrl-C goes to the target). Every attach automatically replays only **not-yet-delivered retained output from the last 10 minutes**, then seamlessly follows live bytes. The server keeps a single terminal high-water cursor into the journal, advanced after the actual successful bytes of each bounded pipe write. A subsequent attach skips bytes already handed off, including those delivered while previously live. A disconnect during replay preserves the unsent cursor position; the next attach resumes those remaining bytes if they are still retained and within the ten-minute window. A host pipe-write completion does not prove that the remote human actually saw the data; recover pre-existing output through the separate archive when necessary. The terminal cursor never deletes archive bytes or affects independent archive readers. Chunks seal at 64 KiB or after five seconds on the next arrival; a chunk straddling the cutoff may add up to about five seconds of earlier bytes. If the device has been quiet for longer than ten minutes, replay is empty. Input is not forwarded until the initial replay has been sent. Ordinary `ssh -T ... attach` also supplies binary stdio but a human's local terminal may still be line-buffered. One writer; concurrent attach is rejected. USB loss immediately invalidates the session; reconnect intentionally. Neither Windows nor this client queues/replays old **input** to a reattached board. Bytes already accepted by the USB/target cannot be recalled.
- `ssh -T w1700k-console status`: read-only JSON with `Archive.ID, Oldest, Next` logical byte offsets, `Capacity, StoredBytes, Blocks` journal statistics, USB/writer state, `Generation` (USB opens), `TerminalCursor` (exclusive last terminal byte handed off), `TerminalOverwritten` (prior gap from cursor to currently retained oldest, if any), and `LastWriterEnd` reason when a slow writer disconnects. The range [0, Oldest) is no longer retained. `ssh -T w1700k-console history` gives the last up-to-256 KiB within the ten-minute window from that same ring, without consuming anything. No extra status bytes enter the live console. A slow or overtaken live client is disconnected rather than blocking capture or silently mixing missing output. Inspect status and drain what remains.
- Entire retained RAM journal: **optional and explicitly requested client-side export** with `python3 drain.py w1700k-console w1700k-boot.raw` on your management workstation. With `--follow` it catches up on the backlog before fetching newly arrived bytes, independent of any writer. Re-run the same command after a network interruption. It downloads exact ranges (up to 1 MiB), advances the local cursor only after fsync, and refuses partial responses, new stream IDs, rewind and missing ranges. Reads never delete or acknowledge others' history. If output already expired, start a **new file** with `--from-oldest` only if you accept the reported gap. Do not separate an intentional export from its .cursor.json sidecar or run two jobs against one output. This client creates files only when explicitly invoked with an output path. To read directly into stdout without a file, use `ssh -T w1700k-console read <ID> <offset> <count>`, with ID and valid retained range from status. Raw output may contain passwords, tokens and terminal escape sequences; do not publish. No host-to-target bytes are journaled (the target might itself echo them).
- **Memory-only, maximum 32 MiB serial-buffer budget on the Windows service**. A fixed circular arena stores independent **zlib (Go standard library, BestSpeed) or raw** blocks. Compression is used only when it reduces size. Full blocks are at most 64 KiB; the current unsealed block remains immediately readable. Aside from the single arena, the budget includes a bounded 32-byte-per-block index (at most 1 MiB), one raw partial block and shared 64 KiB compression/decompression scratch. The remaining 1 MiB reserves all 8 bounded work chunks, serial/input reads and named-pipe transport buffering. There is no second history ring or accumulating live queue. Even continuously incompressible UART output at 115200-8N1 (11,520 data bytes/s) retains approximately **45 minutes** under a constant saturated stream; compressible console text can last much longer. For extremely low-rate input, the fixed index can be the limiting factor. Real compression ratio is workload-dependent; no unlimited retention guarantee. Set `-MemoryMiB` between 2 and 32 MiB at installation to reduce the budget. Old whole blocks are evicted and the absolute uncompressed byte offset advances, so `drain.py` stops on the precise gap rather than silently skipping it. Reads never delete retained data.
- The server writes **no serial-byte journal or log files**. The serial history and its ID are lost on service restart, host reboot or host loss of power. Each new service process resets the terminal high-water cursor and randomly generates a new ID, so a client cannot incorrectly resume an older stream at the new stream's offset zero. USB disconnect alone preserves the in-memory ring while the service keeps running; `Generation` alerts the operator to reopening the bridge. Go runtime, reusable standard-library codec working state and OS overhead are separate from the serial-buffer budget. The buffer index records the Windows host arrival clock; a backwards clock adjustment is clamped for ordering, so scrollback cutoff is approximate rather than an authoritative timestamp for the target. RAM-only is application behavior; Windows paging, hibernation and system/process dumps may persist memory, and a client can intentionally capture output. If a stricter never-to-disk policy is needed, configure OS crash dumps, paging/hibernation and encryption separately; this package changes none of those.
- This cannot recover bytes physically never received. Target→bridge TTL is not flow-controlled; finite ESP buffering, disconnected/powered-off cable, DTR off, physical UART overrun, host USB faults or power loss can leave gaps. The **MI_02** firmware diagnostics COM is deliberately not opened as target data. Use the companion firmware's loss/high-water diagnostics when verifying delivery; Windows byte offsets count what Windows actually received. Standard Windows SSH, USB enumeration, real UART traffic and sustainable rate still require the physical commissioning tests above.

## Removal / restore

Revoke the dedicated authorized key and disable the dedicated account; remove its specific sshd Match block, validate sshd config and restore your original firewall policy only if appropriate. Run `.\uninstall.ps1` from an elevated host shell to stop/delete the service. This destroys the RAM journal and deliberately leaves the settings and executable under ProgramData. If you want to keep captured bytes, explicitly drain first on your management workstation. An administrator can remove that **specific** installation directory after verifying its contents; avoid broad recursive deletes or touching unrelated SSH accounts. The installer refuses to overwrite an existing directory. If you already installed the former disk-journal prototype, stopping it and installing this version does not automatically erase old logs: explicitly review/remove those files under your own direction.

## Build & verification
Go 1.26+, source included. The [USB recovery Actions build](https://github.com/zalatnaicsongor/esphome-uart-console/actions/workflows/usb-recovery.yml) supplies a ready-to-extract x64 package. `go test -race ./...`, `python3 -m unittest -v test_drain test_terminal`. Build x64 on Linux/macOS via `CGO_ENABLED=0 GOOS=windows GOARCH=amd64 go build -trimpath -buildvcs=false -ldflags="-s -w" -o uart-relay.exe .`; on Windows set those env vars in PowerShell instead. Dependency identity is pinned in go.mod/go.sum; build requires no CGO. Prebuilt PE x64 requires no Go/Python install on Windows; Python is only for optional client utilities. See tests.txt, drain-test.txt and bench.txt (synthetic x64 cloud compression and drain throughput, not physical hardware benchmarks). Race tests exercise actual client/service stream logic over a simulated UART; no Windows/physical test is claimed.

Primary references: [Microsoft Server 2025 OpenSSH installation](https://learn.microsoft.com/en-us/windows-server/administration/openssh/openssh_install_firstuse), [Windows-specific OpenSSH settings](https://learn.microsoft.com/en-us/windows-server/administration/openssh/openssh-server-configuration), [OpenSSH sshd_config](https://man.openbsd.org/sshd_config), [USB CDC/usbser](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/usb-driver-installation-based-on-compatible-ids), [Win32 COM timeouts](https://learn.microsoft.com/en-us/windows/win32/api/winbase/ns-winbase-commtimeouts), [Microsoft named-pipe transport](https://github.com/microsoft/go-winio).
