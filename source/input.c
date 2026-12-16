/*
 * Copyright (C) 2026 Asphalt-5-Vita contributors
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

#include "input.h"
#include "port_menu.h"
#include "vita_menu.h"

#include "utils/logger.h"

#include <psp2/touch.h>
#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>

#include <so_util/so_util.h>
extern so_module so_mod;

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * `notifyTouchPress`/`notifyTouchMoved`/`notifyTouchReleased` (the internal
 * handlers these native entry points call, confirmed in libasphalt5.so's
 * pseudo-C) index a 2-slot array (`mTouchID`) by pointer id and ASSERT if
 * `id > 1`. The engine only ever expects ids 0/1 -- track at most two
 * concurrent touches and assign them stable small ids ourselves rather than
 * forwarding the Vita's own touch report ids (which are not bounded to 0/1).
 */
#define MAX_TOUCH_SLOTS 2

/*
 * Front touch panel is 1920x1088. The engine is told 800x480 in
 * Renderer_nativeInit() (main.c's SCREEN_W/H -- its menu/UI layout needs
 * exactly that value, confirmed on hardware), and
 * nativeTouchPressed/Moved/Released take coordinates in THAT space, not the
 * real 960x544 the panel/screen physically are. Scale straight from panel
 * pixels to the engine's 800x480 space -- do NOT go through the intermediate
 * 960x544 screen resolution, that would touch-offset everything since the
 * game itself doesn't know the screen is really bigger than 800x480.
 */
#define TOUCH_PANEL_W 1920
#define TOUCH_PANEL_H 1088
#define TOUCH_TARGET_W 800
#define TOUCH_TARGET_H 480

// Marker for slots owned by poll_keys() fake touches -- never a real
// SceTouchReport id. poll_touch() skips these (it must not track or
// release them); only fake_touch_set/release manage them.
#define FAKE_VITA_ID 0xFF

// Fake-touch indices (buttons mapped to synthetic taps).
#define FAKE_IDX_LEFT  0
#define FAKE_IDX_RIGHT 1
#define FAKE_IDX_CROSS 2
#define FAKE_IDX_SQUARE 3
#define FAKE_IDX_START 4
#define FAKE_IDX_MENU_TAP 5
#define FAKE_COUNT 6

// Left stick acts exactly like the D-pad (digital): past this many units
// from center (0..255, center 128) it counts as a held direction.
#define STICK_THRESHOLD 48
#define STICK_NEG(v) ((int) (v) < 128 - STICK_THRESHOLD)
#define STICK_POS(v) ((int) (v) > 128 + STICK_THRESHOLD)

typedef struct {
    bool active;
    uint8_t vita_id;
    int x, y;
} touch_slot;

static touch_slot   s_slots[MAX_TOUCH_SLOTS];
// A real finger went down during this input_poll() (see race_end_try_skip()).
static bool          s_real_touch_pressed = false;
static fn_touch_evt  s_pressed, s_moved, s_released;
static fn_key_evt    s_key_down, s_key_up;
static bool          s_circle_was_down = false;
// SELECT (unused in-race) toggles the on-screen brake/nitro icons between
// ~1% opacity (default -- physical buttons drive them) and fully visible.
static bool          s_select_was_down = false;
static bool          s_touch_buttons_visible = false;

void input_init(fn_touch_evt pressed, fn_touch_evt moved, fn_touch_evt released,
                 fn_key_evt key_down, fn_key_evt key_up) {
    s_pressed  = pressed;
    s_moved    = moved;
    s_released = released;
    s_key_down = key_down;
    s_key_up   = key_up;
    memset(s_slots, 0, sizeof(s_slots));

    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
    // Without this the pad stays in the default digital mode and
    // sceCtrlPeekBufferPositive() reports the sticks as centered (128)
    // forever -- the left-stick steering and menu navigation below never
    // fired (GitHub report: "Left Stick doesn't work for steering").
    // dialog.c already re-applies the same mode after the IME closes.
    // Both setters: the Ext one only configures the *Ext2 read functions,
    // while sceCtrlPeekBufferPositive() (what poll_keys() uses) follows the
    // plain one -- logs/asphalt5_079.log build set only Ext and the stick
    // still did nothing.
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
    sceCtrlSetSamplingModeExt(SCE_CTRL_MODE_ANALOG_WIDE);

    if (!pressed || !moved || !released)
        l_warn("input: one or more nativeTouch* entry points missing, touch will not work.");
    if (!key_down || !key_up)
        l_warn("input: nativeSetOnKey* entry points missing, buttons will not work.");
}

static void poll_touch(void * env, void * clazz) {
    SceTouchData touch;
    if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &touch, 1) < 0)
        return;

    bool seen[MAX_TOUCH_SLOTS] = { false };

    for (int i = 0; i < touch.reportNum && i < SCE_TOUCH_MAX_REPORT; i++) {
        int x = (touch.report[i].x * TOUCH_TARGET_W) / TOUCH_PANEL_W;
        int y = (touch.report[i].y * TOUCH_TARGET_H) / TOUCH_PANEL_H;
        uint8_t vid = touch.report[i].id;

        int slot = -1;
        for (int s = 0; s < MAX_TOUCH_SLOTS; s++) {
            if (s_slots[s].active && s_slots[s].vita_id == FAKE_VITA_ID)
                continue; // owned by fake_touch_set(), never match a finger
            if (s_slots[s].active && s_slots[s].vita_id == vid) {
                slot = s;
                break;
            }
        }

        if (slot < 0) {
            for (int s = 0; s < MAX_TOUCH_SLOTS; s++) {
                if (!s_slots[s].active) {
                    slot = s;
                    break;
                }
            }
            if (slot < 0)
                continue; // both slots taken, drop any extra fingers

            s_slots[slot].active  = true;
            s_slots[slot].vita_id = vid;
            s_slots[slot].x       = x;
            s_slots[slot].y       = y;
            seen[slot] = true;
            s_real_touch_pressed = true;
            l_info("input: touch press (%d,%d) slot %d", x, y, slot);
            if (s_pressed)
                s_pressed(env, clazz, x, y, slot);
            continue;
        }

        seen[slot] = true;
        if (s_slots[slot].x != x || s_slots[slot].y != y) {
            s_slots[slot].x = x;
            s_slots[slot].y = y;
            if (s_moved)
                s_moved(env, clazz, x, y, slot);
        }
    }

    for (int s = 0; s < MAX_TOUCH_SLOTS; s++) {
        if (s_slots[s].active && !seen[s] && s_slots[s].vita_id != FAKE_VITA_ID) {
            s_slots[s].active = false;
            l_info("input: touch release (%d,%d) slot %d", s_slots[s].x, s_slots[s].y, s);
            if (s_released)
                s_released(env, clazz, s_slots[s].x, s_slots[s].y, s);
        }
    }
}

typedef enum {
    APP_STATE_UNKNOWN,
    APP_STATE_MENU,       // gxMenu screen: native focus navigation
    APP_STATE_TITLE,
    APP_STATE_INGAME,
    APP_STATE_TOUCHMENU,  // no gxMenu focus (loading / post-race screens)
    APP_STATE_CPANEL,     // gxMenu-less confirm dialog overlay
    APP_STATE_MAINMENU    // GS_MainMenu: two-column bar, spatial navigation
} app_state_t;

