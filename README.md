<h1 align="center">
  <img src="extras/livearea/pic0.png" alt="Asphalt 5 PS Vita Banner" width="700"><br>
  Asphalt 5 · PS Vita Port
</h1>

<p align="center">
  <b>Native port of Asphalt 5 HD (Gameloft) for PlayStation Vita and PlayStation TV.</b>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Platform-PS%20Vita%20%7C%20PS%20TV-003791.svg?style=flat-square&logo=playstation" alt="Platform" />
  <img src="https://img.shields.io/badge/Origin-Android-3DDC84.svg?style=flat-square&logo=android" alt="Origin" />
  <img src="https://img.shields.io/badge/Title%20ID-ASPHALT05-ff69b4.svg?style=flat-square" alt="Title ID" />
  <img src="https://img.shields.io/badge/Engine-Gameloft%20Proprietary-brightgreen.svg?style=flat-square" alt="Engine" />
  <img src="https://img.shields.io/badge/Renderer-vitaGL%20%28GLES%201.1%29-orange.svg?style=flat-square" alt="Renderer" />
  <img src="https://img.shields.io/badge/Status-Playable%20%28v1.2.0%29-success.svg?style=flat-square" alt="Status" />
</p>

<p align="center">
  <a href="#-description">Description</a> •
  <a href="#-features">Features</a> •
  <a href="#-controls">Controls</a> •
  <a href="#-installation">Installation</a> •
  <a href="#-known-issues">Known Issues</a> •
  <a href="#-building-from-source">Build</a> •
  <a href="#-credits">Credits</a>
</p>

---

## 📖 Description

