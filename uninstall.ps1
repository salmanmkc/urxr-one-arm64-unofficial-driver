#requires -RunAsAdministrator
<#
.SYNOPSIS
  Removes the unofficial ARM64 UsbStreamDriver and its test certificate.
  Pass -DisableTestSigning to also turn test signing off (reboot required).
#>
param([switch]$DisableTestSigning)
$ErrorActionPreference = 'Stop'

$subject = 'CN=UsbStreamDriver ARM64 Community Test Signing'

# Find staged packages that came from our INF and are signed by our test cert.
$current = @{}
foreach ($line in (pnputil /enum-drivers)) {
    if ($line -match '^\s*Published Name\s*:\s*(\S+)') { $current = @{ Published = $Matches[1] } }
    elseif ($line -match '^\s*Original Name\s*:\s*(\S+)') { $current.Original = $Matches[1] }
    elseif ($line -match '^\s*Signer Name\s*:\s*(.+)$') {
        $current.Signer = $Matches[1].Trim()
        if ($current.Original -ieq 'usbstreamdriver.inf' -and $subject -like "*$($current.Signer)*") {
            Write-Host "Removing $($current.Published)"
            pnputil /delete-driver $current.Published /uninstall /force
        }
    }
}

foreach ($store in 'Root', 'TrustedPublisher') {
    Get-ChildItem "Cert:\LocalMachine\$store" | Where-Object Subject -eq $subject | Remove-Item
}

if ($DisableTestSigning) {
    bcdedit /set testsigning off
    Write-Host 'Test signing disabled. Reboot to apply; Secure Boot can then be re-enabled.'
}
