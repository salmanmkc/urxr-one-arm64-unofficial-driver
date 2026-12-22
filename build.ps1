#requires -Version 5
<#
  Builds UsbStreamDriver.sys (ARM64) and the usbstream_probe test tool (ARM64 + x64).

  Needs Visual Studio 2022 with the "MSVC ARM64 build tools" component. The WDK
  and SDK headers/libs come from NuGet and are downloaded into .\packages on
  first run, so no WDK install is required.

  Usage: .\build.ps1 [-DebugBuild] [-SkipProbe]
#>
param(
    [string]$Packages = (Join-Path $PSScriptRoot 'packages'),
    [switch]$DebugBuild,
    [switch]$SkipProbe
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$kitVer = '10.0.28000.0'
$pkgVer = '10.0.28000.3231'

function Get-Package([string]$id) {
    $dir = Join-Path $Packages $id
    if (-not (Test-Path (Join-Path $dir 'c'))) {
        New-Item -ItemType Directory -Force $Packages | Out-Null
        $zip = Join-Path $Packages "$id.$pkgVer.zip"
        Write-Host "Downloading $id $pkgVer..."
        Invoke-WebRequest "https://api.nuget.org/v3-flatcontainer/$id/$pkgVer/$id.$pkgVer.nupkg" -OutFile $zip
        Expand-Archive $zip $dir -Force
        Remove-Item $zip
    }
    Join-Path $dir 'c'
}

$wdk = Get-Package 'microsoft.windows.wdk.arm64'
$sdk = Get-Package 'microsoft.windows.sdk.cpp'

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
if (-not $vs) { throw 'Visual Studio not found.' }
$msvcVer = (Get-ChildItem "$vs\VC\Tools\MSVC" | Sort-Object Name | Select-Object -Last 1).Name
$msvc = "$vs\VC\Tools\MSVC\$msvcVer"
$onArm = $env:PROCESSOR_ARCHITECTURE -eq 'ARM64'
$hostDir = if ($onArm) { 'Hostarm64' } else { 'Hostx64' }
$cl   = "$msvc\bin\$hostDir\arm64\cl.exe"
$link = "$msvc\bin\$hostDir\arm64\link.exe"
if (-not (Test-Path $cl)) { throw "ARM64 compiler not found at $cl. Install the MSVC ARM64 build tools." }
# cross compilers load DLLs from the host-native bin dir
$env:PATH = "$msvc\bin\$hostDir\arm64;$msvc\bin\$hostDir\$(if ($onArm) {'arm64'} else {'x64'});$env:PATH"

$src = Join-Path $PSScriptRoot 'src'
$out = Join-Path $PSScriptRoot ('build\' + $(if ($DebugBuild) { 'Debug' } else { 'Release' }))
New-Item -ItemType Directory -Force $out | Out-Null

$includes = @(
    $src,
    "$wdk\Include\$kitVer\km",
    "$wdk\Include\$kitVer\km\crt",
    "$wdk\Include\$kitVer\shared",
    "$sdk\Include\$kitVer\shared",
    "$wdk\Include\wdf\kmdf\1.15",
    "$msvc\include"
) | ForEach-Object { "/I$_" }

$defines = @(
    '_ARM64_', 'ARM64', '_WIN64', '_USE_DECLSPECS_FOR_SAL=1', 'STD_CALL',
    'DEPRECATE_DDK_FUNCTIONS=1', 'MSC_NOOPT',
    '_WIN32_WINNT=0x0A00', 'WINVER=0x0A00', 'WINNT=1',
    'NTDDI_VERSION=0x0A000008',  # Windows 10 2004 (ExAllocatePool2)
    'KMDF_VERSION_MAJOR=1', 'KMDF_VERSION_MINOR=15',
    'POOL_NX_OPTIN=1'
)
if ($DebugBuild) { $defines += @('DBG=1') }
$defineArgs = $defines | ForEach-Object { "/D$_" }

$common = @('/nologo', '/c', '/kernel', '/X', '/Zi', '/W4', '/WX', '/GS', '/Gy', '/GF', '/GR-',
            '/Zp8', '/Zc:wchar_t-', '/Zc:forScope', '/Zc:inline', '/fp:precise',
            '/wd4748', '/wd4603', '/wd4627', '/wd4986', '/wd4987',
            '/FI', "$sdk\Include\$kitVer\shared\warning.h",
            "/Fd$out\vc.pdb")
$common += $(if ($DebugBuild) { @('/Od') } else { @('/O2', '/Oi') })

$objs = @()
foreach ($c in Get-ChildItem $src -Filter *.c) {
    $obj = Join-Path $out ($c.BaseName + '.obj')
    & $cl @common @defineArgs @includes "/Fo$obj" $c.FullName
    if ($LASTEXITCODE -ne 0) { throw "cl failed on $($c.Name)" }
    $objs += $obj
}

$kmLib  = "$wdk\Lib\$kitVer\km\ARM64"
$wdfLib = "$wdk\Lib\wdf\kmdf\ARM64\1.15"
# libcntpr provides __security_push_cookie and the interlocked helpers usbdex.lib needs
$libs = @("$wdfLib\wdfdriverentry.lib", "$wdfLib\wdfldr.lib",
          "$kmLib\ntoskrnl.lib", "$kmLib\hal.lib", "$kmLib\usbd.lib", "$kmLib\usbdex.lib",
          "$kmLib\bufferoverflowfastfailk.lib", "$kmLib\ntstrsafe.lib", "$kmLib\wmilib.lib",
          "$kmLib\libcntpr.lib")

$sys = Join-Path $out 'UsbStreamDriver.sys'
& $link /nologo /DRIVER /SUBSYSTEM:NATIVE,10.00 /ENTRY:FxDriverEntry /NODEFAULTLIB /MACHINE:ARM64 `
    /RELEASE /INCREMENTAL:NO /OPT:REF /OPT:ICF /DEBUG "/PDB:$out\UsbStreamDriver.pdb" `
    /MERGE:_TEXT=.text /MERGE:_PAGE=PAGE /SECTION:INIT,d /NXCOMPAT /DYNAMICBASE `
    /IGNORE:4198,4010,4037,4039,4065,4070,4078,4087,4089,4221 `
    "/OUT:$sys" @objs @libs
if ($LASTEXITCODE -ne 0) { throw 'link failed' }
Write-Host "Built $sys"

if ($SkipProbe) { return }

# The probe is a normal user-mode app, so build it with the regular VS environment.
$vcvars = "$vs\VC\Auxiliary\Build\vcvarsall.bat"
$probeSrc = Join-Path $PSScriptRoot 'tools\usbstream_probe.c'
$targets = if ($onArm) { @{ arm64 = 'arm64'; x64 = 'arm64_amd64' } } else { @{ arm64 = 'amd64_arm64'; x64 = 'amd64' } }
foreach ($arch in 'arm64', 'x64') {
    $exe = Join-Path $out "usbstream_probe_$arch.exe"
    $objDir = Join-Path $out "probe_$arch"
    New-Item -ItemType Directory -Force $objDir | Out-Null
    $obj = Join-Path $objDir 'usbstream_probe.obj'
    & $env:ComSpec /c "call `"$vcvars`" $($targets[$arch]) >nul 2>&1 && cl /nologo /W4 /WX /O2 /MT `"$probeSrc`" /Fo`"$obj`" /Fe`"$exe`" /link /nologo"
    if ($LASTEXITCODE -ne 0) { throw "probe build failed ($arch)" }
    Write-Host "Built $exe"
}