// out_vtable_base (may be NULL) gets the raw vtable pointer of the current
// top-of-stack gxGameState -- diagnostic only, so a log can be matched
// against "vtable for GS_XXX" in libasphalt5_symbols_by_addr.txt to tell
// APART the many real engine screens (GS_IngameMenu, the CPanel confirm
// dialog, GS_MainMenu, GS_LoadMainMenu, GS_EndRaceScreen...) that all
// collapse into the single APP_STATE_MENU bucket below.
static app_state_t get_current_app_state(void **out_vtable_base, void **out_state) {
    static void *g_pMainGameClass = NULL;
    static void *vtable_GS_Run = NULL;
    static void *vtable_GS_Splash = NULL;
    static void *vtable_GS_GLLogo = NULL;
    static void *vtable_GS_TrailerMovie = NULL;
    static void *vtable_GS_LoadMainMenu = NULL;
    static void *vtable_GS_LoadGame = NULL;
    static void *vtable_GS_RaceSummary = NULL;
    static void *vtable_GS_EndRaceScreen = NULL;
    static void *vtable_CPanel = NULL;
    static void *vtable_GS_MainMenu = NULL;

    if (out_vtable_base) *out_vtable_base = NULL;
    if (out_state) *out_state = NULL;

    if (!g_pMainGameClass) {
        g_pMainGameClass = (void*)so_symbol(&so_mod, "g_pMainGameClass");
        vtable_GS_Run = (void*)so_symbol(&so_mod, "_ZTV6GS_Run");
        vtable_GS_Splash = (void*)so_symbol(&so_mod, "_ZTV9GS_Splash");
        vtable_GS_GLLogo = (void*)so_symbol(&so_mod, "_ZTV9GS_GLLogo");
        vtable_GS_TrailerMovie = (void*)so_symbol(&so_mod, "_ZTV15GS_TrailerMovie");
        vtable_GS_LoadMainMenu = (void*)so_symbol(&so_mod, "_ZTV15GS_LoadMainMenu");
        vtable_GS_LoadGame = (void*)so_symbol(&so_mod, "_ZTV11GS_LoadGame");
        vtable_GS_RaceSummary = (void*)so_symbol(&so_mod, "_ZTV14GS_RaceSummary");
        vtable_GS_EndRaceScreen = (void*)so_symbol(&so_mod, "_ZTV16GS_EndRaceScreen");
        vtable_CPanel = (void*)so_symbol(&so_mod, "_ZTV6CPanel");
        vtable_GS_MainMenu = (void*)so_symbol(&so_mod, "_ZTV11GS_MainMenu");
    }

    if (!g_pMainGameClass || !vtable_GS_Run)
        return APP_STATE_UNKNOWN;

    void *game = *(void**)g_pMainGameClass;
    if (!game) return APP_STATE_UNKNOWN;

    int top = *(int*)((uintptr_t)game + 0x1D38);
    if (top < 0 || top > 10) return APP_STATE_UNKNOWN; // Sanity check

    void *state = *(void**)((uintptr_t)game + 0x1D3C + top * 4);
    if (!state) return APP_STATE_UNKNOWN;
    if (out_state) *out_state = state;

    void *vtable = *(void**)state;
    // In the Itanium C++ ABI (used by ARM), an object's vptr points to the first function
    // in the vtable, which is 8 bytes after the vtable symbol (skipping offset-to-top and typeinfo).
    void *vtable_base = (void*)((uintptr_t)vtable - 8);
    if (out_vtable_base) *out_vtable_base = vtable_base;

    if (vtable_base == vtable_GS_Run)
        return APP_STATE_INGAME;
    if (vtable_base == vtable_GS_Splash || vtable_base == vtable_GS_GLLogo || vtable_base == vtable_GS_TrailerMovie)
        return APP_STATE_TITLE;

    // Screens that do not derive from gxMenu and therefore have no native
    // Up/Down focus: confirm dialogs respond to touches only (plus BACK,
    // which poll_keys() already sends), loading/post-race screens are
    // tap-to-continue.
    if (vtable_CPanel && vtable_base == vtable_CPanel)
        return APP_STATE_CPANEL;
    if ((vtable_GS_LoadMainMenu && vtable_base == vtable_GS_LoadMainMenu) ||
        (vtable_GS_LoadGame && vtable_base == vtable_GS_LoadGame) ||
        (vtable_GS_RaceSummary && vtable_base == vtable_GS_RaceSummary) ||
        (vtable_GS_EndRaceScreen && vtable_base == vtable_GS_EndRaceScreen))
        return APP_STATE_TOUCHMENU;
    if (vtable_GS_MainMenu && vtable_base == vtable_GS_MainMenu)
        return APP_STATE_MAINMENU;

    return APP_STATE_MENU;
}

static int s_fake_slot[FAKE_COUNT] = { -1, -1, -1, -1, -1, -1 };
static bool s_fake_down[FAKE_COUNT] = { false, false, false, false, false, false };
static int s_fake_x[FAKE_COUNT] = { 100, 700, 720, 50, 50, 400 };
static int s_fake_y[FAKE_COUNT] = { 240, 240, 400, 430, 50, 240 };

// Track fake touches to emit pressed/released
static bool s_fake_left_down = false;
static bool s_fake_right_down = false;
static bool s_kb_left_down = false;
static bool s_kb_right_down = false;
static bool s_fake_cross_down = false;

/*
 * Native gxMenu navigation state (see menu_native_update() below) and the
 * tap-point state for the screens that have no gxMenu focus.
 */
static int      s_tap_idx = 0;
static uint32_t s_tap_prev_lr = 0;
static bool     s_tap_touch_down = false;
static void nav_release_all(void); // defined with menu_native_update()
static bool s_fake_square_down = false;
static bool s_fake_start_down = false;
static bool s_fake_menu_tap_down = false;
static app_state_t s_prev_state = APP_STATE_UNKNOWN;

static void fake_touch_release(void *env, void *clazz, int idx) {
    if (idx < 0 || idx >= FAKE_COUNT)
        return;
    int slot = s_fake_slot[idx];
    if (slot >= 0 && slot < MAX_TOUCH_SLOTS) {
        if (s_released)
            s_released(env, clazz, s_fake_x[idx], s_fake_y[idx], slot);
        s_slots[slot].active = false;
    }
    s_fake_slot[idx] = -1;
    s_fake_down[idx] = false;
}

// Nitro (CROSS) is a one-shot burst the engine consumes on the very touch
// event that lands inside its button rect -- steering (LEFT/RIGHT) is a
// sustained hold. With only MAX_TOUCH_SLOTS=2 shared between up to 5 fake
// buttons, holding a turn (1 slot) plus the brake (SQUARE, the 2nd slot) --
// the exact moment a player wants to nitro out of a corner -- left CROSS
// with no free slot: fake_touch_set() silently dropped the press and the
// player had to mash it until a slot happened to free up. Evict whichever
// non-steering action (SQUARE/START) currently holds a slot so CROSS always
// gets one immediately; that held button just re-claims a slot the next
// frame one is free, same as if it had been briefly released.
static void fake_touch_evict_for(void *env, void *clazz, int idx) {
    for (int s = 0; s < MAX_TOUCH_SLOTS; s++)
        if (!s_slots[s].active)
            return; // a slot is already free, nothing to evict
    for (int other = 0; other < FAKE_COUNT; other++) {
        if (other == idx || other == FAKE_IDX_LEFT || other == FAKE_IDX_RIGHT)
            continue;
        if (s_fake_slot[other] >= 0) {
            l_info("input: nitro preempting fake idx %d for a free touch slot", other);
            fake_touch_release(env, clazz, other);
            return;
        }
    }
}

static void fake_touch_set(void *env, void *clazz, int idx, bool down, int x, int y) {
    if (idx < 0 || idx >= FAKE_COUNT)
        return;
    s_fake_x[idx] = x;
    s_fake_y[idx] = y;
    if (down == s_fake_down[idx] && (down == false || s_fake_slot[idx] >= 0))
        return;
    if (!down) {
        fake_touch_release(env, clazz, idx);
        return;
    }
    if (idx == FAKE_IDX_CROSS && s_fake_slot[idx] < 0)
        fake_touch_evict_for(env, clazz, idx);
    // Press: claim a free real slot so we can never collide with a live
    // finger tracked by poll_touch().
    if (s_fake_slot[idx] < 0) {
        for (int s = 0; s < MAX_TOUCH_SLOTS; s++) {
            if (!s_slots[s].active) {
                s_fake_slot[idx] = s;
                s_slots[s].active = true;
                s_slots[s].vita_id = FAKE_VITA_ID;
                s_slots[s].x = x;
                s_slots[s].y = y;
                break;
            }
        }
        if (s_fake_slot[idx] < 0)
            return; // both slots busy with real fingers -- retry next frame
    }
    s_fake_down[idx] = true;
    if (s_pressed)
        s_pressed(env, clazz, x, y, s_fake_slot[idx]);
}

