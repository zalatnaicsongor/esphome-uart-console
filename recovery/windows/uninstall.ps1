#Requires -RunAsAdministrator
#Requires -Version 5.1
[CmdletBinding()]param()
$ErrorActionPreference='Stop'
$root=Join-Path $env:ProgramData 'W1700K-UART'
$service=Get-CimInstance Win32_Service -Filter "Name='W1700KUart'"
if ($service) {
 $expected=('"{0}" service' -f (Join-Path $root 'uart-relay.exe'))
 if ($service.PathName -ne $expected) {throw 'Unexpected service image path. No changes made.'}
 if ($service.State -ne 'Stopped') { Stop-Service W1700KUart }
 $result=Invoke-CimMethod -InputObject $service -MethodName Delete
 if($result.ReturnValue -ne 0){throw "Service removal failed ($($result.ReturnValue))"}
}
Write-Host "Service removed. RAM capture discarded; settings and executable retained at $root. Revoke the dedicated SSH key and remove your Match block before removing those files. No firewall/SSHD rules modified."
