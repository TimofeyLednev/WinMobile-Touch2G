# Tutorial: Windows Mobile 5.0 on iPod touch 2G

This guide walks through building the OpeniBoot target, preparing the Windows Mobile image, and booting it from RAM on the second-generation iPod touch (N72AP, S5L8720).

## Build OpeniBoot

Use GNU Make and the Arm GNU Toolchain. The patch was built with GCC 10.3.

```sh
git clone https://github.com/tuckerwales/openiBoot.git openiboot
git -C openiboot switch --detach a0e0ae81312fe181cfb1bdb445e46b78e5924b4d
git -C openiboot apply --check ../patches/openiboot-n72ap-ce.patch
git -C openiboot apply ../patches/openiboot-n72ap-ce.patch
make -C openiboot iPodTouch2GCE
arm-none-eabi-objcopy -O binary \
    openiboot/build/iPodTouch2GCE/ipt_2g_openiboot_ce.elf \
    openiboot/build/iPodTouch2GCE/ipt_2g_openiboot_ce.bin
```

For a Windows build, add the Arm toolchain and Git for Windows `usr\bin`
directories to `PATH`. If GNU Make is installed as `mingw32-make`, use
`mingw32-make -C openiboot SHELL=sh iPodTouch2GCE`.

## Load OpeniBoot onto the iPod Touch

In this OpeniBoot boot method, I exploit the 24Kpwn vulnerability, but there may be other methods:
1. Restart your iPod Touch in iTunes recovery mode. To do this, completely turn off the device, then hold down the Home button and connect the iPod Touch to the computer. Keep holding the button until the prompt appears asking you to connect the device to iTunes.
2. To launch OpeniBoot, you can use these things:
If you're on Windows 11 (the worst OS, which broke all USB connections for older devices), you can use irecovery.exe from [primepwn](https://github.com/LukeZGD/primepwn)
and then enter the following commands:
```sh
irecovery.exe -f (your img3)
irecovery.exe -c "go"
``

If you're on an older Windows system or just Unix, you can also use irecovery or loadibec
```sh
loadibec (your img3)
```

After this, openiboot should be running successfully, and you can proceed to the next steps.

## Build the Windows Mobile image

Build on Windows with Python 3.10 or newer and a Windows CE 5.0 Platform Builder
kit. The scripts use the ARMV4I Retail `CEBASE` Sysgen output. In Platform Builder
select the RAM filesystem, RAM-based registry, and Standard Shell before
Sysgen (`SYSGEN_FSRAMROM=1`, `SYSGEN_FSREGRAM=1`, `SYSGEN_STANDARDSHELL=1`).

Supply your own ARM `PPC_USA.bin` from the **US English Pocket PC** image in the
Windows Mobile 5.0 SDK for Pocket PC. This build expects the 21,095,327-byte
Device Emulator image with SHA-256
`7e5476179912538d9ce1bd4e03fadb966e4e4e3f5cf7213e98c69b487376d840`.
Extract the ordinary ROM files and registry `.rgu` fragments, and reconstruct the
ROM modules as ARM PE files, with a Windows CE ROM extraction tool.

Place the `PPC_USA.bin` and extracted files under `inputs`. Use the
`iPod.mtprops` and a plist export containing `multi-touch-calibration` from
your N72AP as the two touch inputs.

```text
inputs/
  PPC_USA.bin
  Windows/
    coredll.dll
    shell32.exe
    wince.nls
    ...
  iPod.mtprops
  touch-calibration.plist
```

From the repository root in PowerShell, set `$kit` to your Platform Builder
`WINCE500` directory.

```powershell
$kit = 'C:\WINCE500'
$donor = '.\inputs\Windows'
$assets = '.\ce5-n72ap\build\touch-assets'
$board = '.\ce5-n72ap\build\rom-wm5-base-portrait'
$rom = '.\ce5-n72ap\build\rom-wm5-expanded-portrait'

python -m pip install pefile Pillow
python .\ce5-n72ap\touch\extract-assets.py --mtprops .\inputs\iPod.mtprops --ioreg .\inputs\touch-calibration.plist
.\ce5-n72ap\build-kernel.ps1 -WinceRoot $kit
.\ce5-n72ap\prepare-rom-desktop.ps1 -WinceRoot $kit -Portrait -DisplayDpi 96 `
    -TouchFirmware "$assets\z2-n72.bin" -TouchCalibration "$assets\z2-n72-cal.bin" `
    -NlsFile "$donor\wince.nls" -OutputDirectory $board
python .\ce5-n72ap\prepare-rom-wm5.py --expanded --board $board --wince-root $kit `
    --donor-bin .\inputs\PPC_USA.bin --donor-files $donor --donor-registry $donor
python .\ce5-n72ap\make_nk_bin.py --verify "$rom\NK-wm5.bin"
```

The B000FF `NK-wm5.bin` contains checksummed records. The flat `NK-wm5.nb0`
contains the same image laid out in RAM, with an ARM branch at its start.
To build landscape, omit `-Portrait` and remove the `-portrait` suffix from
the two output paths.

## Open the USB console

On Windows 11, use a WinUSB driver binding for the OpeniBoot USB device
(`VID_0525&PID_1280`). Build and run the client from an x64 Developer PowerShell
for Visual Studio, with the repository root as the working directory.

```powershell
cl /nologo /std:c++17 /EHsc /W4 /O2 /MT tools\winusb\oibc_winusb.cpp /link Setupapi.lib Winusb.lib Uuid.lib
.\oibc_winusb.exe
```

On macOS and Linux, build the `oibc` target with libusb 1.0 and GNU Readline
installed. Run it from this repository root so the same ROM paths work.
[OiBC source](https://github.com/iDroid-Project/OiBC)

```sh
git clone https://github.com/iDroid-Project/OiBC.git ../OiBC
make -C ../OiBC oibc
../OiBC/oibc
```

## RAM-boot Windows Mobile

Get the decimal byte count of `NK-wm5.nb0`. The N72AP upload window begins at
`0x09000000` and holds up to 16 MiB.

```powershell
(Get-Item "$rom\NK-wm5.nb0").Length
```

On macOS or Linux, run `wc -c < ce5-n72ap/build/rom-wm5-expanded-portrait/NK-wm5.nb0`.

In the running OpeniBoot console, run `touchpower` and wait for
`N72AP touch supply ready (1.8 V).`

```text
touchpower
!ce5-n72ap/build/rom-wm5-expanded-portrait/NK-wm5.nb0@0x09000000
echo upload_done
```

Wait for `ACM: Received file`. Its end address should equal `0x09000000`
plus the byte count. Then read back the image, replacing `BYTES` with the
decimal byte count.

```text
~nk-readback.nb0@0x09000000:BYTES
```

Compare the upload and readback on the host. In PowerShell, check that the
two SHA-256 hashes match.

```powershell
Get-FileHash "$rom\NK-wm5.nb0", .\nk-readback.nb0
```

On macOS or Linux, `cmp ce5-n72ap/build/rom-wm5-expanded-portrait/NK-wm5.nb0 nk-readback.nb0`
returns zero for a byte-for-byte match. Once the files match, start the
kernel from the OpeniBoot console.

```text
go 0x09000000
```

The kernel takes over the LCD and starts the Pocket PC Today screen. Registry
and filesystem changes live in RAM for the current boot. App compatibility
varies, particularly for apps that depend on the Windows Mobile EDB store.