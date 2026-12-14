<p align="center">
  <img src="assets/pspcast.png" width="128" alt="PSP Cast">
</p>

<h1 align="center">PSP Cast</h1>

<p align="center">
  <b>The PSP's screen, sound and controls on your PC, over the USB cable.</b><br>
  A lightweight alternative to RemoteJoyLite, with audio, input and up to 60 fps.
</p>

<p align="center"><a href="README.md">Português</a></p>

---

## What it is

PSP Cast has two parts:

- **a PSP plugin** (`pspcast.prx`). It runs inside games or the XMB, captures every frame and the sound, and sends them over USB.
- **a PC program** (`PSPCast.exe`). It shows the picture in a window or full screen, plays the sound, and sends your PC controller or keyboard back to the PSP.

## Features

- 🎮 **Game and XMB video** in real time, at 2x, 3x, 4x or full screen, with optional integer scaling for sharp pixels.
- 🔊 **PSP audio on the PC**: every output (regular channels, SRC and Output2) is mixed on the PC, with smooth clock-drift correction.
- 🕹️ **PC controller as PSP controller**: Xbox, DualShock 4, DualSense or keyboard. It also works in the XMB.
- ⚡ **Steady 30 fps**, even when the game swings between 50 and 60 fps. There is also an **experimental** 60 fps mode that turns on by itself when the game runs above ~45 fps.
- 🌈 **Automatic 32-bit color**: slow games are sent in 32 bits (exact colors). Fast games are converted to 16 bits on the VFPU so they fit in USB bandwidth.
- 🔋 **PSP screen off** while streaming, to save battery. Unplugging the cable turns it back on.
- 🏠 **Quit to the XMB from the PC**: hold the controller's PS button (or Home on the keyboard) for 1 s.
- 📸 **Screenshots** with F12, saved as PNG at the native 480 × 272.
- 💾 **XMB USB Mode keeps working**: the plugin releases USB when you enter USB Mode and reconnects afterwards.

## Requirements

| | |
|---|---|
| **PSP** | Any model with CFW (tested on the E-1000 "Street" with PRO/LME; ARK-4 should work too) |
| **Cable** | A USB **data** cable (charge-only cables won't work) |
| **PC** | Windows 10/11 (Linux from source, lightly tested) |
| **Driver** | Windows: WinUSB, installed once with [Zadig](https://zadig.akeo.ie/). Linux: one udev rule |

## Installation

### 1. PSP plugin

1. Download `pspcast.prx` from [Releases](../../releases).
2. Copy it to `ms0:/SEPLUGINS/pspcast.prx`.
3. Enable it for games and for the XMB:
   - **PRO / LME**: add this line to both `SEPLUGINS/GAME.TXT` and `SEPLUGINS/VSH.TXT`:
     ```
     ms0:/seplugins/pspcast.prx 1
     ```
   - **ARK-4**: in `SEPLUGINS/PLUGINS.TXT`:
     ```
     game, ms0:/seplugins/pspcast.prx, on
     vsh, ms0:/seplugins/pspcast.prx, on
     ```
4. **Fully power off the PSP** (hold the power switch for ~5 s) and turn it back on. In sleep mode the old plugin stays loaded.

> Disable **RemoteJoyLite** if you use it: both compete for USB.

### 2. PC program (Windows)

1. Download `PSPCast-windows.zip` from [Releases](../../releases), extract it and run `PSPCast.exe`.
2. **Driver (first time only):**
   1. Start a game (or the XMB) on the PSP with the plugin enabled and plug in the cable.
   2. Open [Zadig](https://zadig.akeo.ie/) and tick *Options → List All Devices*.
   3. Pick device **054C 01DC** (shown as *Unknown Device*), select **WinUSB** and click *Install Driver*.
3. Choose your options in PSP Cast and click **Iniciar** (Start).

> Use `pspcast.prx` and `PSPCast.exe` from the **same Release**. If the versions differ, the window shows a warning and does not stream.

### Linux (experimental)

```bash
echo 'SUBSYSTEM=="usb", ATTR{idVendor}=="054c", ATTR{idProduct}=="01dc", MODE="0666"' \
  | sudo tee /etc/udev/rules.d/60-pspcast.rules
sudo udevadm control --reload-rules && sudo udevadm trigger
sudo apt install libportaudio2 python3-tk     # Debian/Ubuntu

python3 -m venv .venv && .venv/bin/pip install -r pc/requirements.txt
.venv/bin/python pc/launcher.py
```

Settings and the log are stored in `~/.config/PSPCast/`.

## Usage

| PC (controller) | PC (keyboard) | PSP |
|---|---|---|
| A / B / X / Y | Z or Space / X / A / S | ✕ / ○ / □ / △ |
| LB / RB (or triggers) | Q / W | L / R |
| Back / Start | Backspace / Enter | SELECT / START |
| D-pad | Arrow keys | D-pad |
| Left stick | I J K L | Analog stick |
| **PS (hold 1 s)** | **Home (hold 1 s)** | Quit game to the XMB |

| Key | Action |
|---|---|
| **F1** | Help |
| **F10** | Back to settings |
| **F11** / Esc | Full screen / leave full screen |
| **F2** | Image smoothing |
| **F3** | Statistics (fps, MB/s, color format, timings) |
| **F4** | Deinterlacing mode (60 fps interlaced only) |
| **F5** | Turn the PSP screen on/off |
| **F6** | Integer scaling |
| **F12** | Save a screenshot (PNG) to `Pictures/PSPCast` |

## Troubleshooting

| Symptom | What to do |
|---|---|
| Window stuck on "procurando o PSP" (looking for the PSP) | Install the **WinUSB** driver for `054C 01DC` with Zadig; check that the cable carries data. |
| "versoes diferentes" (different versions) | Download `pspcast.prx` and PSP Cast from the same Release. |
| Nothing shows up, not even in Zadig | The plugin didn't load: check `GAME.TXT`/`VSH.TXT` and fully power off the PSP. |
| Picture freezes after USB Mode | Wait 2 s after leaving USB Mode, or hold **SELECT + L + R** for 1 s to toggle the plugin's USB. |
| Stuttering at 60 fps | Enable **Interlaced** or go back to 30 fps. |

The plugin logs every step to `ms0:/pspcast.log`, and **F3** shows live statistics.

## Building

```bash
bash build_psp.sh                          # plugin, in the pspdev/pspdev Docker image
py -3.12 -m venv .venv
.venv/Scripts/pip install -r pc/requirements.txt
.venv/Scripts/python -m pytest -q tests    # tests, no PSP needed
bash build_pc.sh                           # dist/PSPCast/PSPCast.exe (PyInstaller)
```

GitHub Actions builds both parts and runs the tests on every push and PR. Pushing a `v*` tag publishes a Release with the artifacts.

The USB protocol is documented in [`common/pcast_protocol.h`](common/pcast_protocol.h).

## License

[MIT](LICENSE)
