<#
.SYNOPSIS
  Lets this PC reach the panel over Wi-Fi when Windows Firewall blocks outgoing connections.

.DESCRIPTION
  Most PCs do not need this: Windows allows outgoing connections, and the panel is the side that listens (TCP port
  5747, docs/WIFI.md). Some PCs block outgoing connections by default. There this adds one rule:
  outgoing TCP to port 5747, to addresses in the local network only, on networks marked Private only.
  It opens no port on this PC. If your Wi-Fi is marked Public in Windows, set it to Private first.

  -Show prints the rule and changes nothing. -Remove deletes it. Windows asks for confirmation for the other two.
  Run through Tessera.cmd --wifi-firewall (and --wifi-firewall-off).
#>
param([switch]$Remove, [switch]$Show)

$ErrorActionPreference = 'Stop'
$Rule = @{
    Name          = 'Tessera-Wifi-Link'
    DisplayName   = 'Tessera: connect to the panel over Wi-Fi'
    Description   = 'Outgoing connections to the Tessera panel in the local network. Remove with Tessera.cmd --wifi-firewall-off.'
    Direction     = 'Outbound'
    Action        = 'Allow'
    Protocol      = 'TCP'
    RemotePort    = 5747
    RemoteAddress = 'LocalSubnet'
    Profile       = 'Private'
}
if ($Show) { [pscustomobject]$Rule | ConvertTo-Json -Compress; return }

$Identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$IsAdmin = ([Security.Principal.WindowsPrincipal]$Identity).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $IsAdmin) {
    Write-Host 'Windows will ask for permission to continue as administrator ...'
    # Bypass for this script only, as in Tessera.cmd: a script from a downloaded zip is refused under RemoteSigned
    $Arguments = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$PSCommandPath`"")
    if ($Remove) { $Arguments += '-Remove' }
    try { Start-Process -FilePath 'powershell.exe' -Verb RunAs -ArgumentList $Arguments -Wait }
    catch { Write-Host 'Cancelled. Nothing was changed.'; Start-Sleep -Seconds 3 }
    return
}

try {
    # Replaced rather than added twice: running this again is harmless.
    Get-NetFirewallRule -Name $Rule.Name -ErrorAction SilentlyContinue | Remove-NetFirewallRule
    if ($Remove) { Write-Host 'The firewall rule for the panel is removed.' }
    else {
        New-NetFirewallRule @Rule | Out-Null
        Write-Host 'This PC may now connect to the panel (TCP port 5747) on private networks.'
    }
}
catch { Write-Host "The firewall was not changed: $($_.Exception.Message)" -ForegroundColor Red }
Start-Sleep -Seconds 4