static void input_release_all_fake(void *env, void *clazz) {
    for (int i = 0; i < FAKE_COUNT; i++) {
        if (s_fake_down[i] || s_fake_slot[i] >= 0)
            fake_touch_release(env, clazz, i);
    }
    // Key-emulating flags share storage with the touch flags below; make
    // sure a held DPAD key can't stick either.
    if (s_fake_left_down && s_key_up) s_key_up(env, clazz, 19);
    if (s_fake_right_down && s_key_up) s_key_up(env, clazz, 20);
    if (s_kb_left_down && s_key_up) s_key_up(env, clazz, 21);
    if (s_kb_right_down && s_key_up) s_key_up(env, clazz, 22);
    if (s_fake_cross_down && s_key_up) s_key_up(env, clazz, 23);
    s_fake_left_down = s_fake_right_down = s_fake_cross_down = false;
    s_kb_left_down = s_kb_right_down = false;
    nav_release_all(); // no stuck GamePad bits across a screen change
    s_tap_touch_down = false;
    s_tap_prev_lr = 0;
    s_tap_idx = 0;
    s_fake_square_down = s_fake_start_down = s_fake_menu_tap_down = false;
}

/*
 * "You Win / You Lose" banner right after the finish line: still GS_Run, with
 * Scene's end-of-race phase (Scene+0x64328) at 1. Scene::Update() (pseudo-C
 * case 1) leaves it when the GamePad key 0x10 is held, or on its own once the
 * phase timer (Scene+0x64324) passes Game+0x418 (logic fps, 25) * 10 frames.
 * GS_Run::Update() (.so+0xbaf80..0xbb01c) is what turns a tap into that key:
 * `if (CTouchScreen::s_mouseCount > 0) press+release 0x10`, after ignoring
 * the first 10 frames of the phase. On the Vita a tap never got the banner
 * to go away (GitHub report: "cannot be tapped, you must wait for it"), so
 * on a fresh tap / CROSS / START / CIRCLE we drive the exact same exit
 * ourselves: jump the timer past the engine's own timeout (the path that is
 * confirmed to work -- the banner does leave by itself) and press 0x10 like
 * GS_Run does (phase 2 only listens to the key). Single-player only -- the
 * multiplayer end-of-race sync has its own panel on top of this phase.
 */
#define GAME_OFF_GAMEPAD_MGR   0x1bc0
#define GAME_OFF_SCENE         0x1bc8
#define GAME_OFF_LOGIC_FPS     0x418
#define GAME_OFF_MULTIPLAYER   0x5f64
#define SCENE_OFF_END_TIMER    0x64324
#define SCENE_OFF_END_PHASE    0x64328
#define END_PHASE_INPUT_DELAY  10
#define GAMEPAD_KEY_SKIP       0x10

typedef void *(* fn_GetGamePad)(void *mgr, int idx);
typedef void (* fn_GamePadKey)(void *pad, int key);

static void race_end_try_skip(void) {
    static void **p_game = NULL;
    static fn_GetGamePad p_get_pad = NULL;
    static fn_GamePadKey p_key_pressed = NULL, p_key_released = NULL;
    if (!p_game) {
        p_game = (void **) so_symbol(&so_mod, "g_pMainGameClass");
        p_get_pad = (fn_GetGamePad) so_symbol(&so_mod, "_ZN14GamePadManager10GetGamePadEi");
        p_key_pressed = (fn_GamePadKey) so_symbol(&so_mod, "_ZN7GamePad18KeyboardKeyPressedEi");
        p_key_released = (fn_GamePadKey) so_symbol(&so_mod, "_ZN7GamePad19KeyboardKeyReleasedEi");
    }
    if (!p_game || !*p_game || !p_get_pad || !p_key_pressed || !p_key_released)
        return;

    uintptr_t game = (uintptr_t) *p_game;
    if (*(uint8_t *) (game + GAME_OFF_MULTIPLAYER))
        return;
    uintptr_t scene = *(uintptr_t *) (game + GAME_OFF_SCENE);
    if (!scene)
        return;
    int phase = *(int *) (scene + SCENE_OFF_END_PHASE);
    if (phase != 1 && phase != 2)
        return;
    int *timer = (int *) (scene + SCENE_OFF_END_TIMER);
    if (*timer < END_PHASE_INPUT_DELAY)
        return; // same grace period the engine gives itself

    if (phase == 1) {
        int limit = *(int *) (game + GAME_OFF_LOGIC_FPS) * 10;
        if (limit > 0 && *timer <= limit)
            *timer = limit + 1;
    }
    void *mgr = *(void **) (game + GAME_OFF_GAMEPAD_MGR);
    void *pad = mgr ? p_get_pad(mgr, 0) : NULL;
    if (pad) {
        p_key_pressed(pad, GAMEPAD_KEY_SKIP);
        p_key_released(pad, GAMEPAD_KEY_SKIP);
    }
    l_info("input: skipping end-of-race banner (phase %d)", phase);
}

static bool s_skip_btn_was_down = false;

/*
 * Native menu navigation: the Gameloft menus are gxMenu widgets with their
 * own focus. gxMenu::Update() reads the GamePad pressed-edge mask from
 * GamePadManager+8: bit 8 = OnMenuUp, bit 4 = OnMenuDown, bits 1/2 =
 * OnMenuLeft/Right (empty stubs in the base class), bit 0x100 = confirm
 * (DoAction on the selected item). OnMenuUp/Down move gxMenu+0x78 (the
 * selected index, skipping disabled rects) and RenderItem paints the
 * "selected" sprite frame for it -- that is the engine's own highlight
 * animation, exactly like a native Vita menu.
 *
 * No Android keycode produces bit 0x100 (Game::GetKeyMask), and in the
 * forced Touch Buttons scheme (control mode 0) InputKeyBoard drops keypad
 * keys anyway, so the edges are fed straight to the GamePad:
 * GamePad::KeyboardKeyPressed/Released (the same symbols race_end_try_skip
 * uses). KeyboardUpdateKeys turns the accumulated bits into a single
 * pressed edge per press; holding a direction repeats after a delay, the
 * usual D-pad behaviour. Cross is never repeated: one press, one confirm.
 */
#define NAV_UP    0
#define NAV_DOWN  1
#define NAV_LEFT  2
#define NAV_RIGHT 3
#define NAV_CROSS 4
#define NAV_COUNT 5
static const int s_nav_bits[NAV_COUNT] = { 0x08, 0x04, 0x01, 0x02, 0x100 };
static bool     s_nav_down[NAV_COUNT] = { false, false, false, false, false };
static uint64_t s_nav_repeat_at[NAV_COUNT] = { 0, 0, 0, 0, 0 };

#define NAV_REPEAT_DELAY 380000   // us before a held D-pad starts repeating
#define NAV_REPEAT_RATE    110000   // us between held D-pad steps

static void *nav_get_pad(void) {
    static void **p_game = NULL;
    static fn_GetGamePad p_get_pad = NULL;
    if (!p_game) {
        p_game = (void **) so_symbol(&so_mod, "g_pMainGameClass");
        p_get_pad = (fn_GetGamePad) so_symbol(&so_mod, "_ZN14GamePadManager10GetGamePadEi");
    }
    if (!p_game || !*p_game || !p_get_pad)
        return NULL;
    void *mgr = *(void **) ((uintptr_t) *p_game + GAME_OFF_GAMEPAD_MGR);
    return mgr ? p_get_pad(mgr, 0) : NULL;
}

