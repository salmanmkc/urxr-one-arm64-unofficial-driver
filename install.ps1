#requires -RunAsAdministrator
<#
.SYNOPSIS
  Installs the unofficial ARM64 UsbStreamDriver (URXR One companion-mode USB driver).

.DESCRIPTION
  1. Verifies this is ARM64 Windows and test signing is enabled.
  2. Imports the test certificate into LocalMachine\Root and LocalMachine\TrustedPublisher.
  3. Stages and installs the driver with pnputil.

  Test signing is NOT enabled automatically unless -EnableTestSigning is passed.
  Enabling it needs Secure Boot off, a reboot, and may trigger BitLocker recovery.
#>
param(
    [string]$PackageDir = (Join-Path $PSScriptRoot 'build\package'),
    [switch]$EnableTestSigning
)
$ErrorActionPreference = 'Stop'

if ($env:PROCESSOR_ARCHITECTURE -ne 'ARM64') { throw 'This package is for ARM64 Windows only.' }

$inf = Join-Path $PackageDir 'UsbStreamDriver.inf'
$cer = Join-Path $PackageDir 'UsbStreamArm64Test.cer'
foreach ($f in $inf, $cer, (Join-Path $PackageDir 'UsbStreamDriver.sys'), (Join-Path $PackageDir 'UsbStreamDrivers.cat')) {
    if (-not (Test-Path $f)) { throw "Missing $f - run build.ps1 and sign.ps1 first." }
}

$testSigning = (bcdedit /enum '{current}') -match 'testsigning\s+Yes'
if (-not $testSigning) {
    $secureBoot = $false
    try { $secureBoot = Confirm-SecureBootUEFI } catch { }
    if (-not $EnableTestSigning) {
        Write-Warning 'Test signing is OFF. The driver will not load until it is enabled.'
        if ($secureBoot) { Write-Warning 'Secure Boot is ON - turn it off in UEFI setup first.' }
        Write-Host 'Re-run with -EnableTestSigning (then reboot), or run: bcdedit /set testsigning on'
        exit 1
    }
    if ($secureBoot) { throw 'Secure Boot is ON. Disable it in UEFI setup, then re-run.' }

    $bl = Get-BitLockerVolume -MountPoint $env:SystemDrive -ErrorAction SilentlyContinue
    if ($bl -and $bl.ProtectionStatus -eq 'On') {
        Write-Warning 'BitLocker is on. Suspending protectors for one reboot to avoid a recovery prompt.'
        Suspend-BitLocker -MountPoint $env:SystemDrive -RebootCount 1 | Out-Null
    }
    bcdedit /set testsigning on
    if ($LASTEXITCODE) { throw 'bcdedit failed' }
    Write-Host 'Test signing enabled. Reboot, then run this script again to install the driver.'
    exit 0
}

Write-Host 'Importing test certificate...'
Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null

Write-Host 'Installing driver...'
pnputil /add-driver $inf /install
# 0 = success, 3010 = reboot required, 259 = staged but no matching device present
if ($LASTEXITCODE -notin 0, 259, 3010) { throw "pnputil failed ($LASTEXITCODE)" }

Write-Host ''
Write-Host 'Done. Plug in the URXR One, then run build\Release\usbstream_probe_arm64.exe to check the binding.'
