# UsbStreamDriver for ARM64 (URXR One)

An unofficial ARM64 build of the USB "stream" function driver used by
URXR Connect (companion mode for Unseen Reality URXR One glasses). The
vendor ships this driver for x64 only (`UsbStreamDriver.sys`, KMDF 1.15,
`NTamd64`). Windows on ARM can run x64 apps under emulation but can't load
x64 kernel drivers, so the vendor's driver never loads there. This repo is a
native ARM64 build of that driver. With it in place, the rest of the vendor's
x64 software at least has a chance to run under emulation, but that's untested.

> [!WARNING]
> **Experimental and untested on hardware.** It builds, passes `infverif`
> and signs with a test certificate. I don't have the glasses yet.
> Direct (plug-and-play display) mode does not need this driver at all.

If you have a URXR One and a Snapdragon X (or other Windows on ARM) machine,
running the probe below and posting the output in an issue would help a lot.
The probe only reads from the glasses; it never sends data or commands to
them. The risk is on the PC side: a driver bug can blue-screen Windows, and
installing needs test signing (see below).

## How it works

The vendor driver is a lightly modified version of Microsoft's **usbsamp**
KMDF sample. This port starts from the same sample (MS-PL, see
`LICENSE`) and reproduces the vendor's user-mode
interface, as found in the patched libusb sources the vendor ships:

| Item | Value |
|---|---|
| Device interface GUID | `{a3061700-2169-47f0-8b7f-a2699698d02f}` |
| Service name (libusb requires it to match exactly) | `UsbStreamDriver` |
| Hardware IDs | `USB\VID_2207&PID_0006&MI_02`, `USB\VID_371A&PID_0101&MI_02` |
| IOCTLs | usbsamp `GET_CONFIG_DESCRIPTOR` / `RESET_DEVICE` / `RESET_PIPE` |
| Pipes | `<interface path>\PIPExx` |
| Bulk-stream pipes | Each read/write buffer is followed by a 16-byte `UsbStreamRequest` trailer `{StreamId, ParallelRequestCount, LengthPerRequest, Reserved}`. The returned byte count covers the data only. |

The INF reuses the vendor's Class, ClassGuid, Provider and `DriverVer`
(13.27.38.855). Because of this, the vendor's `install.cmd` treats the driver
as already installed and skips its x64 package.

Differences from the vendor driver:
- Each read or write goes out as one USB transfer, and the queue handles
  requests in parallel, so libusb can keep several in flight. A buffer bigger
  than 4 MB (or the stream's per-transfer limit) is sent in chunks one after
  another rather than all at once. The vendor's libusb sends one buffer per
  transfer, so this shouldn't come up in practice.
- Selective suspend is off by default. To turn it on, set
  `HKLM\SYSTEM\CurrentControlSet\Services\UsbStreamDriver\Parameters\EnableSelectiveSuspend` to 1.
- If the USB controller can't open bulk streams, the device still starts.
  Stream pipes then fail with `ERROR_NOT_SUPPORTED` instead of failing the
  whole device.

## Layout

```
src\            driver sources (usbsamp-derived)
package\        INF
tools\          usbstream_probe.c, a small test tool
build.ps1       builds the driver and the probe; fetches WDK/SDK NuGet packages into packages\
sign.ps1        makes a test cert (as files), signs .sys, runs inf2cat, signs .cat -> build\package\
install.ps1     admin: test signing check, cert import, pnputil install
uninstall.ps1   admin: remove driver + cert, optional -DisableTestSigning
```

## Build

You need Visual Studio 2022 with the MSVC ARM64 build tools and PowerShell 7
for `sign.ps1`. No WDK install is needed: `build.ps1` downloads
`microsoft.windows.wdk.arm64` and `microsoft.windows.sdk.cpp` (10.0.28000.3231)
from NuGet on first run. It builds on ARM64 or x64 hosts.

```powershell
.\build.ps1          # -> build\Release\UsbStreamDriver.sys (ARM64) + usbstream_probe_{arm64,x64}.exe
pwsh .\sign.ps1      # -> build\package\{inf,sys,cat,cer}
```

`sign.ps1` creates a new self-signed certificate on each machine under
`build\cert\`. Keep the `.pfx` to yourself: anyone who has it can sign drivers
your PC will trust once the `.cer` is imported.

## Install (when the glasses arrive)

> [!CAUTION]
> This needs test signing, which on most PCs means **turning Secure Boot
> off** in the UEFI setup. Possible side effects:
> - A BitLocker recovery prompt. Step 1 suspends BitLocker to avoid it; make
>   sure you have your recovery key anyway.
> - Some games' anti-cheat and some DRM may refuse to run.
> - A "Test Mode" watermark on the desktop.

1. Suspend BitLocker first, because turning Secure Boot off can trigger a
   recovery prompt by itself. In an elevated PowerShell:
   `Suspend-BitLocker -MountPoint C: -RebootCount 3`. Then turn Secure Boot
   off in the UEFI setup.
2. In an elevated PowerShell, run `.\install.ps1 -EnableTestSigning`, then reboot.
3. Run `.\install.ps1` again to import the certificate and install the driver.
4. Plug in the glasses. Device Manager should show *UsbStreamDriver Device* →
   *UsbStreamDriver Driver for Device (ARM64 community port)*.
5. Run `build\Release\usbstream_probe_arm64.exe`, then
   `build\Release\usbstream_probe_x64.exe --read`.
6. Install URXR Connect normally (it is x64 and runs under Prism).

To revert, run `.\uninstall.ps1 -DisableTestSigning`, reboot, and turn
Secure Boot back on.

## Test plan

| Check | Expected | If it fails |
|---|---|---|
| Device Manager binding | No yellow bang; service `UsbStreamDriver` | Code 52: the signature isn't trusted (test signing off or cert missing). Code 10: send the `setupapi.dev.log` tail. |
| Probe: descriptor dump | Config, interface, endpoints and SS companions; no "!!" lines | A non-standard descriptor would also break the vendor libusb |
| Probe: `MaxStreams` | Shows whether streams are actually used | |
| Probe `--read` on a stream pipe | Data or "no data within 2 s" | `ERROR_NOT_SUPPORTED` (50) means the Qualcomm xHCI didn't open streams. That's the main risk. |
| Same with the x64 probe | Same as ARM64 | Would point to an emulation issue |
| URXR Connect | Detects the glasses, 6DoF/3DoF works | Collect the service logs |

## Open questions

- Do the glasses use bulk streams, and does the Snapdragon X USB controller
  support them?
- Do the URXR Connect app, its online payload and any WSL component run on
  ARM64? The x64 user-mode parts should run under Prism, but WSL1 can't run
  x64 Linux binaries on ARM.
- Does the vendor installer refuse to run on ARM64? I found no explicit check
  in its strings.

Don't apply firmware updates to the glasses while using this driver.

Unofficial. Not affiliated with or supported by Unseen Reality, IrisView or
GravityXR.

Licensed under MS-PL (see `LICENSE`), same as the usbsamp sample it is based on.