static fn_GamePadKey nav_key_pressed_fn(void) {
    static fn_GamePadKey f = NULL;
    if (!f)
        f = (fn_GamePadKey) so_symbol(&so_mod, "_ZN7GamePad18KeyboardKeyPressedEi");
    return f;
}

static fn_GamePadKey nav_key_released_fn(void) {
    static fn_GamePadKey f = NULL;
    if (!f)
        f = (fn_GamePadKey) so_symbol(&so_mod, "_ZN7GamePad19KeyboardKeyReleasedEi");
    return f;
}

static void nav_release_all(void) {
    void *pad = nav_get_pad();
    fn_GamePadKey released = nav_key_released_fn();
    if (pad && released) {
        for (int i = 0; i < NAV_COUNT; i++)
            if (s_nav_down[i])
                released(pad, s_nav_bits[i]);
    }
    memset(s_nav_down, 0, sizeof(s_nav_down));
}

static void menu_native_update(void *state, const SceCtrlData *pad) {
    // A gxMenu resumed after a CPanel dialog comes back with its
    // selected index at -1 (GS_MainMenu::Resume). gxMenu::Update does
    // not validate it before the 0x100 confirm path reads tabla[-1],
    // which lands on a neighbouring table's last entry -- in the pause
    // menu that is "Salir del juego" instead of the marked item, and
    // the first touch only re-selects. Sanitize an out-of-range index
    // back to 0 (with +0xc8=-1, the same reset Resume itself does).
    if (state) {
        uint8_t *base = (uint8_t *) state;
        int idx = *(int *) (base + 0x78);
        int count = *(int *) (base + 0x84);
        if (count > 0 && count <= 64 && (idx < 0 || idx >= count)) {
            *(int *) (base + 0x78) = 0;
            *(int *) (base + 0xc8) = -1;
        }
    }
    void *gpad = nav_get_pad();
    fn_GamePadKey pressed = nav_key_pressed_fn();
    fn_GamePadKey released = nav_key_released_fn();
    if (!gpad || !pressed || !released)
        return;

    int dz = port_menu_deadzone_raw();
    int use_stick = port_menu_stick_dpad();
    bool down[NAV_COUNT];
    down[NAV_UP]    = (pad->buttons & SCE_CTRL_UP) != 0
                   || (use_stick && (int) pad->ly < 128 - dz);
    down[NAV_DOWN]  = (pad->buttons & SCE_CTRL_DOWN) != 0
                   || (use_stick && (int) pad->ly > 128 + dz);
    down[NAV_LEFT]  = (pad->buttons & SCE_CTRL_LEFT) != 0
                   || (use_stick && (int) pad->lx < 128 - dz);
    down[NAV_RIGHT] = (pad->buttons & SCE_CTRL_RIGHT) != 0
                   || (use_stick && (int) pad->lx > 128 + dz);
    down[NAV_CROSS] = (pad->buttons & SCE_CTRL_CROSS) != 0;

    uint64_t now = sceKernelGetProcessTimeWide();
    for (int i = 0; i < NAV_COUNT; i++) {
        if (down[i] && !s_nav_down[i]) {
            pressed(gpad, s_nav_bits[i]);
            s_nav_down[i] = true;
            s_nav_repeat_at[i] = now + NAV_REPEAT_DELAY;
        } else if (down[i] && i != NAV_CROSS && now >= s_nav_repeat_at[i]) {
            // Held direction: release+press again so the engine sees a
            // fresh edge (and moves one more item), at the repeat rate.
            released(gpad, s_nav_bits[i]);
            pressed(gpad, s_nav_bits[i]);
            s_nav_repeat_at[i] = now + NAV_REPEAT_RATE;
        } else if (!down[i] && s_nav_down[i]) {
            released(gpad, s_nav_bits[i]);
            s_nav_down[i] = false;
        }
    }
}

/*
 * GS_MainMenu spatial navigation. This screen's Up/Down focus cycle runs
 * over all 9 rects, but only the left/centre ones (ids 5..8) ever paint:
 * RenderItem highlights from gxMenu+0x78, while the right bar (ids 0..4)
 * is painted by RenderBar from +0x7c -- a field only DoBarAction writes,
 * and only as part of confirming. So the bar could never show focus.
 *
 * Layout (ids in the .so's mainMenuBarItems/mainMenuItems tables):
 *   right bar top->bottom: 0 Carrera Simple, 1 Historia, 2 Opciones,
 *                          3 Consigue mas juegos, 4 Multijug.
 *   bottom centre:         5 Carrera Rap.
 *   left column top->bottom: 7 GameLoft LIVE, 6 Info, 8 Salir
 * Movement: focus starts on the right bar; Left: bar -> 5 -> 8;
 * Right: left/centre -> 5 -> bar (last bar item); Up/Down walk within a
 * column, clamped at both ends.
 *
 * No direction bits are sent to the GamePad here (gxMenu::Update would
 * move +0x78 linearly on top of this). Instead the selection is poked
 * straight into the state every frame: SetSelectedItem writes +0x78,
 * and +0x7c carries the bar highlight. The one exception is the CROSS
 * edge frame for a bar item: +0x7c is cleared first, because
 * DoBarAction no-ops when +0x7c already equals the id -- clearing it is
 * what lets the confirm actually run (it then sets +0x7c itself for the
 * outro highlight).
 */
typedef void (*fn_SetSelectedItem)(void *self, int id);

static int  s_mm_sel = 0;         // Carrera Simple: focus starts on the right
static int  s_mm_last_right = 0;
static bool s_mm_dir_down[4] = { false, false, false, false }; // up/down/left/right
static uint64_t s_mm_repeat_at[4] = { 0, 0, 0, 0 };

static void mm_apply_dir(int dir) {
    int id = s_mm_sel;
    int next = id;
    if (id <= 4) { // right bar
        if (dir == 0 && id > 0) next = id - 1;       // up
        else if (dir == 1 && id < 4) next = id + 1;  // down
        else if (dir == 2) next = 5;                 // left -> Carrera Rap.
    } else if (id == 5) { // bottom centre
        if (dir == 2) next = 8;                      // left -> Salir
        else if (dir == 3) next = s_mm_last_right;   // right -> bar
    } else { // left column: 7 top, 6 middle, 8 bottom
        if (dir == 0) next = (id == 8) ? 6 : (id == 6) ? 7 : id; // up
        else if (dir == 1) next = (id == 7) ? 6 : (id == 6) ? 8 : id; // down
        else if (dir == 3) next = 5;                 // right -> Carrera Rap.
    }
    if (next != id) {
        s_mm_sel = next;
        if (next <= 4)
            s_mm_last_right = next;
        l_info("input: mainmenu focus -> id %d", next);
    }
}

static void mm_poke(void *state, bool for_confirm) {
    static fn_SetSelectedItem set_sel = NULL;
    static bool resolved = false;
    if (!resolved) {
        resolved = true;
        set_sel = (fn_SetSelectedItem) so_symbol(&so_mod, "_ZN11GS_MainMenu15SetSelectedItemEi");
    }
    if (set_sel)
        set_sel(state, s_mm_sel);
    else
        *(int *) ((uintptr_t) state + 0x78) = s_mm_sel;
    *(int *) ((uintptr_t) state + 0x7c) =
        (for_confirm || s_mm_sel > 4) ? -1 : s_mm_sel;
}

