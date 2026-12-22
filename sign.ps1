#requires -Version 7
<#
  Packages and test-signs the ARM64 driver. Run build.ps1 first.
  Creates a self-signed code-signing certificate as files under build\cert
  (no certificate store is modified), signs UsbStreamDriver.sys, generates the
  catalog and signs it. Output: build\package\
#>
param([string]$Packages = (Join-Path $PSScriptRoot 'packages'))
$ErrorActionPreference = 'Stop'

$kitVer  = '10.0.28000.0'
$inf2cat = Join-Path $Packages "microsoft.windows.wdk.arm64\c\bin\$kitVer\x86\Inf2Cat.exe"
$infverif= Join-Path $Packages "microsoft.windows.wdk.arm64\c\tools\$kitVer\ARM64\infverif.exe"
$arch    = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { 'arm64' } else { 'x64' }
$signtool= Join-Path $Packages "microsoft.windows.sdk.cpp\c\bin\$kitVer\$arch\signtool.exe"

$certDir = Join-Path $PSScriptRoot 'build\cert'
$pkg     = Join-Path $PSScriptRoot 'build\package'
$pfx     = Join-Path $certDir 'UsbStreamArm64Test.pfx'
$cer     = Join-Path $certDir 'UsbStreamArm64Test.cer'
New-Item -ItemType Directory -Force $certDir | Out-Null
if (Test-Path $pkg) { Remove-Item $pkg -Recurse -Force }
New-Item -ItemType Directory -Force $pkg | Out-Null

if (-not (Test-Path $pfx)) {
    $rsa = [System.Security.Cryptography.RSA]::Create(3072)
    $req = [System.Security.Cryptography.X509Certificates.CertificateRequest]::new(
        'CN=UsbStreamDriver ARM64 Community Test Signing',
        $rsa, [System.Security.Cryptography.HashAlgorithmName]::SHA256,
        [System.Security.Cryptography.RSASignaturePadding]::Pkcs1)
    $eku = [System.Security.Cryptography.OidCollection]::new()
    [void]$eku.Add([System.Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.3'))  # code signing
    $req.CertificateExtensions.Add(
        [System.Security.Cryptography.X509Certificates.X509EnhancedKeyUsageExtension]::new($eku, $false))
    $req.CertificateExtensions.Add(
        [System.Security.Cryptography.X509Certificates.X509KeyUsageExtension]::new(
            [System.Security.Cryptography.X509Certificates.X509KeyUsageFlags]::DigitalSignature, $true))
    $req.CertificateExtensions.Add(
        [System.Security.Cryptography.X509Certificates.X509BasicConstraintsExtension]::new($false, $false, 0, $true))
    $cert = $req.CreateSelfSigned([DateTimeOffset]::UtcNow.AddDays(-1), [DateTimeOffset]::UtcNow.AddYears(5))
    [IO.File]::WriteAllBytes($pfx, $cert.Export([System.Security.Cryptography.X509Certificates.X509ContentType]::Pfx))
    [IO.File]::WriteAllBytes($cer, $cert.Export([System.Security.Cryptography.X509Certificates.X509ContentType]::Cert))
    Write-Host "Created test certificate $cer"
}

Copy-Item (Join-Path $PSScriptRoot 'package\UsbStreamDriver.inf') $pkg
Copy-Item (Join-Path $PSScriptRoot 'build\Release\UsbStreamDriver.sys') $pkg

& $signtool sign /q /fd SHA256 /f $pfx (Join-Path $pkg 'UsbStreamDriver.sys')
if ($LASTEXITCODE) { throw 'signtool (sys) failed' }

& $infverif /w (Join-Path $pkg 'UsbStreamDriver.inf') | Out-Host
if ($LASTEXITCODE) { throw 'infverif failed' }

& $inf2cat /driver:$pkg /os:10_VB_ARM64,10_CO_ARM64,10_NI_ARM64,10_GE_ARM64 /uselocaltime | Out-Null
if ($LASTEXITCODE) { throw 'inf2cat failed' }
$cat = Join-Path $pkg 'UsbStreamDrivers.cat'
Rename-Item (Get-ChildItem $pkg -Filter *.cat).FullName 'UsbStreamDrivers.cat.tmp'
Rename-Item "$cat.tmp" 'UsbStreamDrivers.cat'

& $signtool sign /q /fd SHA256 /f $pfx $cat
if ($LASTEXITCODE) { throw 'signtool (cat) failed' }

Copy-Item $cer $pkg
Get-ChildItem $pkg | Format-Table Name, Length
