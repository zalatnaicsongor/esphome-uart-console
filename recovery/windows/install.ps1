#Requires -Version 5.1
#Requires -RunAsAdministrator
[CmdletBinding()]
param([Parameter(Mandatory)][ValidatePattern('^COM[1-9][0-9]{0,3}$')][string]$Port,
      [Parameter(Mandatory)][ValidatePattern('^[a-z][a-z0-9_-]{0,19}$')][string]$Operator,
      [Parameter(Mandatory)][ipaddress]$JumpIPv4,
      [ValidateRange(2,32)][int]$MemoryMiB=32)
$ErrorActionPreference='Stop'
$b=$JumpIPv4.GetAddressBytes()
if ($b.Count -ne 4 -or !(($b[0] -eq 10) -or ($b[0] -eq 172 -and $b[1] -ge 16 -and $b[1] -le 31) -or ($b[0] -eq 192 -and $b[1] -eq 168))) { throw 'Use the actual private IPv4 of the wired x64 SSH gateway.' }
$account=Get-LocalUser -Name $Operator
if (!$account.Enabled) {throw 'Dedicated local console user must be enabled.'}
$members=Get-LocalGroupMember -SID 'S-1-5-32-544'
if ($members.SID.Value -contains $account.SID.Value) {throw 'The console account must not be a local administrator.'}
$dev=@(Get-PnpDevice -Class Ports -PresentOnly | Where-Object { $_.FriendlyName -match ('\('+[regex]::Escape($Port)+'\)$') })
if($dev.Count -ne 1 -or $dev[0].InstanceId -notmatch '^USB\\VID_303A&PID_4002&MI_00\\') {throw 'No single data-interface (MI_00) USB device found on this COM port. Choose the recovery firmware data port, NOT MI_02 diagnostics.'}
# Verify the commissioned firmware's board-specific USB parent iSerial.
$ancestor=$dev[0].InstanceId
$matched=$false
for($i=0;$i -lt 4;$i++){
 if($ancestor -match '^USB\\VID_303A&PID_4002\\KIRBY-[0-9A-F]{12}$'){$matched=$true;break}
 $ancestor=(Get-PnpDeviceProperty -InstanceId $ancestor -KeyName DEVPKEY_Device_Parent -ErrorAction SilentlyContinue).Data
 if(!$ancestor){break}
}
if(!$matched){throw 'Cannot verify the KIRBY-<12 hex> USB parent iSerial. Do not select an arbitrary serial device.'}
$root=Join-Path $env:ProgramData 'W1700K-UART'
if(Test-Path $root){throw "Existing install at $root. Review current configuration before reinstalling."}
if(Get-Service W1700KUart -ErrorAction SilentlyContinue){throw 'Service already exists.'}
$serviceExe=Join-Path $root 'uart-relay.exe'
$src=Join-Path $PSScriptRoot 'uart-relay.exe'
$sum=(Get-Content -LiteralPath (Join-Path $PSScriptRoot 'uart-relay.exe.sha256') -Raw).Trim().Split(' ')[0]
if((Get-FileHash -LiteralPath $src -Algorithm SHA256).Hash -ne $sum){throw 'Windows relay digest mismatch.'}
function Acl([string[]]$a){ & icacls.exe @a | Out-Null; if($LASTEXITCODE){throw "Cannot set ACL ($LASTEXITCODE)" } }
# Fresh folder; never operate on an existing user-created directory or junction.
[void](New-Item -ItemType Directory -Path $root -ErrorAction Stop)
$opSid='*'+$account.SID.Value
Acl @($root,'/inheritance:r','/grant:r','*S-1-5-32-544:(OI)(CI)(F)','*S-1-5-18:(OI)(CI)(F)','*S-1-5-19:(OI)(CI)(RX)',($opSid+':(OI)(CI)(RX)'))
Copy-Item -LiteralPath $src -Destination $serviceExe
$cfg=[ordered]@{InstanceID=$dev[0].InstanceId;OperatorSID=$account.SID.Value;JumpIPv4=$JumpIPv4.ToString();MemoryMiB=$MemoryMiB}
[IO.File]::WriteAllText((Join-Path $root 'relay.json'),($cfg|ConvertTo-Json),(New-Object Text.UTF8Encoding($false)))
$res=Invoke-CimMethod -ClassName Win32_Service -MethodName Create -Arguments @{
 Name='W1700KUart';DisplayName='W1700K USB recovery console';PathName=('"{0}" service' -f $serviceExe)
 ServiceType=[byte]16;ErrorControl=[byte]1;StartMode='Automatic';DesktopInteract=$false;StartName='NT AUTHORITY\LocalService'
}
if($res.ReturnValue -ne 0){throw "Service creation failed ($($res.ReturnValue)); see rollback in README."}
Start-Service W1700KUart
& $serviceExe status
if($LASTEXITCODE){throw 'Service installed, but local status check failed. Do not enable remote SSH until fixed.'}
Write-Output "Installed locally; raw console has no TCP listener. SSH, firewall and any router settings were NOT modified. See README."