static void menu_mainmenu_update(void *state, const SceCtrlData *pad) {
    if (!state)
        return;
    int dz = port_menu_deadzone_raw();
    int use_stick = port_menu_stick_dpad();
    bool down[4];
    down[0] = (pad->buttons & SCE_CTRL_UP) != 0
           || (use_stick && (int) pad->ly < 128 - dz);
    down[1] = (pad->buttons & SCE_CTRL_DOWN) != 0
           || (use_stick && (int) pad->ly > 128 + dz);
    down[2] = (pad->buttons & SCE_CTRL_LEFT) != 0
           || (use_stick && (int) pad->lx < 128 - dz);
    down[3] = (pad->buttons & SCE_CTRL_RIGHT) != 0
           || (use_stick && (int) pad->lx > 128 + dz);
    bool cross_down = (pad->buttons & SCE_CTRL_CROSS) != 0;

    uint64_t now = sceKernelGetProcessTimeWide();
    for (int i = 0; i < 4; i++) {
        if (down[i] && !s_mm_dir_down[i]) {
            mm_apply_dir(i);
            s_mm_dir_down[i] = true;
            s_mm_repeat_at[i] = now + NAV_REPEAT_DELAY;
        } else if (down[i] && now >= s_mm_repeat_at[i]) {
            mm_apply_dir(i);
            s_mm_repeat_at[i] = now + NAV_REPEAT_RATE;
        } else if (!down[i] && s_mm_dir_down[i]) {
            s_mm_dir_down[i] = false;
        }
    }

    bool confirm_edge = cross_down && !s_nav_down[NAV_CROSS];
    if (confirm_edge) {
        mm_poke(state, true); // clear +0x7c so DoBarAction can run
        void *gpad = nav_get_pad();
        fn_GamePadKey pressed = nav_key_pressed_fn();
        if (gpad && pressed)
            pressed(gpad, 0x100);
        s_nav_down[NAV_CROSS] = true;
    } else if (!cross_down && s_nav_down[NAV_CROSS]) {
        void *gpad = nav_get_pad();
        fn_GamePadKey released = nav_key_released_fn();
        if (gpad && released)
            released(gpad, 0x100);
        s_nav_down[NAV_CROSS] = false;
    }

    // Re-assert every frame (Resume/outro reset +0x78/+0x7c to -1) --
    // except on the confirm frame, where +0x7c must stay cleared until
    // the engine consumes the 0x100 edge this same frame.
    if (!confirm_edge)
        mm_poke(state, false);
}

/*
 * CPanel confirm dialogs (Si/No...): no gxMenu focus, and the engine
 * activates on the FIRST touch event (press or release) whose coords
 * land inside a button -- a held finger dragged Sí->No cannot preview,
 * it fires on the press. So the mark is painted the engine's own
 * hover way instead: every frame, point CTouchScreen::s_tMouseX/Y at
 * the focused button, set CPanel+0x9d8 (finger down) and clear
 * Game+0x849c (the touch-event flag Update's hit-test reads), so the
 * hover bytes (+0x940/+0x984) light up without firing. CROSS then
 * confirms with a real synthetic touch press on that button (which
 * fires on the press, like a fingertip). Rects are read from the
 * CPanel object itself (RectEntry floats: Si +0x90c, No +0x950,
 * Aceptar +0x8c8, Cancelar +0x994; layout at +0x7c: 1=Si/No, 2=Cancelar,
 * 0/3=Aceptar), with estimated centres as fallback. CIRCLE still sends
 * BACK (keycode 4), CPanel's own cancel path.
 */
static int  s_cp_idx = 1; // 0 = left/Si, 1 = right/No (safe default)
static bool s_cp_cross_down = false;
static bool s_cp_prev_left = false, s_cp_prev_right = false;

static bool cp_rect_center(void *state, int off, int *cx, int *cy) {
    uint8_t *base = (uint8_t *) state;
    float x1 = *(float *) (base + off + 0x00);
    float y1 = *(float *) (base + off + 0x04);
    float x2 = *(float *) (base + off + 0x08);
    float y2 = *(float *) (base + off + 0x0c);
    if (x1 < 0 || y1 < 0 || x2 > 800 || y2 > 480 || x2 - x1 < 20 || y2 - y1 < 10)
        return false;
    *cx = (int) (x1 + x2) / 2;
    *cy = (int) (y1 + y2) / 2;
    return true;
}

static void menu_cpanel_update(void *state, const SceCtrlData *pad,
                               void *env, void *clazz) {
    if (!state)
        return;
    int layout = *(int *) ((uint8_t *) state + 0x7c);
    int cx[2] = { 270, 530 }, cy[2] = { 300, 300 };
    int nbtn = 2;
    if (layout == 1) {
        if (!cp_rect_center(state, 0x90c, &cx[0], &cy[0])) { cx[0] = 270; cy[0] = 300; }
        if (!cp_rect_center(state, 0x950, &cx[1], &cy[1])) { cx[1] = 530; cy[1] = 300; }
    } else {
        nbtn = 1;
        s_cp_idx = 0;
        int off = (layout == 2) ? 0x994 : 0x8c8;
        if (!cp_rect_center(state, off, &cx[0], &cy[0])) { cx[0] = 400; cy[0] = 300; }
        cy[1] = cy[0];
    }
    if (s_cp_idx < 0 || s_cp_idx >= nbtn)
        s_cp_idx = nbtn - 1;

    bool left_down = (pad->buttons & SCE_CTRL_LEFT) != 0;
    bool right_down = (pad->buttons & SCE_CTRL_RIGHT) != 0;
    if (nbtn == 2) {
        if (left_down && !s_cp_prev_left)
            s_cp_idx = 0;
        if (right_down && !s_cp_prev_right)
            s_cp_idx = 1;
    }
    s_cp_prev_left = left_down;
    s_cp_prev_right = right_down;

    bool cross_down = (pad->buttons & SCE_CTRL_CROSS) != 0;
    if (cross_down && !s_cp_cross_down) {
        // Confirm: a real synthetic press on the marked button.
        fake_touch_set(env, clazz, FAKE_IDX_MENU_TAP, true,
                       cx[s_cp_idx], cy[s_cp_idx]);
        s_fake_menu_tap_down = true;
    } else if (!cross_down && s_cp_cross_down) {
        fake_touch_set(env, clazz, FAKE_IDX_MENU_TAP, false,
                       cx[s_cp_idx], cy[s_cp_idx]);
        s_fake_menu_tap_down = false;
    }
    s_cp_cross_down = cross_down;
    if (cross_down && s_cp_cross_down)
        s_fake_menu_tap_down = s_fake_slot[FAKE_IDX_MENU_TAP] >= 0;

    // Paint the hover mark without firing: mouse coords at the focused
    // button, finger-down byte set, touch-event flag cleared. Runs
    // after any confirm press queued above is harmless (the press
    // event itself re-sets coords/flag during queue processing).
    static int16_t *p_mouse_x = NULL, *p_mouse_y = NULL;
    static bool resolved = false;
    if (!resolved) {
        resolved = true;
        p_mouse_x = (int16_t *) so_symbol(&so_mod, "_ZN12CTouchScreen9s_tMouseXE");
        p_mouse_y = (int16_t *) so_symbol(&so_mod, "_ZN12CTouchScreen9s_tMouseYE");
    }
    static void **p_game = NULL;
    if (!p_game)
        p_game = (void **) so_symbol(&so_mod, "g_pMainGameClass");
    if (p_mouse_x && p_mouse_y) {
        *p_mouse_x = (int16_t) cx[s_cp_idx];
        *p_mouse_y = (int16_t) cy[s_cp_idx];
    }
    *(uint8_t *) ((uint8_t *) state + 0x9d8) = 1;
    if (p_game && *p_game)
        *(int *) ((uintptr_t) *p_game + 0x849c) = 0;
}

/*
 * Screens with no gxMenu focus (loading screens,
 * post-race summary screens, the tap-anywhere title): keep a synthetic
 * finger down at a tap point while a confirm button is held, exactly
 * like a real fingertip. With more than one tap point (CPanel's two
 * buttons), D-pad Left/Right chooses between them.
 */
