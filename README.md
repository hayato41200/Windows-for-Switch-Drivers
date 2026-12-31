# Windows for Switch — Drivers

English | [日本語](README-ja.md)

**Project site: <https://hayato41200.github.io/Windows-for-Switch/>** ([installation guide](https://hayato41200.github.io/Windows-for-Switch/install), [compatibility](https://hayato41200.github.io/Windows-for-Switch/compatibility), [troubleshooting](https://hayato41200.github.io/Windows-for-Switch/faq))

Drivers, a control center (SwitchCenter) and a PC tool that prepares the SD (SwitchPatcher) for Windows on ARM (ARM64) on the Nintendo Switch (Tegra210 / Erista).

The UEFI and DSDT live in [Windows-for-Switch](https://github.com/hayato41200/Windows-for-Switch). The drivers here use the devices that its UEFI (R367 or later) adds to the DSDT. The current UEFI is R457H, started from hekate; it is attached to this repository's releases as `bl33-R457H.bin`.

## Drivers

| Driver | Device | UEFI needed | What it does |
|---|---|---|---|
| `tegra210gpio` | ACPI\SWOA0101 | R367 | GPIO controller (GpioClx) |
| `tegra210i2c` | ACPI\SWOA0201 | R370 | I2C controller (SpbCx). I2C1 / I2C3 / I2C5 |
| `switchbattery` | ACPI\SWOA0301 | R371 (USB-C: R378, TV: R440H, unpowered adapters: R444H) | Battery (battc); switches VBUS and charging when a USB-C device is plugged in or removed. Since 1.0.0.7 it enters DP Alt Mode when a DP Alt hub is plugged in and tells switchdisplay; since 1.0.0.8 also with unpowered adapters (the Switch powers VBUS). 1.0.0.10 logs battery current, power and remaining capacity every 10 s. 1.0.0.14 restores the charging limit when it drops while a charger is plugged in, takes the level from the voltage while the gauge is not set up, and can be removed while it runs (needs control center 0.19.1 or later to replace an older version) (for power measurements). Since 1.0.0.15 the logged current and remaining capacity follow the gain of the meter chip |
| `switchfan` | ACPI\SWOA0401 | R372 (brightness: R376) | Fan control by temperature, screen brightness, backlight off when the screen turns off. Since 1.0.0.3 the fan can be set by hand in the control center (back to automatic at every restart; 100 % at 68 °C or more even in manual) |
| `switchtouch` | ACPI\SWOA0501 | R373 | Touch screen (VHF HID multi-touch). 1.0.0.9: a scroll no longer ends in an unwanted tap |
| `switchpwrbtn` | ACPI\SWOA0601 | R374 | Power button (VHF HID). Since 1.0.2.0 a Windows restart returns to hekate (reboot-to-payload, Erista) and shut down powers the console off (MAX77620). Since 1.0.4.0 it keeps Windows fast startup off so Shut down is not a hybrid hibernate (`FastStartup` = 1 under `switchpwrbtn\Parameters` leaves it alone). Details: `drivers/SwitchPowerButton` ([English](drivers/SwitchPowerButton/README.md), [日本語](drivers/SwitchPowerButton/README-ja.md)) |
| `switchcpu` | ACPI\SWOA0701 | R375 | CPU clock profiles (614–1766 MHz), thermal limits. Since 1.0.0.4 the CPU drops to 614.4 MHz while the screen is off (`ScreenOffLowPower` = 0 under `switchcpu\Parameters` turns this off). Since 1.0.0.7 the automatic mode lowers its highest clock when the battery runs down although a charger is connected (`PowerGuard` = 0 turns this off) |
| `switchrtc` | ACPI\SWOA0801 | R377 | Clock (reads the MAX77620 RTC, remembers the offset and sets the time) |
| `switchbt` | ACPI\SWOA0B01 | R390 | Bluetooth (the BCM4356A3 on UART-D, connected to the inbox BthMini). 3 Mbps. Bring your own firmware patch `BCM4356A3.hcd` (not distributed). The range is very short for now (under investigation) |
| `switchwlan` | `ACPI\SWOA0D01` | R405 | Wi-Fi. WPA2-Personal, DHCP, internet access, reconnects after a restart. Wi-Fi 5 (802.11ac). About 55 Mbit/s down, 39 Mbit/s up on fast.com. Uses the console's own MAC address. Bring your own firmware `brcmfmac4356(A3)-pcie.bin/.txt` (tested with 7.35.252.108) |
| `switchaudio` | ACPI\SWOA0C01 | R403 (R402: speaker only; R445H or later on the hekate chain) | Audio playback to the speakers and headphones (PortCls WaveRT, 48 kHz, 16-bit, stereo). Switches automatically when headphones are plugged in or removed. Windows sees one output, "Speakers", with one volume. No microphone. 1.1.x: a second output for the TV over USB-C, "Digital Output", listed only while the TV is connected (Tegra HDA, 48 kHz 16-bit stereo; needs `switchdisplay` 1.6) |
| `switchsensor` | ACPI\SWOA0901 | R379 | Tilt sensor (automatic screen rotation). The light sensor was not found on this unit and is not used |
| `switchdisplay` | ACPI\SWOA0E01 | R408 | Built-in panel (WDDM display-only driver, replaces Basic Display). Rotation (Settings and SwitchCenter auto-rotate). Puts the panel to sleep and stops the display controller when the screen turns off. Replaced at the next boot (`kits/Switch-Display`). 1.4.x: TV output over USB-C. 1.5.0: 1920x1080 when the TV takes it. 1.6.x: sound to the TV (with `switchaudio` 1.1). 1.7.0: the TV is a second display (Extend, Duplicate or TV only, in Settings > Display). 1.8.0: presents through the GPU copy engine (`GpuPresent`) and double buffering with flips at vblank (`DoubleBuffer`), both off by default and turned on in the control center. 1.10.1: both double-buffer surfaces are GPU-writable. 1.13.43: "GPU mode", which draws the whole desktop on the GPU (off by default; see "GPU mode" below) |
| `switchgpu` | ACPI\SWOA0F01 | R447H | GPU (GM20B, Maxwell). Experimental, off by default. Turn on "Draw the screen with the GPU" under Display in the control center and restart: screen presents then go through the GPU. The GPU powers off after 10 s idle and back on when needed. Bring your own GPU firmware (linux-firmware `nvidia/gm20b`, not distributed). Since 0.23.13 the GPU mode desktop and ARM64 Vulkan programs run on the GPU too (see "GPU mode" below). Replaced at the next boot |
| `switchjoy` | ACPI\NVDA0100 | R367 | The Joy-Cons on the rails as one XInput controller, with vibration. Its service `switchjoysvc` pairs a Joy-Con with Bluetooth when it is put on the rail, so that it stays part of the same controller when it is taken off. No gyro yet (`kits/Switch-Joy`) |
| `swoadiag` | — (only while loaded) | — | Diagnostic: reads the USB (XUSB) registers |
| `nvtsdhc` | ACPI\NVDA0101 | — (the SD loader adds the device) | SD host (sdport) for booting Windows 11 from SD. SwitchPatcher puts it on the SD (`kits/Switch-Sd`). If boot fails it shows a diagnostic code on a blue screen (see "Blue screen stop codes" below) |

## TV output (USB-C DisplayPort Alt Mode)

- **Needs:** a USB-C hub with DP Alt or a USB-C to HDMI adapter, with or without its own power; UEFI R444H or later; `switchbattery` 1.0.0.8 or later; `switchdisplay` 1.7.0 or later; for sound on the TV also `switchaudio` 1.1.3 or later.
- **What it does:** the TV is a second display, at 1920x1080 when the TV's EDID lists it, else 1280x720. In Settings > Display pick Extend, Duplicate (the built-in screen on the TV: landscape fills it, portrait is shrunk and centred) or show only on the TV. Connected at boot, the TV shows the UEFI screen already; plugging the hub in after Windows has started works too, and unplugging removes the second display. Sound: pick "Digital Output" in the sound output list (it appears while the TV is connected); 48 kHz, stereo.
- **Planned:** a check with the official Nintendo dock; modes above 1920x1080 (the current link, two lanes at 2.7 Gbps, cannot carry 4K).
- **Turning it off:** DWORD `DpAlt` = 0 under `HKLM\SYSTEM\CurrentControlSet\Services\switchbattery\Parameters` (no DP Alt Mode), `TvHotplug` = 0 or `TvMirror` = 0 under `switchdisplay\Parameters`; one display that always mirrors to the TV, as before 1.7.0: `TvExtend` = 0 (`ExtendOff.cmd` in `kits/Switch-Display`); TV sound only: `TvAudio` = 0 under `switchdisplay\Parameters`, or `TvAudioOff` = 1 under `switchaudio\Parameters`.

## GPU mode (experimental, off by default)

Since drivers-2026.12.21 the whole desktop can be drawn on the Switch's GPU (GM20B) instead of the CPU.

**How to use it:**
1. Get the GPU firmware (`nvidia/gm20b`) from your own Switchroot Linux and add it (see "Firmware" below).
2. On the control center's Display page, turn on "Draw the screen with the GPU" and "GPU mode (experimental)".
3. Restart Windows.

If Windows cannot start in GPU mode, the next start goes back to the usual drawing by itself.

**What the GPU draws:**

| | Drawn on |
|---|---|
| The desktop (built-in panel and TV) and File Explorer | GPU |
| Vulkan programs (up to 1.3; Arm64, x64 and 32-bit x86) | GPU, checked with test programs only |
| Direct3D 11 programs (feature level 11_0; Arm64, x64 and 32-bit x86), since drivers-2026.12.29 | GPU |
| Steam's own windows and browsers such as Edge | CPU, as before |
| OpenGL programs (up to 4.5; Arm64, x64 and 32-bit x86) | GPU |
| Direct3D 9 and 10 programs (Arm64, x64 and 32-bit x86) | GPU, checked with test programs only |
| Direct3D 12, and Direct3D 8 and older | CPU or not at all; not supported on the GPU |

Please report programs that do not work, with the program's name, its kind (Arm64, x64 or 32-bit), what happens and the driver version. Known problem: old OpenGL programs that draw thousands of single polygons one by one are slow. Games tried so far: Among Us (x64, about 21 fps in practice mode), Human: Fall Flat (32-bit, about 18 fps on the title screen with lowered graphics), osu! (menus and song selection), SHRED A BILLION (drawn correctly, about 3 fps, not playable). The console has 4 GB of memory, so games can take very long to load. Games with anti-cheat may not run.

**How it works:** `switchdisplay` runs as one WDDM driver for both display and rendering. The Direct3D 11 calls of DWM and of programs go through `swrumd` -> DXVK -> NVK (Mesa), and `switchgpu` runs them on the GM20B. All the parts are in `switchdisplay`; no separate zip is needed.

**Known problems:**
- A blue screen or a frozen screen is possible, so save your work first. Now and then a start stops with CRITICAL_PROCESS_DIED; the cause is not known yet. Since `switchdisplay` 1.13.65 the text at the bottom of the blue screen names the program that ended, so a photo of it helps. No crash dump is written; if it stays at 0 %, hold the power button.
- "Duplicate" (the same picture on the panel and the TV) may not work. Use Extend or the TV only.
- Up to UEFI R448H a restart with the TV adapter plugged in can hang in the UEFI (fixed in R449H). When R449H starts with a TV connected, USB keyboards and drives do not work in the UEFI screens (they do in Windows).
- Task Manager does not show the GPU usage (the driver is WDDM 1.3). The control center does.

**Planned:** a faster and more stable GPU mode, and TV-only output in the official dock.

## Joy-Con and the quick menu

Since drivers-2026.12.21.1 the Joy-Cons work as a controller. This needs `switchjoy` 0.6.0 or later and control center 0.19.0 or later.

### Joy-Con

- On the rails, the two Joy-Cons are one XInput controller, with vibration.
- A Joy-Con is paired with Bluetooth when you put it on the rail. Taken off, it stays part of the same controller, wirelessly. Bluetooth drops for about 10 seconds during pairing.
- A wireless Joy-Con turns off when it is not used for 5 minutes. Press a button to connect it again.
- Short notices at the top of the screen show when a Joy-Con connects or is paired.

### Quick menu

**Hold HOME** on the controller to open it over the running program. The menu of the control center's notification-area icon opens it too.

| Kind | Items |
|---|---|
| Readings | CPU usage and clock, temperature, memory, GPU usage, fan speed |
| Sliders | volume, brightness |
| Settings | CPU clock, fan, Wi-Fi, Bluetooth, auto brightness, auto rotate, TV display, mouse mode |
| Actions | touch keyboard, desktop, control center, sleep, restart, shut down |

- Select with the D-pad; the bottom of the menu shows the buttons for OK and back. HOME closes it.
- Choose the items, and whether holding HOME opens the menu, on the control center's Quick menu page.
- While it is open, the Joy-Con input does not reach the program behind it.

### Mouse mode

Turn on "Mouse mode" in the quick menu to use the controller as a mouse.

| Control | Action |
|---|---|
| Left stick | moves the pointer |
| Right stick (up, down) | scrolls |
| A | left click |
| B | right click |

The pointer and scroll speeds have 5 steps each, on the control center's Controllers page. To type, open "Touch keyboard" in the quick menu.

### Good to know

- The quick menu does not pause the game behind it, and controllers other than the Joy-Cons still reach that game.
- Mouse mode cannot click in programs that run as administrator.
- Windows also shows a wireless Joy-Con as its own "Wireless Gamepad", so games that do not use XInput may see double input.
- To use a Joy-Con on the original Switch OS again, put it on the rail there.
- No gyro.
- Not tested yet: the left Joy-Con wirelessly, and switching Wi-Fi, Bluetooth and the TV display from the quick menu.

## Tested OS

- Windows 11 Arm64 23H2 (build 22631)
- Windows 11 Arm64 22H2 (build 22621)

Bring your own Windows image and license. This repository does not contain Windows.

## Installing

### With SwitchPatcher (recommended)

Put the Switch's SD in a PC and use SwitchPatcher (see "SwitchPatcher" below). It puts the drivers, test signing, the control center, the hekate boot entry with the UEFI, and your firmware on the SD in one go, and it can also write a Windows image to a new SD.

### By hand

1. Download the latest `SwitchDrivers-<version>.zip` and `SwitchCenter-<version>-arm64.zip` from [Releases](https://github.com/hayato41200/Windows-for-Switch-Drivers/releases).
2. **Test signing (first time only):**
   - Enable test signing as described in `Switch-Stage0`.
   - Add the included `SwitchWOA-Test.cer` to the Switch's "Trusted Root Certification Authorities" and "Trusted Publishers".
3. **Install the drivers:** extract the ZIP and use the script in each `Switch-*` folder, in this order. Each folder's README has the steps (the kit READMEs are in Japanese).
   1. GPIO (Stage1)
   2. I2C (Stage3)
   3. Battery
   4. Fan
   5. Touch
   6. Power button (includes restart to hekate and power-off at shut down; `Install.cmd`)
   7. CPU
   8. RTC
   9. Sensor
   10. Bluetooth (UEFI R390 or later; see the kit README for the firmware patch)
   11. Audio (UEFI R403 or later; R445H or later on the hekate chain)
   12. Wi-Fi (UEFI R405 or later; add the firmware)
   13. Display (UEFI R408 or later; replaced at the next boot)
   14. GPU (optional, experimental; UEFI R447H or later; add the firmware)
   15. Joy-Con (`Install.cmd` in `Switch-Joy`)
4. **Control center:** extract `SwitchCenter-<version>-arm64.zip` and run `SwitchCenter.exe`.

### Firmware

No firmware is distributed. Take it from your own Switchroot Linux install and add it with SwitchPatcher (Firmware folder) or the control center (Drivers page).

| File (Switchroot location) | Used by |
|---|---|
| `tegra21x_xusb_firmware` (`/lib/firmware`) | UEFI (USB) |
| `brcmfmac4356A3-pcie.bin/.txt` (`/lib/firmware/brcm`) | Wi-Fi |
| `BCM4356A3.hcd` (`/lib/firmware/brcm`) | Bluetooth |
| the `nvidia/gm20b` set (linux-firmware) | GPU |

## Control center (SwitchCenter)

The app on the Switch (.NET 8, WinForms, ARM64). Since 0.11.0 it has a light look like the Windows 11 Settings app, with big page buttons along the bottom (on the left in landscape), and switches between Japanese and English.

- **Overview:** the main readings, with graphs (1 minute to 1 hour)
- **Performance:** CPU profile, automatic or manual fan
- **Display:** brightness, auto-rotation, GPU (experimental) and GPU mode (experimental) on/off
- **Controllers:** Joy-Con state and battery, automatic pairing, notices, mouse mode speed
- **Quick menu:** settings of the menu that holding HOME opens (its contents and so on; see "Joy-Con and the quick menu" above)
- **Power:** battery and USB-C state, power settings
- **Drivers:** installed drivers, over-the-air updates of the drivers, the control center and the UEFI, firmware import
- **Logs:** the current state, blue screens of the last 30 days, and "Report a problem" (one ZIP for an Issue, without addresses and names; nothing is sent)

## SwitchPatcher (PC tool for the SD)

Put the Switch's SD in a PC, and SwitchPatcher installs the drivers, test mode and the control center into the Windows on the SD. It can also rewrite an ARM64 Windows image to the SD, and add the hekate boot entry with the UEFI (`bl33.bin`) and your own firmware.

- **Get it:** `SwitchPatcher-<version>-x64.zip` in the releases
- **How to use:** `kits/Switch-Patcher/README-ja.md` (Japanese)
- **Design:** `docs/Design-SwitchPatcher-ja.md` (Japanese)
- **Status:** since 0.7.0 a 6-step wizard (Before you start, SD card, What to do, What to add, hekate, Check and start). On a real SD and Switch, 0.6.1 made a new Windows 11 23H2 SD that boots. Since 0.7.2 it always opens on "Before you start". Writing an SD with 0.7.2 is not tested yet.

## Blue screen stop codes

Some drivers here raise a blue screen themselves, to leave the cause on the screen: when boot fails there is no log and no dump. A photo of the "Stop code:" line tells where it stopped.

### `0xD???????` (`nvtsdhc`, booting from SD)

Shown on a Windows 11 SD when the SD still cannot be read 2.5 seconds after the driver loaded. The code has the form `0xD S F CC EE K`, one meaning per digit.

| Part | Meaning |
|---|---|
| `D` | Marker (always D) |
| `S` | Stage. 0: the SD slot was never initialized. 1: no command was sent to the SD. 2: no command succeeded |
| `F` | Flags, added together. 1: card present, 2: card stable (both from the controller state at initialization). 4: an interrupt arrived. 8: the controller reset failed |
| `CC` | Last command sent (hex) |
| `EE` | Last command that failed (hex; `FF` = no error) |
| `K` | Kind of the last error. 0: none, 1: no command response, 2: command CRC, 3: command end bit or index, 4: no data, 5: data CRC, 6: data end bit, 7: other, 8: the request could not be sent |

Once commands go through (stage 3 and later), the card is only slow to get ready, and this blue screen is not raised.

Common cases:

- **`0xD0000FF0` (stage 0, nothing recorded):** the driver loaded, but Windows does not see the SD host device. The SD host device is added at every boot by `EFI\Boot\bootaa64.efi` on the ESP (`SDLOADAA64-NOCID.EFI`, put there by SwitchPatcher). Check:
  - that `EFI\Boot\bootaa64.efi` on the ESP is `SDLOADAA64-NOCID.EFI`. Reinstalling with SwitchPatcher is the sure way.
  - that the UEFI does not start `bootmgfw.efi` directly. Without the loader the SD host device is not added.
  - that you use the UEFI from [Windows-for-Switch](https://github.com/hayato41200/Windows-for-Switch). Other UEFIs have not been tested.
- **Stages 1 and 2 (`0xD1…`, `0xD2…`):** the device is visible, and the exchange with the SD stops. `K` is the kind of error, `EE` the command. Please report codes like this in an Issue, with the photo.

There is no setting to turn this blue screen off. When the code appears the SD cannot be read, so without it Windows would stop anyway because it cannot find the boot drive (`INACCESSIBLE_BOOT_DEVICE`).

### `0xDEADDEAD` (`switchaudio`)

An internal error in the audio driver (a function that must not be called was called). It should not happen. If it does, please report it in an Issue with the driver version.

### Others

- `WHEA_UNCORRECTABLE_ERROR`: happened with `nvtsdhc` 0.2.2 to 0.2.5. Replace it with a newer version.
- Other named codes (`INACCESSIBLE_BOOT_DEVICE` and so on) come from Windows itself. Please report them with your UEFI version, the driver versions and what you changed last.

## Building (PC)

You need:
- LLVM (clang-cl, lld-link)
- WDK headers and libraries (10.0.19041 and 10.0.26100)
- .NET SDK (able to target .NET 8)
- The test-signing certificate ("CN=SwitchWOA Test Driver Signing") in the certificate store. The private key is not in the repository.

```powershell
.\release\Make-Release.ps1 -Version 2026.10.26
```

This makes the four release files in `out\<version>\`:
- `SwitchDrivers-<version>.zip`
- `SwitchCenter-<version>-arm64.zip`
- `SwitchPatcher-<version>-x64.zip`
- `manifest.json`

Create a GitHub release (tag `drivers-<version>`) and attach the four files.

There are no beta releases (pre-releases) since 2026-11-20. There is one kind of release, and the control center and SwitchPatcher always use the newest one. So the release notes (`release/notes/<version>.md`) say what was tested on hardware and what was not, and only things tested on hardware go into a release.

With the GitHub CLI (logged in with `gh auth login`), `-Publish` also creates the release and uploads the files. To publish files made earlier, use `-PublishOnly`.

## OTA (updates from the control center)

Design: `docs/Design-DriverRepo-OTA-ja.md` (Japanese). The control center reads `manifest.json` of the latest release in this repository and compares it with the installed drivers and versions. Before installing an update it checks three things:
- it was downloaded over HTTPS
- the SHA-256 matches
- it is signed with the test-signing certificate

Installing asks for administrator approval first. The control center, restarted as administrator, downloads the same release from GitHub again by itself, checks the three things, and installs it with `pnputil`.

How to use: in the control center's "Drivers" tab, "Check for updates" → look at the blue rows (updates available) → "Update". Available from control center v0.5.0.

GPIO and I2C (the other drivers sit on them), the battery driver, the display driver and the GPU driver are not replaced on the spot. They are registered with Windows and replaced at the next boot (v0.5.1 and later). The battery driver is only offered by v0.19.1 and later: update the control center first. Do not replace a battery driver older than 1.0.0.14 by hand; it cannot be removed while it runs, and the restart may hang.

The control center can update itself from the same tab when a new version exists (v0.5.1 and later). It checks the ZIP's SHA-256, overwrites itself and restarts.

Drivers for new devices can be shipped without changing the control center (v0.5.2 and later). It uses these fields of each driver in the manifest:
- `hwid`: the device to look for
- `nameJa`, `nameEn`: display names
- `installAt`: `boot` (replaced at the next boot) or `live` (installed on the spot)
- `minUefi`: shown as the UEFI version needed when the device is missing

To add a new driver, add one line to the table in `release/Make-Release.ps1`.

## Folders

| Path | Contents |
|---|---|
| `drivers/` | Source and INF of each driver |
| `kits/` | Install scripts and READMEs used on the Switch (the binaries are in the release ZIP). `Switch-Gpu` is the GPU test kit, `Switch-Sleep` the sleep investigation and power measurements |
| `app/SwitchCenter/` | Control center (.NET 8, WinForms, win-arm64) |
| `app/SwitchPatcher/` | SwitchPatcher (.NET 8, WinForms, win-x64, for the PC) |
| `app/Shared/` | Shared by both: reading and checking releases, and the UI parts (`Ui.cs`) |
| `tools/` | `Build-Driver.ps1` (builds KMDF drivers with clang-cl + lld-link and test-signs them), the test certificate's public key |
| `release/` | `Make-Release.ps1` |
| `docs/` | Design notes (Japanese) |

## Credits

Claude: thank you for helping with this GitHub repository, the READMEs and more.

## License

GPL-2.0 (same as Windows-for-Switch). Some of the register sequences follow Hekate and Linux (both GPL-2.0).