**Asphalt 5** is Gameloft's arcade racing game, originally released for Android as
`Asphalt-5-HD-v3.4.1.apk`. This port runs the compiled native library (`libasphalt5.so`)
from the Android release directly on the PS Vita's ARM Cortex-A9 processor, using a
dynamic loader (*soloader*) and an Android environment emulation layer (*FalsoJNI*),
with [vitaGL](https://github.com/Rinnegatamante/vitaGL) providing the GLES 1.1
fixed-function rendering backend.

---

## 🎮 Status & Playability

**Status: Playable (v1.2.0)** — the game is fully playable from start to finish on PS Vita with
physical controls, full audio and cutscene video. See [`port_progress.md`](port_progress.md) for the
full bug-by-bug history, and [`RELEASE.md`](RELEASE.md) for the release notes.

- [x] **Native ARM execution**: `libasphalt5.so` runs directly on the Vita's CPU through the soloader. *Verified on console.*
- [x] **Boots to title and main menu**: full JNI lifecycle bootstrap matching the Android `onSurfaceCreated()` order. *Verified on console.*
- [x] **Graphics**: GLES 1.1 fixed-function rendering through vitaGL. *Verified on console.*
- [x] **Touch & Controls**: physical buttons work through the "Touch Buttons" scheme (see [Controls](#-controls)).
- [x] **Audio**: custom mixer with music and SFX.
- [x] **Assets**: read from `ux0:data/asphalt5/`.
- [ ] **Other control schemes**: Tilt to Steer and the drag-to-steer schemes do not work with physical controls.

### 🆕 Fixed in v1.2.0 (GitHub reports)

- **Left analog stick steers** and navigates menus, exactly like the D-Pad. The pad was never put
  in analog sampling mode (`sceCtrlSetSamplingMode`), so the stick always read as centered.
- **No crackling in the main menu / results screen.** The mixer's `1/sqrt(N)` gain compensation
  used to step every 21 ms as UI sounds started or ended. It now glides per sample, and silent
  voices don't count. Music volume changes are ramped (the engine fades music once per frame),
  stops fade out in ~5 ms, the soft limiter's knee moved above single-voice headroom, and mixing
  runs at 44.1 kHz on the BGM port (exact 2x of the game's 22.05 kHz assets). The Sound Options
  menu no longer restarts the song on every frame.
- **"You Win / You Lose" banner is skippable** with a tap, Cross, Start or Circle. It drives the
  same exit as the engine's own timeout.
- **Post-race reporter video no longer freezes** at the start. The MP4 reader now interleaves by
  timestamp (audio up to 500 ms ahead) instead of file offset, which used to deadlock the 3-frame
  video ring against a starving audio thread.
- **Fewer in-race frame hitches.** Every log line is an unbuffered memory-card write (~10 ms) on
  the render thread. The per-sound-start and per-stick-movement diagnostic lines are removed (the
  sound trace is still available with `-DAUDIO_TRACE_STARTS`).

### 🔧 Fixed in v1.0 (since the Beta)

- **Nitro fires on a single press** of Cross (or a tap on the icon), whether or not you're
  steering at the same time. The engine only registers a nitro press during a 25 Hz game-logic
  step, and on the Vita some render frames run none, so the press was dropped. It now stays
  queued until the car logic reads it (Bugs #27/#29).
- **The drift skid no longer keeps playing after the drift ends.** A wrong argument in the
  sound-state bridge meant the engine thought the skid had already stopped, so it never sent the
  stop (Bug #30).
- **Race music no longer plays twice at once.** The song was started both on the dedicated music
  voice and on a regular SFX voice (Bug #31).
- **Scenery ambient loops tamed.** Some tracks have animated scenery objects that loop a 13–14 s
  "revving + skidding" clip at full volume from far away. That clip now fades out much faster with
  distance and never goes above 50% volume.
- **Brake and nitro on-screen icons at ~1% opacity** (the physical buttons drive them). Press
  **SELECT** during a race to show them again, or hide them again.
- **Exit actually closes the app** from the pause menu and the main menu (Bug #28).
- **Intro/cutscene video at ~30 FPS** instead of ~10 (Bug #25).
- **No screen-off freeze** while idling in menus (Bug #26).
- **Left analog stick steers**, the internal render resolution is sharper (800x480 instead of
  720x432), Touch Buttons is the default control scheme on a fresh install, and Circle no longer
  duplicates Start's pause mid-race.

---

## ✨ Features

| Feature | Status | Notes |
| :--- | :---: | :--- |
| Boots to gameplay | ✅ | Boots to title and main menu, then races; the release notes state full playability from start to finish |
| Graphics / renderer | ✅ | vitaGL GLES 1.1 fixed-function pipeline; internal 800x480 offscreen FBO upscaled to the 960x544 panel |
| Audio & music | ✅ | 44.1 kHz mixer on the `BGM` port (falls back to `MAIN` at 48 kHz); music and SFX |
| Video / cutscenes | ✅ | Intro and post-race reporter video; intro `.mp4` must be in `ux0:data/asphalt5/data/` |
| Physical buttons | ✅ | Only with the "Touch Buttons" control scheme |
| Analog sticks / camera | ✅ | Left stick steers and navigates menus (v1.2.0); no right-stick camera |
| Touch screen | ✅ | Original Touch Buttons overlay; touch and physical controls can be mixed |
| Button remapping / port menu | ➖ | No button remapping or port menu |
| Save data | 🧪 | Game saves are kept by the game; not separately documented or tested |
| Native trophies | ➖ | Not implemented |
| Languages | ➖ | Not documented in this port |
| Performance | 🟡 | Heavy tracks may drop a few frames at busy moments; no FPS measurement recorded |
| Online / IAP / ads | ➖ | Not covered by the port notes |
| PS TV | 🧪 | Listed in the platform badge; no separate PS TV test recorded |

Legend: `✅ Working (verified on console) · 🧪 Implemented, not yet verified on console · 🟡 Partial · ❌ Not working · ➖ Not applicable · ❔ Not documented yet`

### What works in detail

- **Native ARM execution**: `libasphalt5.so` (armeabi/ARMv6) runs directly on the Vita's CPU via the
  soloader, no interpretation/emulation of game code.
- **Boots to Title + Main Menu**: Full JNI lifecycle bootstrap (`nativeGetJNIEnv` → `GLResLoader`/`GLMediaPlayer`
  init → `Asphalt5_nativeInit` → `Asphalt5Renderer_nativeInit`) matching the real Android `onSurfaceCreated()` order.
- **vitaGL Graphics Pipeline**: GLES 1.1 fixed-function rendering, with an internal 800x480 offscreen FBO
  upscaled to the native 960x544 panel (menu layout still reports 800x480 to the engine so UI scaling stays correct).
- **Audio**: Custom 32-bit fixed-point audio mixer with linear interpolation, running at 44.1 kHz on the `BGM`
  audio port (falls back to `MAIN` at 48 kHz). It honors the engine's loop/pitch/volume/stop commands: looped
  engine sounds track RPM via live pitch updates, long music tracks get a dedicated unstolen voice (mirroring the
  engine's `nativePlaySoundBig` path), one-shot SFX live in a 16-voice pool that prefers stealing one-shots over
  loops, and the master bus uses gain compensation (`1/sqrt(N)`, smoothed per sample) plus a soft limiter instead
  of hard clipping. Stops and volume changes are ramped, so there are no clicks.
- **Input**: Full physical button support. D-Pad/Analog stick for menus and steering, Cross for nitro, Square for
  brake, Start opens the pause/in-game menu, Circle is BACK in menus only. The router is state-aware
  (title / menu / in-race): synthetic touches share the same 2-slot allocator as real fingers so they can never
  collide, held buttons are cleanly released on state transitions (no stuck "ghost" fingers after a race), and on
  post-race results screens Cross sends both a center-tap (which is what those screens actually listen for) and
  DPAD_CENTER. **Physical controls only work with the "Touch Buttons" control scheme** — see [Controls](#-controls).
- **Assets from `ux0:`**: Resource loader reads game assets/chunks from `ux0:data/asphalt5/` with an LRU cache
  to reduce SD card stutter.

---

## 🎯 Controls

The original game has **four** selectable control schemes in its in-game options menu (Options →
Controls): **Touch Buttons**, **Tilt to Steer**, and two touch-drag variants. This port's physical
button/D-Pad/analog-stick mapping (`source/input.c`) works by simulating taps at the exact screen
coordinates of the **Touch Buttons** on-screen icons — it does **not** read the Vita's motion
sensors, and it does **not** emulate a finger dragging across the screen. As a result:

- ✅ **Touch Buttons** is the only control scheme physical controls work with. This is now forced
  automatically **the very first time you run the port** (before any save file exists) — you don't
  need to change anything in the options menu on a fresh install.
- ❌ **Tilt to Steer** and the two drag-to-steer schemes do **not** work with physical controls and
  should **not** be selected from the options menu — steering (and depending on the scheme, nitro/
  brake too) will not respond correctly if you do, since the physical-input code is aiming at
  on-screen positions that don't apply to those schemes.
- If you ever switch control schemes yourself (or restore a save from the Android version) and
  controls stop responding, go back to **Options → Controls → Touch Buttons**.
- The on-screen brake and nitro icons are drawn at ~1% opacity by default, since the physical
  buttons drive them. Press **SELECT** in-race to show or hide them. Tapping the screen still
  works either way, so touch and physical controls can be used together.

| Vita input | Action |
|---|---|
| D-Pad Left/Right, L/R, or Left Stick | Steer |
| Cross | Nitro |
| Square | Brake |
| Start | Pause / in-game menu |
| Select | Show / hide the on-screen brake & nitro icons (in-race) |
| Circle | Back (menus only — not in-race, so it doesn't overlap with Start) |
| Tap / Cross / Start / Circle | Skip the "You Win / You Lose" banner after the finish line |

---

## 📋 Prerequisites

To run this port on your PS Vita or PS TV, you will need:

1. A PS Vita / PS TV console running Custom Firmware (**HENkaku** or **Enso**),
   firmware 3.60/3.65 or later recommended.
2. [**kubridge**](https://github.com/TheOfficialFloW/kubridge/releases) and
   [**FdFix**](https://github.com/TheOfficialFloW/FdFix/releases) installed as
   kernel plugins (`ur0:tai/config.txt` under `*KERNEL`).
3. [**libshacccg.suprx**](https://github.com/Rinnegatamante/ShaRKBR33D/releases/latest)
   installed in `ur0:data/`.
4. A legally obtained copy of **Asphalt 5 HD v3.4.1** (`Asphalt-5-HD-v3.4.1.apk`,
   package `com.gameloft.android.GAND.GloftA5HD`).

---

## 📦 Installation

1. Install the `asphalt5.vpk` file on your console using **VitaShell**.
2. On your PC, place `Asphalt-5-HD-v3.4.1.apk` in the project root (or extract it
   into `asphalt5_extract/`).
3. Use **psvita-port-toolkit** (the standalone tool this port is managed with) to
   prepare and transfer the asset files to your console — open the toolkit and
   select "Continuar con un port existente" pointing at this folder.
4. Transfer the resulting game data to `ux0:data/asphalt5/` via FTP or USB using
   VitaShell.

### Final File Structure in `ux0:data/asphalt5/`

```text
ux0:data/asphalt5/
├── libasphalt5.so     <- Native library extracted from lib/armeabi/
├── assets/            <- Game data files (.cnk chunks, packages, etc.)
├── logs/               <- Incremental debug logs (asphalt5_NNN.log)
└── cg/ glsl/           <- Shader cache (created at runtime/build)
```

---

## 🐛 Known Issues

- **Only the Touch Buttons control scheme** works with physical controls (see [Controls](#-controls)).
- **Manual standby** with the power button (sleep/resume mid-game) is untested. Idling is safe.
- **Heavy tracks** may drop a few frames at busy moments.
- **Video playback** needs the intro `.mp4` in `ux0:data/asphalt5/data/`. If it's missing, the
  video is skipped instantly instead of hanging.
- If a sound ever seems off, build with `-DAUDIO_TRACE_STARTS` and grab a console log. Every new
  voice is then logged as `[audio] start sndId=...`, which identifies the exact sound. It's off by
  default because each log line costs a frame.
- **Logs** are written to `ux0:data/asphalt5/logs/` (`asphalt5_NNN.log`). Crash dumps (`.psp2dmp`) are
  written by the system to `ux0:data/`, not to the game folder.

---

## 🔨 Building from Source

This port does **not** keep a local copy of `porting_tools/` — all build, deploy,
log, LiveArea, and crash-dump workflows are handled by **psvita-port-toolkit**, a
standalone tool kept outside this repository.

### Build Prerequisites

- **VitaSDK**, fully compiled with softfp usage (`vitasdk-softfp/vdpm`).
- VitaSDK libraries: `vitaGL`, `vitashark`, `kubridge`, `pthread`.
- CMake and Make.

### Build Steps

```bash
cmake -Bbuild .
cmake --build build
```

This produces `build/asphalt5.vpk`. For day-to-day development (build + deploy +
crash-dump parsing), use **psvita-port-toolkit** instead of raw `cmake`/`make`.

---

## 📁 Project Structure

- `source/`: Native C/C++ loader (lifecycle, GLES rendering, audio, input, JNI
  resource loader, video).
- `lib/`: Auxiliary libraries (`so_util`, `falso_jni`, `libc_bridge`, `fios`,
  `kubridge`, `minimp3`, `sha1`, `stb`).
- `extras/`: LiveArea assets (`icon0.png`, `bg0.png`, `pic0.png`, `startup.png`,
  `template.xml`), plus `cpuinfo`/`meminfo` and debug scripts.
- `PORTING_PLAN.md`: Living plan — engine findings, JNI export table, checklist.
- `port_progress.md`: Bug-by-bug diagnosis log, one confirmed bug at a time.
- `RELEASE.md`: Release notes.

---

## 📜 Disclaimer

**Asphalt 5** is a registered trademark of Gameloft. The work presented in this
repository is not "official" or produced or sanctioned by Gameloft or any other
registered trademark mentioned in this repository.

This software does not contain the original code, executables, assets, or other
non-redistributable parts of the original game product. The authors of this work
do not promote or condone piracy in any way. To launch and play the game on their
PS Vita device, users must possess their own legally obtained copy of the game in
the form of an `.apk` file.

---

## ☕ Support My Work

This project is **free** and will stay free. If you enjoy it, a tip from **$1** helps me keep porting games to the PS Vita:

<p align="center">
  <a href="https://ko-fi.com/metalsyntax"><img src="https://ko-fi.com/img/githubbutton_sm.svg" alt="Support me on Ko-fi"></a>
</p>

- **Ko-fi:** [ko-fi.com/metalsyntax](https://ko-fi.com/metalsyntax)
- **PayPal:** [paypal.me/MetalSyntax](https://paypal.me/MetalSyntax)
- **Bitcoin (BTC):** `133HdCsaWxdjTfmwpgGVykByhNBV338uRc`

**Ko-fi supporters get:**
- **Early access** to new ports before their public release (test builds of upcoming projects).
- **Data preparation scripts and step-by-step guides** to set up your own game files for each new port.
- A say in which games I port next.

> Game files are never distributed. You always need your own legally obtained copy of the game.

---

## 👥 Credits

- **Gameloft**: Original developers of Asphalt 5.
- **TheFloW**: For `so_util`, `kubridge`, `FdFix`, and foundational techniques for
  loading Android executables on PS Vita.
- **Rinnegatamante**: For `vitaGL` and continued support to the PS Vita porting scene.
- **v-atamanenko**: For `FalsoJNI` and the `soloader-boilerplate` base template.
- **Vita Community**: To all developers and enthusiasts in the PS Vita homebrew community.

---

## 📄 License

This software may be modified and distributed under the terms of the MIT license.
See the [LICENSE](LICENSE) file for details. vitaGL is a separate library (not included in this
repository) licensed under LGPL-3.0.