static void menu_tap_update(void *env, void *clazz, const SceCtrlData *pad,
                            uint32_t confirm_mask, const int *tap_xs,
                            int tap_count, int tap_y) {
    uint32_t lr = pad->buttons & (SCE_CTRL_LEFT | SCE_CTRL_RIGHT);
    if (tap_count > 1 && (lr & ~s_tap_prev_lr) != 0) {
        if (lr & SCE_CTRL_LEFT)
            s_tap_idx = (s_tap_idx + tap_count - 1) % tap_count;
        if (lr & SCE_CTRL_RIGHT)
            s_tap_idx = (s_tap_idx + 1) % tap_count;
    }
    s_tap_prev_lr = lr;
    if (s_tap_idx >= tap_count)
        s_tap_idx = 0;

    bool confirm = (pad->buttons & confirm_mask) != 0;
    fake_touch_set(env, clazz, FAKE_IDX_MENU_TAP, confirm,
                   tap_xs[s_tap_idx], tap_y);
    s_tap_touch_down = confirm && s_fake_slot[FAKE_IDX_MENU_TAP] >= 0;
}

/*
 * Generic spatial navigation for gxMenu screens whose Update() never
 * calls gxMenu::Update() (vehicle/location/Historia/options/girls/...):
 * there the D-pad bits and the 0x100 confirm edge are simply never read
 * (only BACK via CheckClearKey works). Instead, enumerate the menu's own
 * rect table from the state object (gxMenu+0x88, 0x18-byte entries:
 * id/acc/flags/x/y -- no w/h in the table), move the focus to the
 * nearest rect in the pressed direction, poke it into +0x78 (items) /
 * +0x7c (bar) every frame like the main-menu handler, and confirm by
 * calling the state's DoAction(id, 0) (vtable+0x3c) directly. Slider
 * rows are the "extra" rects past bar+items (3 per slider: left arrow,
 * right arrow, track); Left/Right on one adjusts the underlying setting
 * (volumes via CGameSettings setters, touch sensitivity via its field).
 * The girls gallery has no rects to speak of beyond Back; Left/Right
 * there synthesises a horizontal touch drag, which is how its Update()
 * advances photos (CTouchScreen s_tMouseDX).
 */
typedef void (*fn_DoAction)(void *self, int id, int param);
typedef void *(*fn_GetSettings)(void);
typedef int (*fn_GetVolume)(void *self);
typedef void (*fn_SetVolume)(void *self, int v);

#define GEN_MAX_RECTS 64

typedef struct {
    int id, acc, flags, x, y, frame;
} gen_rect;

static gen_rect s_gen_rects[GEN_MAX_RECTS];
static int s_gen_count = 0;
static int s_gen_bar = 0, s_gen_items = 0, s_gen_extras = 0;
static int s_gen_focus = -1;
static void *s_gen_prev_vtable = (void *) -1;
static bool s_gen_dir_down[4] = { false, false, false, false }; // up/down/left/right
static uint64_t s_gen_repeat_at[4] = { 0, 0, 0, 0 };
static bool s_gen_cross_down = false;
static bool s_gen_confirm_pending = false; // CROSS pressed during intro (+0x94!=1)
static int s_gal_phase = 0; // girls-gallery drag: 0 idle, 1 pressed, 2 moved
static int s_gal_dir = 0;

static bool gen_enumerate(void *state, bool log_rects) {
    uint8_t *base = (uint8_t *) state;
    gen_rect *table = *(gen_rect **) (base + 0x88);
    int count = *(int *) (base + 0x84);
    s_gen_bar = *(int *) (base + 0x8dc);
    s_gen_items = *(int *) (base + 0x8d8);
    s_gen_extras = *(int *) (base + 0x8f0);
    if (!table || count <= 0 || count > GEN_MAX_RECTS)
        return false;
    if (s_gen_bar < 0 || s_gen_items < 0 || s_gen_extras < 0 ||
        s_gen_bar + s_gen_items <= 0 || s_gen_bar + s_gen_items > GEN_MAX_RECTS)
        return false;

    s_gen_count = 0;
    for (int i = 0; i < count; i++) {
        gen_rect *e = &table[i];
        bool is_extra = i >= s_gen_bar + s_gen_items;
        if (!is_extra && e->id != i)
            continue; // table not (yet) describing this menu
        // Bar item 0 is placed at y=-60 (i*96-60, partially off-screen)
        // by Resume -- it is a real, reachable option (Eventos in
        // CareerMenu, Controles tab in Options), so allow y >= -96.
        if (e->x < 0 || e->x >= 800 || e->y < -96 || e->y >= 480)
            continue; // unplaced / not yet adjusted (extras before first render)
        gen_rect *r = &s_gen_rects[s_gen_count++];
        r->id = i;
        r->acc = e->acc;
        r->flags = e->flags;
        r->x = e->x;
        r->y = e->y;
        r->frame = e->frame;
        if (log_rects)
            l_info("input: genrect[%d] id=%d acc=0x%x flags=0x%x x=%d y=%d %s",
                   s_gen_count - 1, r->id, r->acc, r->flags, r->x, r->y,
                   is_extra ? "(extra)" : (i < s_gen_bar ? "(bar)" : "(item)"));
    }
    return s_gen_count > 0;
}

static gen_rect *gen_find(int id) {
    for (int i = 0; i < s_gen_count; i++)
        if (s_gen_rects[i].id == id)
            return &s_gen_rects[i];
    return NULL;
}

static bool gen_candidate(gen_rect *r) {
    return (r->flags & 0x2000000) == 0; // same disabled bit gxMenu::OnMenuUp skips
}

static void gen_reset_focus(void) {
    s_gen_focus = -1;
    // Main action first (Correr / Sig. / Eligeme: acc 0x4ba) -- the
    // button the engine itself highlights by default on these screens.
    for (int i = 0; i < s_gen_count; i++)
        if (s_gen_rects[i].acc == 0x4ba && gen_candidate(&s_gen_rects[i])) {
            s_gen_focus = s_gen_rects[i].id;
            break;
        }
    if (s_gen_focus < 0 && s_gen_bar > 0) {
        gen_rect *r = gen_find(0);
        if (r && gen_candidate(r))
            s_gen_focus = 0;
    }
    if (s_gen_focus < 0) {
        for (int i = 0; i < s_gen_count; i++)
            if (gen_candidate(&s_gen_rects[i])) {
                s_gen_focus = s_gen_rects[i].id;
                break;
            }
    }
}

static bool gen_in_slider(int id, int *out_idx) {
    int base = s_gen_bar + s_gen_items;
    if (s_gen_extras > 0 && id >= base && id < base + s_gen_extras) {
        if (out_idx) *out_idx = (id - base) / 3;
        return true;
    }
    return false;
}

static void *gen_settings(void) {
    static fn_GetSettings get_inst = NULL;
    static bool resolved = false;
    if (!resolved) {
        resolved = true;
        get_inst = (fn_GetSettings) so_symbol(&so_mod,
            "_ZN10CSingletonI13CGameSettingsE11GetInstanceEv");
    }
    return get_inst ? get_inst() : NULL;
}

static bool gen_is_sound_menu(void *vtable_base) {
    static void *vt = NULL;
    static bool resolved = false;
    if (!resolved) {
        resolved = true;
        vt = (void *) so_symbol(&so_mod, "_ZTV26GS_SoundOptionsControlMenu");
    }
    return vt && vtable_base == vt;
}

static bool gen_is_gallery(void *vtable_base) {
    static void *vt = NULL;
    static bool resolved = false;
    if (!resolved) {
        resolved = true;
        vt = (void *) so_symbol(&so_mod, "_ZTV15GS_GirlsGallery");
    }
    return vt && vtable_base == vt;
}

static bool gen_is_ingame_menu(void *vtable_base) {
    static void *vt = NULL;
    static bool resolved = false;
    if (!resolved) {
        resolved = true;
        vt = (void *) so_symbol(&so_mod, "_ZTV13GS_IngameMenu");
    }
    return vt && vtable_base == vt;
}

