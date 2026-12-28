# SpeedyVid

**An ultra-low-resource, low-latency capture-device monitor for Windows.**

SpeedyVid shows the live picture and sound from a video capture device — an HDMI capture card, USB
capture dongle, webcam, or game-console capture box — in a plain window with almost no CPU cost and
as little delay as the hardware allows. It is written in native C++ on top of Windows Media
Foundation and wires the device straight into the GPU video renderer and the system audio renderer,
so frames never pass through application code.

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
![Platform: Windows 10/11](https://img.shields.io/badge/platform-Windows%2010%20%7C%2011-0078D6)
![Language: C++20](https://img.shields.io/badge/language-C%2B%2B20-00599C)

---

## Table of contents

- [Why SpeedyVid?](#why-speedyvid)
- [Features](#features)
- [System requirements](#system-requirements)
- [Installation](#installation)
- [Usage](#usage)
- [Keyboard shortcuts](#keyboard-shortcuts)
- [Settings and log files](#settings-and-log-files)
- [How it works](#how-it-works)
- [Building from source](#building-from-source)
- [Project structure](#project-structure)
- [Troubleshooting](#troubleshooting)
- [Contributing](#contributing)
- [License](#license)

## Why SpeedyVid?

Most capture applications are full recording/streaming suites. When all you want is to *watch* a
capture device — play a console through a capture card, monitor a camera, or preview an HDMI source —
they waste CPU, add buffering latency, and often drift audio out of sync.

SpeedyVid does one job: put the device's picture and sound on screen, in sync, as fast and as
cheaply as possible.

## Features

### Video
- **Zero-copy GPU pipeline** — capture source → (optional hardware decoder) → Enhanced Video Renderer
  (EVR). Decoding, colour conversion, scaling, and presentation run on the GPU via DXVA / Direct3D.
- **Low-latency mode** — minimal buffering in the Media Foundation pipeline (on by default).
- **Full format control** — choose the encoder/subtype (NV12, YUY2, MJPG, H.264, …), resolution,
  and frame rate from the formats the device actually reports, or let SpeedyVid choose automatically
  (prefers formats that are cheapest to display).
- **Aspect-ratio modes** — Source (honours pixel aspect ratio, letterboxed), Stretch, 4:3, 16:9,
  16:10, and 21:9.
- **Hardware settings** — open the capture driver's own property pages (brightness, contrast,
  vendor options, …) from *Device → Hardware Settings*.
- **High-performance GPU** — requests the discrete GPU on NVIDIA Optimus / AMD PowerXpress laptops.

### Audio
- **Audio/video sync** — the audio renderer drives the presentation clock, so sound and picture stay
  locked together.
- **Any audio input** — pair the video with the capture device's own audio or any other recording
  endpoint, or run video only.
- **Selectable output device** — play to the system default or any specific speakers/headphones.
- **Volume and mute** — adjustable live, with a one-key mute (`M`).
- **Video delay (0–1000 ms)** — holds the picture back so it lines up with audio that arrives late
  (for example Bluetooth headphones or an AV receiver). Changes apply live without restarting the
  stream.

### Window and convenience
- **Borderless fullscreen** (`F11` / `Alt+Enter`) with an auto-hiding menu strip that appears when
  the cursor touches the top edge, and an auto-hiding mouse cursor.
- **Always on top** (`Ctrl+T`) and quick window sizing to 50 %, 100 %, or 200 % of the video size.
- **Per-monitor DPI aware (v2)** — crisp on mixed-DPI multi-monitor setups.
- **Hot-plug aware** — automatically reconnects when the selected device is unplugged and plugged back
  in (even into a different USB port), and releases/reopens the device across sleep and resume.
- **Remembers everything** — device, format, audio routing, volume, delay, window position, size,
  fullscreen, and always-on-top state are restored on the next launch.
- **Keeps the display awake** while monitoring, like any video player.
- **Tiny footprint** — a single small native executable; no installer, no runtime, no dependencies
  beyond Windows itself.

## System requirements

| Requirement | Details |
|-------------|---------|
| OS          | Windows 10 (version 1703 or later) or Windows 11, 64-bit |
| GPU         | Any DirectX 9-class or newer GPU with a WDDM driver (DXVA2 support recommended) |
| Device      | Any Media Foundation / UVC video capture device (capture card, webcam, etc.) |
| Runtime     | None — Media Foundation ships with Windows. *Windows N/KN editions need the Media Feature Pack.* |

## Installation

1. Download `SpeedyVid.exe` from the [latest release](https://github.com/clharrysmith611/SpeedyVid/releases/latest).
2. Put it anywhere you like and run it. No installation is required.

> **"Windows protected your PC" warning:** `SpeedyVid.exe` is not digitally signed, so Microsoft
> Defender SmartScreen may show this message the first time you run it. Click **More info → Run anyway**
> to start it. If you prefer, you can [build it yourself from source](#building-from-source) instead.

> **Note:** Windows may ask for permission to use the camera/microphone. Make sure
> *Settings → Privacy & security → Camera* (and *Microphone*) allow desktop apps access, otherwise
> the device will not open.

## Usage

1. Launch **SpeedyVid**.
2. Open **Device → Select Device…** and choose your **video capture device**.
3. Optionally choose an **audio input** to play in sync with the video (usually the capture device's
   own audio), then click **OK**. The picture appears immediately.
4. Open **Device → Settings…** to fine-tune:
   - **Video:** encoder, resolution, frame rate, aspect ratio.
   - **Audio:** output device, volume, mute, and video delay.
   - **Performance:** low-latency mode.

   Click **Apply** to try changes without closing the dialog.
5. Use **Device → Hardware Settings…** for the driver's own controls.
6. Press **F11** for fullscreen. In fullscreen, move the mouse to the top edge (or press `Alt`) to
   reveal the menu; press **Esc** to leave fullscreen.

## Keyboard shortcuts

| Shortcut          | Action                                   |
|-------------------|------------------------------------------|
| `F11`, `Alt+Enter`| Toggle fullscreen                        |
| `Esc`             | Exit fullscreen                          |
| `M`               | Mute / unmute audio                      |
| `Ctrl+T`          | Toggle always on top                     |
| `Alt+1`           | Window size 50 %                         |
| `Alt+2`           | Window size 100 %                        |
| `Alt+3`           | Window size 200 %                        |
| `Alt`             | Show the menu strip while in fullscreen  |
| `Alt+F4`          | Exit                                     |

## Settings and log files

SpeedyVid stores its data in `%APPDATA%\SpeedyVid\`:

| File                     | Purpose |
|--------------------------|---------|
| `settings.json`          | All user settings. Written atomically (temp file + replace). If it is ever unreadable, defaults are used and the bad file is kept as `settings.json.corrupt`. |
| `SpeedyVid.log`          | Diagnostic log of errors and device events. Rolled over to `SpeedyVid.log.old` when it grows too large. |

To reset SpeedyVid to defaults, close it and delete `settings.json`.

## How it works

```
 ┌───────────────────┐      ┌─────────────────────┐      ┌──────────────────────┐
 │ Video capture     │ ───► │ VideoDelayTransform │ ───► │ EVR (Direct3D/DXVA)  │ ──► window
 │ source (MF)       │      │ (pass-through MFT)  │      │ GPU video renderer   │
 └───────────────────┘      └─────────────────────┘      └──────────────────────┘
																	▲
												presentation clock  │
 ┌───────────────────┐                                   ┌──────────┴───────────┐
 │ Audio capture     │ ────────────────────────────────► │ SAR (audio renderer) │ ──► speakers
 │ source (MF)       │                                   │ drives the clock     │
 └───────────────────┘                                   └──────────────────────┘
		  Both sources are combined into one aggregate source inside a single Media Session.
```

- **`CapturePlayer`** builds a Media Foundation topology: the video and audio capture sources are
  combined into an aggregate source and connected to the **Enhanced Video Renderer** and the
  **Streaming Audio Renderer** inside one **Media Session**. The topology requests full DXVA mode and
  hardware transforms, so any decoding (MJPG/H.264) and colour conversion happen on the GPU.
- The **audio renderer drives the presentation clock**, which keeps picture and sound synchronized.
- **`VideoDelayTransform`** is a lightweight pass-through `IMFTransform` inserted in the video branch.
  It holds frames back by the configured delay and shifts their timestamps by the same amount. Queued
  frames are copied into private memory so the capture driver's small buffer pool never runs dry.
- Media Foundation work queues are registered with **MMCSS** under the *Playback* task class for
  steady timing.
- Device arrival/removal (`WM_DEVICECHANGE`) and power events (`WM_POWERBROADCAST`) are handled to
  reconnect automatically and to release the device during sleep.

## Building from source

### Prerequisites

- **Visual Studio 2026** (v145 toolset) with the **Desktop development with C++** workload.
  - Visual Studio 2022 also works if you retarget the project to the v143 toolset
	(*Project → Retarget solution*, or build with `/p:PlatformToolset=v143`).
- **Windows 10/11 SDK** (installed with the workload).

No third-party libraries or package managers are required.

### Visual Studio

1. Clone the repository:
   ```powershell
   git clone https://github.com/clharrysmith611/SpeedyVid.git
   ```
2. Open `SpeedyVid.sln`.
3. Select the **Release | x64** configuration and choose **Build → Build Solution**.
4. The executable is written to `x64\Release\SpeedyVid.exe`.

### Command line

From a *Developer PowerShell for VS*:

```powershell
msbuild SpeedyVid.sln /p:Configuration=Release /p:Platform=x64 /m
```

## Project structure

```
SpeedyVid/
├── SpeedyVid.sln               Visual Studio solution
├── LICENSE                     MIT license
├── README.md                   This file
├── CHANGELOG.md                Release history
└── SpeedyVid/
	├── SpeedyVid.cpp           Entry point, main window, menus, fullscreen, hot-plug & power handling
	├── CapturePlayer.cpp/.h    Media Foundation session, topology, EVR/SAR wiring, volume, layout
	├── VideoDelay.cpp/.h       Pass-through IMFTransform that delays video to match late audio
	├── Devices.cpp/.h          Video/audio device enumeration, format enumeration & selection,
	│                           driver property pages
	├── Dialogs.cpp/.h          "Select Device" and "Device Settings" dialogs
	├── Settings.cpp/.h         AppSettings model and atomic JSON persistence in %APPDATA%
	├── Json.cpp/.h             Minimal self-contained JSON reader/writer
	├── Log.cpp/.h              Thread-safe diagnostic log with size-based rollover
	├── SpeedyVid.rc            Menus, accelerators, dialogs, icons, strings
	└── Resource.h              Resource identifiers
```

## Troubleshooting

| Problem | Suggestion |
|---------|------------|
| "Windows protected your PC" on first launch | The executable is unsigned. Click **More info → Run anyway**. |
| Black window / "device in use" | Close other apps (OBS, Camera, Teams, browser tabs) that may hold the device. Some drivers allow only one open instance. |
| "The selected format cannot be displayed" | Choose a different encoder or resolution in *Device → Settings*. |
| Audio is out of sync | Increase **Video delay** in *Device → Settings* until lips match. Useful for Bluetooth headphones and AV receivers. |
| Choppy video at high resolutions | Try a raw format (NV12/YUY2) at a lower resolution, or MJPG for USB 2.0 devices with limited bandwidth. Make sure **Low-latency mode** is enabled. |
| Device not listed | Check Windows camera privacy settings, then click **Refresh** in *Select Device*. |
| No audio | Verify the audio input in *Select Device* and the output in *Settings*; check mute (`M`). |
| Something else | Look at `%APPDATA%\SpeedyVid\SpeedyVid.log` for details and include it when opening an issue. |

## Contributing

Bug reports, feature requests, and pull requests are welcome!

1. Fork the repository and create a feature branch.
2. Keep the "no media buffers in application code" design goal — performance and latency come first.
3. Build both **Debug** and **Release** for **x64** with no new warnings.
4. Open a pull request describing the change and how it was tested (device model, formats used).

Please report issues at <https://github.com/clharrysmith611/SpeedyVid/issues>.

## License

SpeedyVid is released under the [MIT License](LICENSE).
Copyright © 2026 Harry Smith.
