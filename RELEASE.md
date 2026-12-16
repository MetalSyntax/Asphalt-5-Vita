# Asphalt 5 HD - PS Vita Port (v1.3.0) 🏎️💨

**Asphalt 5** for PS Vita is fully playable from start to finish with physical controls, full
audio and cutscene video.

### 🆕 What's new in v1.3.0
Menus are now driven by the engine's own focus instead of a free virtual cursor:
* **gxMenu menus** get focus through direct `GamePad::KeyboardKeyPressed/Released` edges
  (bits 8/4/1/2, `0x100` to confirm), because Android keycodes never carry the confirm bit.
* **Main menu**: spatial 2-column navigation (right → Carrera Ráp. → Salir/Info/GameLoft).
* **Other GS_\*Menu screens** (vehicle, map, History, events, garage, girl + gallery,
  statistics, options): generic layer that enumerates the menu's rects at runtime, moves
  focus to the nearest rect and confirms through the engine's `DoAction(id,0)`. Volume and
  sensitivity sliders adjust with Left/Right.
* **Yes/No dialogs**: Left/Right marks the option (engine hover, no activation), CROSS
  confirms. Cancelling a dialog no longer leaves the pause menu unresponsive.
* The VPK went from 5.4 MB to 2.6 MB (manual pages quantized at build time; originals kept).
* Known issues: the D-Pad does not reach the Events entry yet; in Options, moving down from
  the last entry wraps to the first (Controls) instead of staying.

### 🆕 What's new in v1.2.0
Fixes for the issues reported on GitHub after v1.0 — thanks for the reports!
* **The left analog stick now steers** (and moves Up/Down in menus), exactly like the D-Pad. The
  stick was never switched to analog mode, so it always read as centered.
* **No more crackling in the main menu and results screen.** The mixer no longer jumps the music
  volume every time a UI sound starts or stops. Music volume fades are smooth, stopped sounds fade
  out in ~5 ms instead of being cut mid-wave, and the limiter no longer flattens music peaks.
  Mixing now runs at 44.1 kHz, an exact 2x of the game's 22 kHz sounds, for a cleaner sound. The
  Sound Options menu no longer restarts the song on every frame.
* **The "You Win / You Lose" banner can be skipped** with a tap, ❌, Start or ⭕. You no longer
  have to wait for it to go away on its own.
* **Post-race reporter video no longer freezes** for a couple of seconds at the start. Audio and
  video packets are now read in time order.
* **Smoother frame rate in races.** Diagnostic logging written to the memory card on every sound
  start and stick movement caused frame hitches. It's gone from the hot paths.

This port uses a custom Android wrapper (soLoader/FalsoJNI) to run the original ARMv6 Android
executable natively on the Vita, fully hardware-accelerated via `vitaGL`.

### 🔧 Fixed in v1.0 (since the Beta)
* **Nitro works on a single press.** Before, ❌ (Cross) often needed several presses unless you
  were also steering or braking. The engine only reads a nitro press during its 25 Hz game-logic
  step, and on the Vita some frames run no step at all, so the press got lost. It's now held
  until the car logic reads it.
* **The drift skid no longer gets stuck** after a drift ends (before, it kept playing until you
  paused).
* **Race music no longer plays twice** on top of itself.
* **Scenery ambient loops tamed.** A "revving + skidding" clip tied to some animated track
  objects looped at full volume from far away and sounded like a phantom car. It now fades out
  much faster with distance and never goes above 50%.
* **Brake and nitro on-screen icons at ~1% opacity**, since the physical buttons drive them.
  Press **SELECT** during a race to show or hide them.
* **Exit closes the app** from the pause menu and the main menu.
* **Cutscene video at ~30 FPS** (was ~10), still skippable with ❌ or Start.
* **No screen-off freeze** while idling in menus.
* **Left analog stick steering**, a sharper internal render resolution (800x480), Touch Buttons
  as the default control scheme on a fresh install, and Circle no longer duplicating Start's
  pause mid-race.

### ✨ Features
* **Full physical controls.** A custom input router bridges the Vita's buttons with the game's
  native touch engine. It only works with the **Touch Buttons** control scheme, which is set
  automatically on a fresh install.
  * **Menus:** **D-Pad** or **Left Analog Stick** (Up/Down). **❌ (Cross)** selects, **⭕ (Circle)**
    goes back.
  * **"You Win / You Lose" banner:** tap, **❌**, **Start** or **⭕** to skip it.
  * **Title screens:** any face button skips.
  * **Racing:**
    * **D-Pad Left/Right, L/R Triggers, or Left Analog Stick** to steer.
    * **❌ (Cross)** for nitro.
    * **🟥 (Square)** to brake / drift.
    * **Start** to pause.
    * **Select** to show / hide the on-screen brake & nitro icons.
* **Custom audio engine.** A 32-bit fixed-point mixer with linear interpolation at 44.1 kHz. It
  follows the engine's routing: looped engine and skid sounds track RPM live, music has a
  dedicated voice that SFX can't steal, and a soft limiter keeps busy scenes clean.
* **Hardware-accelerated graphics** via `vitaGL`.
* **Post-race flow.** The win/lose banner and the results screens advance with a tap or ❌. Held race inputs are released
  cleanly at the state change.

### ⚠️ Known Issues
* Only the **Touch Buttons** control scheme works with physical controls. Don't switch to Tilt or
  the drag schemes in Options.
* Manual standby (power button sleep/resume mid-game) is untested. Idling is safe.
* Heavy tracks may drop a few frames at busy moments.
* The intro trailer needs its `.mp4` in `ux0:data/asphalt5/data/`. Otherwise it's skipped.

### 🛠️ Installation Instructions
1. Install `libshacccg.suprx` if you don't have it already (required for vitaGL).
2. Install the provided `asphalt5.vpk`.
3. Extract the game data files (assets) into `ux0:data/asphalt5/`. *(Data files are not
   provided with this release. You must extract them from your own legally obtained copy of the
   Android game.)*
4. Launch the game and enjoy!

---
*A huge thanks to the PS Vita homebrew community and the vitaGL contributors for making this possible! Let us know your feedback and bug reports.*