static void gen_slider_step(int idx, int delta, void *vtable_base) {
    void *settings = gen_settings();
    if (!settings)
        return;
    if (gen_is_sound_menu(vtable_base)) {
        static const char *get_names[4] = {
            "_ZN13CGameSettings15GetMasterVolumeEv",
            "_ZN13CGameSettings14GetSoundVolumeEv",
            "_ZN13CGameSettings14GetMusicVolumeEv",
            "_ZN13CGameSettings15GetEngineVolumeEv",
        };
        static const char *set_names[4] = {
            "_ZN13CGameSettings15SetMasterVolumeEi",
            "_ZN13CGameSettings14SetSoundVolumeEi",
            "_ZN13CGameSettings14SetMusicVolumeEi",
            "_ZN13CGameSettings15SetEngineVolumeEi",
        };
        static fn_GetVolume gets[4] = { NULL, NULL, NULL, NULL };
        static fn_SetVolume sets[4] = { NULL, NULL, NULL, NULL };
        static bool resolved = false;
        if (!resolved) {
            resolved = true;
            for (int i = 0; i < 4; i++) {
                gets[i] = (fn_GetVolume) so_symbol(&so_mod, get_names[i]);
                sets[i] = (fn_SetVolume) so_symbol(&so_mod, set_names[i]);
            }
        }
        if (idx < 0 || idx > 3 || !gets[idx] || !sets[idx])
            return;
        int v = gets[idx](settings) + delta;
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        sets[idx](settings, v);
        l_info("input: sound slider %d -> %d", idx, v);
    } else {
        // GS_CarOptionsControlMenu sensitivity: raw field, range 50..150.
        int *field = (int *) ((uint8_t *) settings + 0x20);
        int v = *field + delta;
        if (v < 50) v = 50;
        if (v > 150) v = 150;
        *field = v;
        l_info("input: sensitivity -> %d", v);
    }
}

static void gen_apply_dir(int dir) {
    gen_rect *cur = gen_find(s_gen_focus);
    if (!cur) {
        gen_reset_focus();
        return;
    }
    int best = -1, best_score = 0x7fffffff;
    for (int i = 0; i < s_gen_count; i++) {
        gen_rect *r = &s_gen_rects[i];
        if (r->id == s_gen_focus || !gen_candidate(r))
            continue;
        int dx = r->x - cur->x, dy = r->y - cur->y;
        int primary, perp;
        if (dir == 0)      { primary = -dy; perp = dx < 0 ? -dx : dx; }
        else if (dir == 1) { primary = dy;  perp = dx < 0 ? -dx : dx; }
        else if (dir == 2) { primary = -dx; perp = dy < 0 ? -dy : dy; }
        else               { primary = dx;  perp = dy < 0 ? -dy : dy; }
        if (primary <= 2)
            continue;
        int score = primary + 2 * perp;
        if (score < best_score) {
            best_score = score;
            best = r->id;
        }
    }
    if (best >= 0) {
        s_gen_focus = best;
        s_gen_confirm_pending = false; // changed my mind before it fired
        l_info("input: genmenu focus -> id %d (dir %d)", best, dir);
    }
}

static void gen_poke(void *state, bool for_confirm) {
    uint8_t *base = (uint8_t *) state;
    *(int *) (base + 0x78) = s_gen_focus;
    if (for_confirm)
        *(int *) (base + 0x7c) = -1; // let DoBarAction run (see mm_poke)
    else
        *(int *) (base + 0x7c) = (s_gen_focus >= 0 && s_gen_focus < s_gen_bar)
                                   ? s_gen_focus : -1;
}

static bool menu_generic_update(void *state, void *vtable_base,
                                const SceCtrlData *pad, void *env, void *clazz) {
    if (!state || gen_is_ingame_menu(vtable_base))
        return false;

    bool entered = vtable_base != s_gen_prev_vtable;
    if (entered) {
        s_gen_prev_vtable = vtable_base;
        s_gen_focus = -1;
        s_gen_cross_down = false;
        s_gen_confirm_pending = false;
        s_gal_phase = 0;
        memset(s_gen_dir_down, 0, sizeof(s_gen_dir_down));
        l_info("input: generic menu entered (vtable %p)", vtable_base);
    }
    if (!gen_enumerate(state, entered)) {
        // GS_StatisticsMenu never places its bar rects in the runtime
        // table (x/y stay -1), so enumeration always fails there --
        // fall back to the right-column layout from its screenshot.
        static void *vt_stats = NULL;
        static bool resolved_stats = false;
        if (!resolved_stats) {
            resolved_stats = true;
            vt_stats = (void *) so_symbol(&so_mod, "_ZTV17GS_StatisticsMenu");
        }
        if (!vt_stats || vtable_base != vt_stats)
            return false;
        s_gen_bar = 3; s_gen_items = 0; s_gen_extras = 0;
        s_gen_count = 3;
        s_gen_rects[0] = (gen_rect) { 0, 0x53b, 0, 725, 66, 0 };
        s_gen_rects[1] = (gen_rect) { 1, 0x5ce, 0, 725, 154, 0 };
        s_gen_rects[2] = (gen_rect) { 2, 0x4b9, 0, 725, 419, 0 };
        if (entered)
            l_info("input: genrect statistics fallback rects (table unplaced)");
    }
    bool focus_found = s_gen_focus >= 0 && gen_find(s_gen_focus) != NULL;
    if (s_gen_focus < 0) {
        gen_reset_focus();
        focus_found = s_gen_focus >= 0;
    }
    // Focused rect temporarily unplaced (mid-transition): wait this
    // frame instead of resetting -- a reset here is what made the
    // focus jump back to the first option in Options.
    if (!focus_found)
        return true;
    if (s_gen_focus < 0)
        return false;

    bool gallery = gen_is_gallery(vtable_base);

    // Girls gallery photo paging: synthesised horizontal drag.
    if (s_gal_phase == 1) {
        int slot = s_fake_slot[FAKE_IDX_MENU_TAP];
        int nx = 400 + (s_gal_dir == 3 ? 120 : -120);
        if (slot >= 0 && s_moved)
            s_moved(env, clazz, nx, 240, slot);
        s_gal_phase = 2;
    } else if (s_gal_phase == 2) {
        fake_touch_set(env, clazz, FAKE_IDX_MENU_TAP, false, 400, 240);
        s_gal_phase = 0;
    }

    int dz = port_menu_deadzone_raw();
    int use_stick = port_menu_stick_dpad();
    bool down[4];
    down[0] = (pad->buttons & SCE_CTRL_UP) != 0
           || (use_stick && (int) pad->ly < 128 - dz);
    down[1] = (pad->buttons & SCE_CTRL_DOWN) != 0
           || (use_stick && (int) pad->ly > 128 + dz);
    down[2] = (pad->buttons & SCE_CTRL_LEFT) != 0
           || (use_stick && (int) pad->lx < 128 - dz);
    down[3] = (pad->buttons & SCE_CTRL_RIGHT) != 0
           || (use_stick && (int) pad->lx > 128 + dz);
    bool cross_down = (pad->buttons & SCE_CTRL_CROSS) != 0;

    uint64_t now = sceKernelGetProcessTimeWide();
    for (int i = 0; i < 4; i++) {
        bool edge = down[i] && !s_gen_dir_down[i];
        bool repeat = down[i] && s_gen_dir_down[i] && now >= s_gen_repeat_at[i];
        if (edge || repeat) {
            int sidx;
            if (gallery && (i == 2 || i == 3)) {
                if (edge && s_gal_phase == 0) {
                    fake_touch_set(env, clazz, FAKE_IDX_MENU_TAP, true, 400, 240);
                    s_gal_dir = i;
                    s_gal_phase = 1;
                }
            } else if (gen_in_slider(s_gen_focus, &sidx) && (i == 2 || i == 3)) {
                gen_slider_step(sidx, i == 2 ? -5 : 5, vtable_base);
            } else {
                gen_apply_dir(i);
            }
            if (edge)
                s_gen_repeat_at[i] = now + NAV_REPEAT_DELAY;
            else
                s_gen_repeat_at[i] = now + NAV_REPEAT_RATE;
        }
        if (down[i])
            s_gen_dir_down[i] = true;
        else
            s_gen_dir_down[i] = false;
    }

    bool confirm_edge = cross_down && !s_gen_cross_down;
    if (confirm_edge && *(int *) ((uint8_t *) state + 0x94) != 1) {
        // Pressed during the intro animation: the engine would ignore
        // it, so remember it and fire as soon as the menu is idle.
        s_gen_confirm_pending = true;
        l_info("input: genmenu confirm deferred, +0x94=%d",
               *(int *) ((uint8_t *) state + 0x94));
    }
    bool confirm_now = confirm_edge || (s_gen_confirm_pending &&
                       *(int *) ((uint8_t *) state + 0x94) == 1);
    if (confirm_now && *(int *) ((uint8_t *) state + 0x94) == 1) {
        s_gen_confirm_pending = false;
        gen_poke(state, true);
        void **vt = *(void ***) state;
        fn_DoAction do_action = (fn_DoAction) vt[0x3c / 4];
        l_info("input: genmenu confirm DoAction(id=%d)", s_gen_focus);
        do_action(state, s_gen_focus, 0);
    }
    s_gen_cross_down = cross_down;

    if (!confirm_now)
        gen_poke(state, false);
    return true;
}

static void *s_prev_vtable = (void*)-1; // -1: never logged yet, distinct from a real NULL/unknown

static void poll_keys(void * env, void * clazz) {
    SceCtrlData pad;
    if (sceCtrlPeekBufferPositive(0, &pad, 1) < 0)
        return;

    void *vtable_base = NULL;
    void *state_obj = NULL;
    app_state_t state = get_current_app_state(&vtable_base, &state_obj);
    if (vtable_base != s_prev_vtable) {
        l_info("input: game state vtable now %p (bucket %d)", vtable_base, (int) state);
        s_prev_vtable = vtable_base;
    }
    if (state != s_prev_state) {
        // INGAME<->MENU<->TITLE reuse the same s_fake_* flags with different
        // meanings; a button held across the transition would otherwise leave
        // a touch pressed (or key down) that is never released, and the engine
        // treats that slot as a stuck finger -- post-race screens then see
        // every fresh tap as a move of the ghost finger and never advance.
        l_info("input: state %d -> %d", (int) s_prev_state, (int) state);
        input_release_all_fake(env, clazz);
        memset(s_mm_dir_down, 0, sizeof(s_mm_dir_down));
        memset(s_gen_dir_down, 0, sizeof(s_gen_dir_down));
        s_gen_cross_down = false;
        s_gal_phase = 0;
        if (state == APP_STATE_MAINMENU) {
            // Focus always starts on the right bar (Carrera Simple).
            s_mm_sel = 0;
            s_mm_last_right = 0;
        }
        if (state == APP_STATE_CPANEL) {
            s_cp_idx = 1; // No: the safe default
            s_cp_cross_down = false;
            s_cp_prev_left = s_cp_prev_right = false;
        }
        s_prev_state = state;
    }

    if (state == APP_STATE_INGAME) {
        int dz = port_menu_deadzone_raw();
        int use_stick = port_menu_stick_dpad();
        bool left_down = (pad.buttons & port_menu_binding(0)) != 0 || (use_stick && ((int)pad.lx < 128 - dz));
        bool right_down = (pad.buttons & port_menu_binding(1)) != 0 || (use_stick && ((int)pad.lx > 128 + dz));
        bool cross_down = (pad.buttons & port_menu_binding(2)) != 0;
        bool square_down = (pad.buttons & port_menu_binding(3)) != 0;
        bool start_down = (pad.buttons & port_menu_binding(4)) != 0;

        fake_touch_set(env, clazz, FAKE_IDX_LEFT, left_down, 100, 240);
        fake_touch_set(env, clazz, FAKE_IDX_RIGHT, right_down, 700, 240);
        fake_touch_set(env, clazz, FAKE_IDX_CROSS, cross_down, 715, 380);
        fake_touch_set(env, clazz, FAKE_IDX_SQUARE, square_down, 50, 430);
        fake_touch_set(env, clazz, FAKE_IDX_START, start_down, 50, 50);
        s_touch_buttons_visible = vita_menu_get_config()->vbuttons_visible != 0;
        s_fake_left_down = left_down;
        s_fake_right_down = right_down;
        s_fake_cross_down = cross_down;
        s_fake_square_down = square_down;
        s_fake_start_down = start_down;

        bool skip_btn_down = (pad.buttons & (SCE_CTRL_CROSS | SCE_CTRL_START | SCE_CTRL_CIRCLE)) != 0;
        if (s_real_touch_pressed || (skip_btn_down && !s_skip_btn_was_down))
            race_end_try_skip();
        s_skip_btn_was_down = skip_btn_down;

    } else if (state == APP_STATE_MAINMENU) {
        // Two-column main menu: spatial navigation poked into the state
        // (see menu_mainmenu_update). No direction bits are sent.
        menu_mainmenu_update(state_obj, &pad);
        s_fake_menu_tap_down = false;

    } else if (state == APP_STATE_MENU) {
        // gxMenu screens. Most never call gxMenu::Update() (only BACK
        // reaches them), so those get the generic spatial layer
        // (rect enumeration + direct DoAction); the pause menu and any
        // screen whose rect table fails validation keep the native
        // GamePad-edge path.
        if (!menu_generic_update(state_obj, vtable_base, &pad, env, clazz))
            menu_native_update(state_obj, &pad);
        s_fake_menu_tap_down = false;

    } else if (state == APP_STATE_CPANEL) {
        // Confirm dialog: Left/Right marks Si/No (engine hover paint,
        // no activation), Cross confirms the marked button. Circle
        // (below) still sends BACK, CPanel's own cancel path.
        menu_cpanel_update(state_obj, &pad, env, clazz);

    } else if (state == APP_STATE_TOUCHMENU) {
        // Loading / post-race screens: tap anywhere to continue.
        static const int xs[1] = { 400 };
        menu_tap_update(env, clazz, &pad, SCE_CTRL_CROSS, xs, 1, 240);
        s_fake_menu_tap_down = s_tap_touch_down;

    } else {
        // TITLE (and UNKNOWN, pre-first-state): tap anywhere. Every face
        // button confirms, like a fingertip on the title screen.
        static const int xs[1] = { 400 };
        menu_tap_update(env, clazz, &pad,
                        SCE_CTRL_CROSS | SCE_CTRL_SQUARE |
                        SCE_CTRL_TRIANGLE | SCE_CTRL_START, xs, 1, 240);
        s_fake_menu_tap_down = s_tap_touch_down;
    }

    bool circle_down = state != APP_STATE_INGAME && (pad.buttons & SCE_CTRL_CIRCLE) != 0;
    if (circle_down != s_circle_was_down) {
        s_circle_was_down = circle_down;
        if (circle_down && s_key_down) s_key_down(env, clazz, 4 /* KEYCODE_BACK */);
        else if (!circle_down && s_key_up) s_key_up(env, clazz, 4 /* KEYCODE_BACK */);
    }
}

void input_poll(void * env, void * clazz) {
    SceCtrlData pad;
    SceTouchData touch;
    memset(&pad, 0, sizeof(pad));
    memset(&touch, 0, sizeof(touch));
    sceCtrlPeekBufferPositive(0, &pad, 1);
    if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &touch, 1) < 1)
        touch.reportNum = 0;
    if (vita_menu_tick(&pad, &touch)) {
        input_release_all_fake(env, clazz); // also releases any held menu focus keys
        return;
    }
    s_real_touch_pressed = false;
    poll_touch(env, clazz);
    poll_keys(env, clazz);
}

int input_in_race(void) {
    return s_prev_state == APP_STATE_INGAME;
}

int input_touch_buttons_visible(void) {
    return s_touch_buttons_visible;
}


