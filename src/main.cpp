// Director Mode: fh2mod_init, the start-up thread, and the session: the director's frame, its tabs and its global
// buttons. Owner: spine (SPEC.txt section 17). What it does: SPEC.txt sections 4, 6 and 14.
//
// fh2mod_init registers first (offline_only = 1: from the FH2MP launcher register_mod returns NULL and nothing else
// happens, unless the player switched "Load when playing online" on: then adapter_init_online only says it's off, on
// the title screen and its key, 0.1.6), refuses below API 9, then hands everything else to adapter_init (the logs, the ini and
// the kept work, the HUD layer, the rows, pages and hotkeys, the notice, the save snapshot) and starts the worker
// thread, which waits for the game's code (no hook before wait_for_code returns), runs the gate's start-up checks
// (wherever the game is mapped: 1.0 dropped D4's 0x140000000 rule for Proton and Wine) and starts the ledger.
//
// The session runs once a tick on the game thread, after the ledger (hooks\tick.inc), inside a guard of its own.
// Other threads only post request bits (session_request).
#include "director.hpp"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace dm {
namespace {

// ---- requests from other threads --------------------------------------------------------------------------------------

std::atomic<uint32_t> g_req{0};
std::atomic<uint64_t> g_req_toggle_ms{0}; // when the last REQ_TOGGLE came

// ---- the session's state (game thread) --------------------------------------------------------------------------------

bool g_off;  // the session's own frame faulted: it refuses to open for the rest of the session (REFUSE_OFF)
bool g_dead; // ... and faulted again in its reduced frame: it does nothing at all now
int g_tab = TAB_RECIPES;
bool g_bar_hidden, g_card;
uint32_t g_tab_hold_mask;
bool g_tab_busy;
bool g_play_from_scene;
int g_own_plays; // the player's own shot has stopped playing this often this launch with Tools: Basic (TIP_LENS_KEYS)
int g_last_mode = MODE_OFF;
bool g_first_open; // the next OPEN tick is the first one
// The game's car cameras by index (view 0's, read off the gate trace): the game draws the car for the one that's on, so
// from 2, 3 and 4 only part of it (the cockpit, the hood, nothing).
constexpr int kChaseCam = 1;
const char* const kCarCam[5] = {"near chase", "far chase", "cockpit", "hood", "bumper"};
int g_cam_back = -1; // 0.3.5: the player's own camera (2-4) to put back on the way out, with kChaseCam underneath; -1 none
uint64_t g_last_ms;
uint64_t g_input_ms; // the last tick with any (gated) input: the faded playing bar comes back
uint64_t g_n;
CarPose g_car_good; // the last good car

// The chord and the hotkey (SPEC 5.5).
uint64_t g_chord_edge_ms;
uint64_t g_toggle_pending_ms; // a REQ_TOGGLE waiting up to 100 ms for the tick's own chord edge

// Opening (SPEC 4.2).
uint64_t g_last_verdict_ms;
bool g_confirm;
void* g_cf_car;
void* g_cf_dyn;
uint32_t g_cf_gen, g_cf_track;
V3 g_cf_pos;
double g_cf_mps;
uint64_t g_cf_ms;
uint64_t g_open_rb_ms; // for 4.4's camera fix

// The layer's status while open (SPEC 4.5).
uint64_t g_offscreen_since;
bool g_seen_shown;
int g_close_tip = -1; // a TipId to post once the mode has closed
// The Mods page's actions, pressed in the pause menu: their tip card is posted once the mode is closed, and waits
// there for the game's HUD (0.1.4: the page itself can't change while it's on screen).
bool g_page_card, g_tour_card;
std::atomic<uint32_t> g_opens{0}; // session_opens(): the Mods page's rows say "Done" until this moves on

// The kept work (SPEC 4.6).
Shot g_saved_shot;
SceneValues g_saved_scene;
Progress g_saved_progress;
bool g_saved_once;
uint64_t g_last_save_ms;

const char* const kTabName[TAB_COUNT] = {"RECIPES", "SHOT", "SCENE", "TAKES", "SAVED", "LENS"};

// SAVED's Y (1.0): the slot's shot and scene stand in for the player's own while SHOT's playing screen plays it.
int g_play_slot;         // the slot playing, 1-based; 0 none
Shot g_own_shot;         // the player's own, put back when it ends
SceneValues g_own_scene;
bool g_own_scene_owed;   // a pause stopped it: the player's scene goes back once the mode is open again

// Action (1.0; S5): hold Y (Ctrl+Enter) where Y plays. 3-2-1 with the camera on the shot's first pose and only the
// countdown on screen, then the shot plays with nothing of Director Mode's on screen, for capture software. The
// game's own letterbox bars don't exist (FEASIBILITY.txt 0.A), so there are none.
enum { ACT_NONE, ACT_COUNTDOWN, ACT_PLAYING };
int g_action;
uint64_t g_action_t0;
int g_action_from; // the tab it started on
constexpr uint64_t kActionCountMs = 3000;

// Watching a saved slot (1.0): the title screen's list and MODS > Saved cinematics (session_watch).
std::atomic<int> g_watch_req{0}; // posted with REQ_WATCH
int g_watch_slot;                // waiting to play (1-based), 0 none
bool g_watch_auto;               // this opening was Director Mode's own, to watch: it leaves when the slot ends
bool g_watch_said;               // "Stop the car to watch slot N" was posted for this one
uint64_t g_watch_rest_ms;        // since when the car has stood still
int g_close_tip_a;               // g_close_tip's number
const char* g_open_src = "?";    // what opened it, for the session notes (1.0)

// 1.0: Director Mode's own frame time and the game's frame rate while the mode is open, once a minute, to
// DirectorMode.log and the session notes, so reports from low-end PCs carry numbers.
struct Perf {
    uint64_t t0;
    uint32_t frames;
    double sum_us, max_us;
};
Perf g_perf;
void perf_note(double us) {
    if (mode() != MODE_OPEN) {
        g_perf = Perf{};
        return;
    }
    const uint64_t now = now_ms();
    if (!g_perf.t0) g_perf.t0 = now;
    ++g_perf.frames;
    g_perf.sum_us += us;
    if (us > g_perf.max_us) g_perf.max_us = us;
    if (now - g_perf.t0 < 60000) return;
    const double secs = (now - g_perf.t0) / 1000.0;
    const double avg  = g_perf.sum_us / g_perf.frames / 1000.0;
    const double fps  = g_perf.frames / secs;
    log_own("Director Mode's frame over the last minute open: %.3f ms on average, %.3f ms at most; the game ran %.0f "
            "frames a second.",
            avg, g_perf.max_us / 1000.0, fps);
    notes_event("Frame times over the last minute: Director Mode %.2f ms on average (%.2f ms at most); the game %.0f "
                "frames a second.",
                avg, g_perf.max_us / 1000.0, fps);
    g_perf = Perf{};
}

bool tab_shown(int t) {
    int shown[TAB_COUNT];
    const int n = tabs_shown(shown);
    for (int i = 0; i < n; ++i)
        if (shown[i] == t) return true;
    return false;
}
// LB / RB: the tab before or after this one in the bar's order, wrapping round.
int tab_step(int t, int dir) {
    int shown[TAB_COUNT];
    const int n = tabs_shown(shown);
    int i       = 0;
    while (i < n && shown[i] != t) ++i;
    if (i == n) return shown[0];
    return shown[(i + n + dir) % n];
}

// The player's own shot and scene back after a slot played. `open`: the mode is open, so the scene goes back through
// the levers now; while away (a pause) it goes back when the mode opens again; once closed only the rows' values do.
void end_slot_play(int how) {
    enum { OPEN_NOW, AWAY, CLOSED };
    if (!g_play_slot && !(how != AWAY && g_own_scene_owed)) return;
    if (g_play_slot) {
        log_line("SAVED: slot %d stopped playing; your own shot%s back.", g_play_slot,
                 how == OPEN_NOW ? " and scene are" : how == AWAY ? " is (the scene when the game carries on)" : " is");
        shot_load(g_own_shot);
    }
    g_play_slot = 0;
    if (how == OPEN_NOW) {
        scene_set(g_own_scene, "back to yours after a saved slot");
        g_own_scene_owed = false;
    } else if (how == AWAY) g_own_scene_owed = true;
    else {
        scene_load(g_own_scene);
        g_own_scene_owed = false;
    }
}

bool window_in_front() {
    HWND w    = GetForegroundWindow();
    DWORD pid = 0;
    if (w) GetWindowThreadProcessId(w, &pid);
    return pid == GetCurrentProcessId();
}

// ---- small pieces of the frame -----------------------------------------------------------------------------------------

void refuse(Refusal v) {
    if (v == REFUSE_PAUSED || v == REFUSE_PHOTO || v == REFUSE_NO_HUD) return; // logged only: no tip over a menu
    tip_post(TIP_REFUSE, v);
}

void save_if_changed(uint64_t now, bool force) {
    if (g_play_slot || g_own_scene_owed) return; // a saved slot stands in for the player's own shot or scene
    const Shot& s           = shot_get();
    const SceneValues& sc   = scene_get();
    const Progress& p       = progress();
    const bool changed = !g_saved_once || std::memcmp(&s, &g_saved_shot, sizeof s) != 0 ||
                         std::memcmp(&sc, &g_saved_scene, sizeof sc) != 0 ||
                         std::memcmp(&p, &g_saved_progress, sizeof p) != 0;
    if (!changed) return;
    if (!force && g_saved_once && now - g_last_save_ms < 2000) return;
    store_save_work();
    g_saved_shot     = s;
    g_saved_scene    = sc;
    g_saved_progress = p;
    g_saved_once     = true;
    g_last_save_ms   = now;
}

// Action's countdown for the shot (slot 0) or a saved slot (1-based), which stands in for the player's own from the
// countdown on. False, with a refusal on the card, if there's nothing to play.
bool action_begin(const Frame& f, int slot) {
    const SlotInfo* sl = slot > 0 ? &saved_slot(slot - 1) : nullptr;
    const Shot& sh     = sl ? sl->shot : shot_get();
    if (sl && !sl->used) {
        tip_post(TIP_SLOT_EMPTY, slot);
        return false;
    }
    if (sh.count < 2) {
        tip_post(TIP_PLAY_REFUSED, static_cast<int>(sh.count));
        return false;
    }
    if (sl) {
        g_own_shot  = shot_get();
        g_own_scene = scene_get();
        g_play_slot = slot;
        shot_load(sl->shot);
        SceneValues v = sl->scene;
        v.speed       = 0;
        v.leave       = g_own_scene.leave;
        scene_set(v, "a saved slot's scene");
    }
    g_action      = ACT_COUNTDOWN;
    g_action_t0   = f.now_ms;
    g_action_from = sl ? TAB_SAVED : g_tab;
    input_reset();
    log_line("Action: 3-2-1 for %s.", sl ? "a saved slot" : "the shot");
    notes_count(NC_ACTION);
    notes_event("Action for %s.", sl ? "a saved slot" : "the shot");
    return true;
}

void switch_tab(int t, const Frame& f) {
    if (t == g_tab) return;
    input_reset();
    if (g_tab == TAB_SHOT && shot_play_state() != PLAY_NONE) shot_stop(); // the old tab stops what it plays
    if (g_tab == TAB_TAKES) takes_stop("another tab was chosen");
    end_slot_play(0);
    g_action          = ACT_NONE;
    g_play_from_scene = false;
    const bool from_lens = g_tab == TAB_LENS;
    g_tab             = t;
    notes_event("Went to %s.", kTabName[t]);
    g_tab_hold_mask   = 0;
    g_tab_busy        = false;
    if (t == TAB_RECIPES) recipes_enter(f);
    else if (t == TAB_SHOT) shot_enter(f, from_lens);
    else if (t == TAB_SAVED) saved_enter(f);
    else if (t == TAB_LENS) lens_enter(f);
    else if (t == TAB_TAKES) takes_enter(f);
    else scene_enter(f);
}

// What happens when the mode changes, whoever changed it (the ledger in its tick, or this frame's own calls).
void note_mode(int m, uint64_t now) {
    const int was = g_last_mode;
    if (m == was) return;
    g_last_mode = m;
    if (m == MODE_OPEN && was == MODE_OPENING) g_first_open = true;
    // 0.3.5: the player's own car camera goes back as the leave begins, while the override still covers the switch; a
    // close that came another way puts it back here, as a cut. Left alone if the camera isn't the one put underneath.
    if (m == MODE_LEAVING || m == MODE_IDLE) ops_detail(false); // ... and the car's driving detail, the same way
    if (g_cam_back >= 0 && (m == MODE_LEAVING || m == MODE_IDLE)) {
        if (ops_cam_index() == kChaseCam && ops_set_cam_index(g_cam_back))
            log_line("Director Mode put your %s camera back.", kCarCam[g_cam_back]);
        else
            log_line("Director Mode couldn't put your %s camera back, so the game is on its far chase camera: RB "
                     "changes it.",
                     kCarCam[g_cam_back]);
        g_cam_back = -1;
    }
    if (m == MODE_OPEN && was == MODE_AWAY) input_reset(); // a button held across the pause acts only when pressed again
    if (m == MODE_AWAY && shot_play_state() != PLAY_NONE) shot_stop(); // a pause stops a playing shot (SPEC 3.5)
    if (m == MODE_AWAY || m == MODE_IDLE) g_action = ACT_NONE;
    if (m == MODE_AWAY && g_play_slot) {                      // ... and a saved slot's: SAVED again afterwards
        end_slot_play(1);
        g_tab             = TAB_SAVED;
        g_play_from_scene = false;
    }
    if (m == MODE_OPEN && was == MODE_AWAY && g_own_scene_owed) end_slot_play(0);
    if (m == MODE_IDLE && (was == MODE_OPENING || was == MODE_OPEN || was == MODE_AWAY || was == MODE_LEAVING)) {
        ui_mode_closed();
        end_slot_play(2); // the player's own shot and rows before they're kept
        scene_closed();
        shot_stop();
        g_bar_hidden = g_card = g_play_from_scene = g_tab_busy = false;
        g_tab_hold_mask = 0;
        g_first_open    = false;
        save_if_changed(now, true);
        const int why = last_why();
        g_watch_auto = false;
        notes_event("Closed Director Mode (%s).", why >= 0 ? why_text(static_cast<Why>(why)) : "?");
        notes_summary(not_free());
        if (g_close_tip >= 0) tip_post(static_cast<TipId>(g_close_tip), g_close_tip_a);
        else if (why == WHY_LEAVE) tip_post(TIP_BACK_TO_DRIVING);
        else if (why == WHY_WORLD) tip_post(TIP_WORLD_CHANGED);
        else if (why == WHY_PAGE) {
        } // the page's own card follows (post_page_cards)
        else if (why >= 0) log_own("Director Mode closed (%s); nothing to show for it.", why_text(static_cast<Why>(why)));
        g_close_tip   = -1;
        g_close_tip_a = 0;
    }
}

// The Mods page's confirmations, with the mode closed: the put-back's last, as it matters more if both were pressed.
void post_page_cards() {
    if (g_tour_card) {
        const bool tips = live_tips().load(std::memory_order_relaxed) != 0;
        tip_post(TIP_TOUR_RESET, tips ? 0 : 1);
        log_own(tips ? "Once the game's HUD is back, the tip card says the tour starts the next time Director Mode opens."
                     : "Once the game's HUD is back, the tip card says the tour is ready but Tips is Off.");
        g_tour_card = false;
    }
    if (g_page_card) {
        tip_post(TIP_PUT_BACK_DONE);
        log_own("Once the game's HUD is back, the tip card says everything is back.");
        g_page_card = false;
    }
}

// ---- opening (SPEC 4.2) ---------------------------------------------------------------------------------------------

void open_now(const Frame& f) {
    if (!f.car.valid) {
        log_line("Director Mode can't open: the car's position can't be read this tick.");
        refuse(REFUSE_NOT_READY);
        return;
    }
    Pose gp{};
    if (!ops_game_pose(gp)) // no picture of the game's yet: start from behind the car
        gp = look_at(car_point(f.car, V3{0, 2.0, -6.5}), target_point(f.car), fov_from_mm(kNormalMm));
    cam_open(gp, f.car);
    ops_set_pose(cam().pose, true); // the first overridden frame is the game's picture
    if (!open()) {
        refuse(REFUSE_NOT_READY); // the ledger's own line says why
        return;
    }
    g_opens.fetch_add(1, std::memory_order_acq_rel);
    notes_count(NC_OPEN);
    notes_event("Opened Director Mode (%s).", g_open_src);
    g_bar_hidden = g_card = g_play_from_scene = g_tab_busy = false;
    g_tab_hold_mask = 0;
    g_seen_shown    = false;
    g_offscreen_since = 0;
    g_close_tip     = -1;
    g_page_card = g_tour_card = false; // opened again before the HUD came back: Director Mode itself is the answer
    if (settings().start_tab == TAB_SHOT) {
        g_tab = TAB_SHOT;
        shot_enter(f);
    } else {
        g_tab = TAB_RECIPES;
        recipes_open(f);
    }
}

// The next tick after a NONE: the gate again, the same car and world, the car where its speed could have taken it.
void confirm(const Frame& f) {
    g_confirm = false;
    GateReads r{};
    gate_read(r);
    Refusal v       = gate_decide(r);
    const double dt = f.now_ms > g_cf_ms ? (f.now_ms - g_cf_ms) / 1000.0 : 0;
    if (v == REFUSE_NONE && (r.car != g_cf_car || r.dyn != g_cf_dyn || r.rec_gen != g_cf_gen || r.track != g_cf_track ||
                             len(r.car_pos - g_cf_pos) > g_cf_mps * dt + 1.0))
        v = REFUSE_NOT_READY;
    gate_log_chord(r, v, "confirm");
    if (v != REFUSE_NONE) {
        refuse(v);
        return;
    }
    if (!open_allowed()) {
        log_line("Director Mode doesn't open: the game paused or went to the background between the two checks.");
        return;
    }
    open_now(f);
}

void idle_frame(const Frame& f, bool chord, bool key, uint64_t toggle_ms) {
    // The first launch's title-screen notice keeps showing until the player has really reached free roam (the car
    // read and the free-roam HUD page on screen), not just until fh2mod_init: the game can start twice in a launch.
    if (!progress().first_launch_done && f.car.valid && (f.hud & FH2_HUD_ON_SCREEN)) {
        progress().first_launch_done = 1;
        log_own("You've reached free roam, so the first launch's title-screen notice won't show again.");
    }
    if (g_confirm) {
        confirm(f);
        return;
    }
    if ((chord || key) && g_watch_slot) { // the player opened it themselves: the waiting slot is dropped
        log_line("The saved cinematic waiting to play (slot %d) is dropped: you opened Director Mode yourself.",
                 g_watch_slot);
        g_watch_slot = 0;
    }
    bool watch = false;
    if (!chord && !key && g_watch_slot) { // 1.0: a saved slot waits to play
        GateReads r{};
        const bool free_roam = gate_on() && !g_off && !not_free() && gate_read(r) && gate_decide(r) == REFUSE_NONE &&
                               hud_present() && (f.hud & FH2_HUD_ON_SCREEN) && f.car.valid;
        if (!free_roam) {
            g_watch_rest_ms = 0;
            return;
        }
        if (f.car.speed_mps > 1.0) { // D3's at-rest speed
            g_watch_rest_ms = 0;
            if (!g_watch_said) {
                tip_post(TIP_WATCH_STOP, g_watch_slot);
                g_watch_said = true;
            }
            return;
        }
        if (!g_watch_rest_ms) g_watch_rest_ms = f.now_ms;
        if (f.now_ms - g_watch_rest_ms < 1000) return; // standing still for a second
        watch = key = true;
    }
    if (!chord && !key) return;
    const char* source = watch ? "a saved cinematic" : chord ? "pad chord" : "key or platform chord";
    g_open_src         = source;
    if (g_last_verdict_ms && f.now_ms - g_last_verdict_ms < 1000) return; // one verdict a press, none within 1 s
    g_last_verdict_ms = f.now_ms;
    if (g_off) { // after a fault in the frame (reduced_frame says the same once that runs)
        log_line("Director Mode can't open: it stopped itself after a fault in its frame (the lines above say more).");
        refuse(REFUSE_FAULT);
        return;
    }
    if (!gate_on()) {
        log_line("Director Mode can't open: it's off for this session (the lines above say why).");
        refuse(REFUSE_OFF);
        return;
    }
    if (not_free()) {
        log_line("Director Mode can't open yet: it's still putting things back from the last time.");
        refuse(REFUSE_OWED);
        return;
    }
    GateReads r{};
    gate_read(r);
    const Refusal v = gate_decide(r);
    if (v != REFUSE_NONE) {
        gate_log_chord(r, v, source);
        refuse(v);
        return;
    }
    if (!hud_present() || !(f.hud & FH2_HUD_AVAILABLE)) {
        gate_log_chord(r, REFUSE_NO_HUD, source);
        log_line("Director Mode can't open: the HUD layer isn't on in this session, so it would have no bar. "
                 "platform.log says why.");
        return;
    }
    if (!open_allowed()) {
        log_own("Director Mode let the chord go: it came within a moment of the game carrying on or coming back in "
                "front.");
        return;
    }
    g_confirm    = true;
    g_cf_car     = r.car;
    g_cf_dyn     = r.dyn;
    g_cf_gen     = r.rec_gen;
    g_cf_track   = r.track;
    g_cf_pos     = r.car_pos;
    g_cf_mps     = f.car.valid ? f.car.speed_mps : 0;
    g_cf_ms      = f.now_ms;
    g_open_rb_ms = chord ? f.in.chord_rb_ms : watch ? 1 : (toggle_ms > 300 ? toggle_ms - 300 : 1);
    g_watch_auto = watch; // the confirm tick opens, and the first open tick starts the slot
    if (watch)
        log_line("Director Mode opens by itself to play saved slot %d (you're in free roam with the car still).",
                 g_watch_slot);
}

// ---- open (SPEC 4.2's first tick, 4.4, 4.5, 6) ----------------------------------------------------------------------

void first_open(const Frame& f) {
    g_first_open = false;
    // 4.4: the chord's RB changed the car camera; put the one from before it back, behind the override. 0.3.5: from
    // the cockpit, hood and bumper cameras the game draws only part of the car, so a chase camera goes underneath
    // instead (nothing shows: the override is on), and the player's own comes back on the way out (note_mode).
    const int now_idx = ops_cam_index();
    g_cam_back        = -1;
    if (settings().camera_fix && now_idx >= 0 && now_idx <= 4) {
        int before = ops_cam_index_before(g_open_rb_ms);
        if (before < 0 || before > 4) before = now_idx;
        const bool part = before >= 2;
        const int want  = part ? kChaseCam : before;
        const bool ok   = want == now_idx || ops_set_cam_index(want);
        if (part && ok) {
            g_cam_back = before;
            log_line("You were on the game's %s camera, where it draws only part of the car, so Director Mode put the "
                     "far chase camera underneath. Yours comes back when you leave.",
                     kCarCam[before]);
        } else if (part) {
            log_line("You were on the game's %s camera, where it draws only part of the car. Director Mode couldn't "
                     "change it (the line above says why), so the car may be incomplete.",
                     kCarCam[before]);
        } else if (want != now_idx) {
            if (ok)
                log_line("The chord's RB changed the car camera from %d to %d; Director Mode put camera %d back.", want,
                         now_idx, want);
            else
                log_line("The chord's RB changed the car camera from %d to %d; Director Mode left it (the line above "
                         "says why).",
                         want, now_idx);
        }
    }
    input_reset();
    scene_open(f);
    // 1.0: the drivatars' name tags and the racing line go while the mode is open (the clean frame's promise; CamProbe
    // P10 proved both). Levers of the ledger, so every way out puts them back.
    static const Hold kHidden[] = {HOLD_LABELS, HOLD_LINE};
    for (Hold h : kHidden)
        if (feature(h)) take_lever(h, Take{});
    ops_detail(true); // 0.3.5: the full-detail car, after the racing line's lever (the game's switch turns the line off too)
    ui_mode_opened();
    takes_opened(); // 0.3.0: "You just drove: watch it on TAKES", once a launch
    progress().opens += 1;
    Pose gp{};
    const bool have_gp = ops_game_pose(gp);
    const double cam_heading = have_gp ? deg(std::atan2(gp.fwd.x, gp.fwd.z)) : 0;
    // Row 2's heading beside the game camera's, so the dry run can check row 2 really is the car's forward axis.
    char cam_text[48] = "unknown";
    if (have_gp) std::snprintf(cam_text, sizeof cam_text, "%.0f", cam_heading);
    log_line("Director Mode is open (tab %s, car at (%.1f, %.1f, %.1f), heading %.0f (the game camera's %s), speed %.0f "
             "km/h; camera index %d).",
             kTabName[g_tab], f.car.pos.x, f.car.pos.y, f.car.pos.z, f.car.heading_deg, cam_text,
             f.car.speed_mps * 3.6, ops_cam_index());
}

// SPEC 4.5: the layer not on screen for 2 s, taken by another mod's layer, or its lease run out. True: it closed.
bool layer_lost(const Frame& f, bool front) {
    if (f.hud & FH2_HUD_SHOWN) g_seen_shown = true;
    const char* why = nullptr;
    if (g_seen_shown && (f.hud & FH2_HUD_TAKEN)) {
        // Logged only: showing a card now would take the screen back from the other mod's layer (one at a time).
        why = "another mod's HUD layer took the screen";
    } else if (g_seen_shown && (f.hud & FH2_HUD_LAPSED)) {
        why = "the HUD layer's lease ran out";
    } else if (!(f.hud & FH2_HUD_ON_SCREEN) && front) {
        if (!g_offscreen_since) g_offscreen_since = f.now_ms;
        else if (f.now_ms - g_offscreen_since >= 2000) {
            why         = "its bar isn't on screen (the telemetry HUD, or another page is in front)";
            g_close_tip = TIP_NO_BAR;
        }
    } else g_offscreen_since = 0;
    if (!why) return false;
    log_line("Director Mode closed: %s.", why);
    put_back(WHY_LAYER);
    return true;
}

void open_frame(Frame& f, bool chord, bool key, bool front) {
    if (g_first_open) first_open(f);
    if (layer_lost(f, front)) return;
    if (chord || key) { // the chord, F3 (SPEC 4.3)
        takes_stop("Director Mode is leaving"); // a take ends first, the world frozen again: leaving starts from there
        leave();
        return;
    }
    InputFrame& in = f.in;
    Buttons& b     = in.b;
    if (g_action == ACT_NONE && !tab_shown(g_tab) && g_tab != TAB_SHOT) switch_tab(TAB_SHOT, f); // Tools: Basic on LENS
    if (g_watch_slot && g_action == ACT_NONE) { // 1.0: a saved slot to watch, from the title screen or the Mods page
        const int slot = g_watch_slot;
        g_watch_slot   = 0;
        if (shot_play_state() != PLAY_NONE) shot_stop();
        takes_stop("a saved cinematic plays");
        end_slot_play(0);
        g_play_from_scene = false;
        if (!action_begin(f, slot) && g_watch_auto) leave();
        return;
    }
    if (g_action == ACT_COUNTDOWN) { // 1.0: Action's 3-2-1; B or Y calls it off
        if ((b.pressed | b.tapped | b.held) & (bit(BTN_B) | bit(BTN_Y))) {
            g_action = ACT_NONE;
            log_line("Action called off during its countdown.");
            if (g_play_slot) {
                end_slot_play(0);
                g_tab = TAB_SAVED;
            }
            input_reset();
            if (g_watch_auto) leave(); // opened only to watch
            return;
        }
        cam_put(shot_eval(shot_get(), f.car, 0.0)); // the first frame, held while it counts
        if (f.now_ms - g_action_t0 >= kActionCountMs) {
            input_reset();
            shot_play(f);
            if (shot_play_state() == PLAY_NONE) { // refused (it says why)
                g_action = ACT_NONE;
                if (g_play_slot) {
                    end_slot_play(0);
                    g_tab = TAB_SAVED;
                }
                return;
            }
            if (g_action_from == TAB_SCENE) g_play_from_scene = true;
            g_tab    = TAB_SHOT;
            g_action = ACT_PLAYING;
            log_line("Action: %s plays now (%.1f s), with nothing of Director Mode's on screen.",
                     g_play_slot ? "the saved slot" : "the shot", shot_length(shot_get()));
        }
        return;
    }
    // The controls card: L3 held (the I key held), and it stays open until L3, B or View (I) closes it; every other
    // button is ignored while it shows. It was View held until the 0.1.1 dry run: holding View is Azimuth's menu.
    const uint32_t closes = bit(BTN_L3) | bit(BTN_B) | bit(BTN_VIEW);
    if (g_card) {
        if ((b.tapped | b.pressed) & closes) g_card = false;
        b             = Buttons{};
        in.tab_jump   = -1;
        in.speed_step = 0;
    } else if (b.held & bit(BTN_L3)) {
        g_card        = true;
        b             = Buttons{};
        in.tab_jump   = -1;
        in.speed_step = 0;
    } else {
        if ((b.tapped | b.pressed) & bit(BTN_VIEW)) { // the clean frame (SPEC 6.4): the pad's press, the I key's tap
            g_bar_hidden = !g_bar_hidden;
            if (g_bar_hidden) {
                notes_count(NC_STILL);
                notes_event("Hid the bar for a clean frame.");
            }
            // "Show the bar" the first three times it is shown: with Tips off it isn't, so it doesn't count.
            if (g_bar_hidden && progress().clean_hints < 3 && live_tips().load(std::memory_order_relaxed)) {
                tip_post(TIP_SHOW_BAR);
                progress().clean_hints += 1;
            }
        }
        if ((b.pressed & bit(BTN_B)) && g_bar_hidden) { // B with the bar hidden shows the bar first
            g_bar_hidden = false;
            b.pressed &= ~bit(BTN_B);
        }
        int t = -1;
        // 0.2.1: an Action take (a watched cinematic too) keeps its tab: LB, RB and the number keys do nothing until
        // it ends; B or Y stops it. In 0.2.0 an RB 0.6 s into a watched slot went to LENS, stopping it there, and
        // Director Mode stayed open instead of leaving (the dry run's step 8).
        // 0.3.0: a take on TAKES keeps its tab the same way.
        if (g_action == ACT_PLAYING || (g_tab == TAB_TAKES && takes_playing())) {
            b.tapped &= ~(bit(BTN_LB) | bit(BTN_RB));
            in.tab_jump = -1;
        }
        if (b.tapped & bit(BTN_LB)) t = tab_step(g_tab, -1);
        if (b.tapped & bit(BTN_RB)) t = tab_step(g_tab, +1);
        if (in.tab_jump >= 0 && in.tab_jump < TAB_COUNT) {
            if (tab_shown(in.tab_jump)) t = in.tab_jump;
            else hud_sound(FH2_SOUND_ERROR); // a number key for a tab this build or setting doesn't show
        }
        if (t >= 0 && t != g_tab) {
            switch_tab(t, f);
            b = Buttons{}; // the press that changed the tab does nothing else
        }
        const uint32_t x = (b.tapped | b.pressed) & bit(BTN_X);
        // The entry for the other direction: the same change, holding the shot or the scene as it is now.
        auto as_now = [](const UndoEntry& e) {
            UndoEntry n = e;
            if (e.kind == UNDO_SHOT) {
                n.shot = shot_get();
                if (e.what == UNDO_SLOT_OPENED) n.scene = scene_get(); // 0.3.8: a slot made the shot brings its scene
            } else if (e.kind == UNDO_SLOT) saved_snapshot(e.slot, n);
            else if (e.kind == UNDO_TAKE) takes_snapshot(e.slot, n);
            else n.scene = scene_get();
            return n;
        };
        auto apply = [](const UndoEntry& e) {
            if (e.kind == UNDO_SHOT) {
                shot_restore(e.shot);
                if (e.what == UNDO_SLOT_OPENED) scene_restore(e.scene);
            } else if (e.kind == UNDO_SLOT) saved_apply(e);
            else if (e.kind == UNDO_TAKE) takes_apply(e);
            else scene_restore(e.scene);
        };
        if (x && !g_tab_busy) { // undo, on every tab, not while playing (SPEC 7.7)
            UndoEntry e{};
            if (undo_pop(e)) {
                redo_push(as_now(e));
                apply(e);
                tip_post(TIP_UNDONE, e.what, e.a);
                notes_count(NC_UNDO);
                notes_event("Undo.");
            } else tip_post(TIP_NOTHING_TO_UNDO);
            b.tapped &= ~bit(BTN_X);
            b.pressed &= ~bit(BTN_X);
        } else if (in.redo && !g_tab_busy) { // 1.0: Ctrl+Shift+Z
            UndoEntry e{};
            if (redo_pop(e)) {
                undo_push_entry(as_now(e));
                apply(e);
                tip_post(TIP_REDONE, e.what, e.a);
                notes_count(NC_REDO);
                notes_event("Redo.");
            } else tip_post(TIP_NOTHING_TO_REDO);
        }
    }
    b.tapped &= ~(bit(BTN_LB) | bit(BTN_RB) | bit(BTN_VIEW));
    b.pressed &= ~bit(BTN_VIEW);
    b.held &= ~(bit(BTN_VIEW) | bit(BTN_L3)); // the tabs see L3's tap only: the camera speed
    // 0.2.4: A held on a paused playback adds a key at that moment to the player's own shot. A saved slot playing
    // stands in for it and isn't theirs to change here, so that hold is refused (the card says why, with its sound).
    if (g_play_slot && g_tab == TAB_SHOT && shot_play_state() == PLAY_PAUSED && (b.held & bit(BTN_A))) {
        tip_post(TIP_KEY_HERE, g_play_slot);
        b.held &= ~bit(BTN_A);
    }
    TabOut out{};
    switch (g_tab) {
    case TAB_RECIPES: recipes_frame(f, out); break;
    case TAB_SHOT: shot_frame(f, out); break;
    case TAB_SAVED: saved_frame(f, out); break;
    case TAB_LENS: lens_frame(f, out); break;
    case TAB_TAKES: takes_frame(f, out); break;
    default: scene_frame(f, out); break;
    }
    g_tab_busy      = out.busy;
    g_tab_hold_mask = out.hold_mask;
    if (out.to_shot) switch_tab(TAB_SHOT, f);
    if (out.play_scene) { // SCENE's Y: SHOT's playing screen, then back to SCENE
        input_reset();
        shot_play(f);
        // A shot of fewer than 2 keys doesn't play (shot_play says so): SCENE stays, with no tick of SHOT's bar.
        if (shot_play_state() != PLAY_NONE) {
            g_tab             = TAB_SHOT;
            g_play_from_scene = true;
        }
    }
    if (out.action && g_action == ACT_NONE) { // 1.0: Y held (Ctrl+Enter): Action's countdown starts
        action_begin(f, out.play_slot);
        out.play_slot  = 0;
        out.play_scene = false;
    }
    if (out.play_slot > 0) { // SAVED's Y (1.0): the slot's shot and scene on SHOT's playing screen, then back
        const SlotInfo& sl = saved_slot(out.play_slot - 1);
        if (sl.used && sl.shot.count >= 2) {
            input_reset();
            g_own_shot  = shot_get();
            g_own_scene = scene_get();
            g_play_slot = out.play_slot;
            shot_load(sl.shot);
            SceneValues v = sl.scene;
            v.speed       = 0;                 // a saved slot plays in the frozen world
            v.leave       = g_own_scene.leave; // WHEN YOU LEAVE stays the player's
            scene_set(v, "a saved slot's scene");
            shot_play(f);
            if (shot_play_state() != PLAY_NONE) {
                g_tab = TAB_SHOT;
                log_line("SAVED: playing slot %d (%u keys, %.1f s).", g_play_slot, sl.shot.count, shot_length(sl.shot));
            } else end_slot_play(0);
        }
    }
    if (out.play_done) {
        if (g_action == ACT_NONE) tip_post(TIP_ACTION_HINT); // after a shot first plays: Hold Y for Action
        // Tools: Basic has no LENS, so the second time the player's own shot stops playing in a launch the card says
        // where a key's time and motion are (SPEC 25.1). The first time is left to the Action hint above.
        if (!g_play_slot && !live_tools().load(std::memory_order_relaxed) && ++g_own_plays == 2) tip_post(TIP_LENS_KEYS);
        g_action = ACT_NONE;
        if (g_watch_auto) { // opened only to watch: back to driving, with "Slot N finished"
            g_close_tip   = TIP_SLOT_FINISHED;
            g_close_tip_a = g_play_slot;
            log_line("The saved cinematic (slot %d) finished, so Director Mode leaves.", g_play_slot);
            leave();
        }
    }
    if (out.play_done && g_play_slot) {
        end_slot_play(0);
        g_tab = TAB_SAVED;
        input_reset();
    }
    if (out.play_done && g_play_from_scene) {
        g_play_from_scene = false;
        if (!out.stay_on_shot) { // a key added at the playhead is SHOT's business: the player is left on it there
            g_tab = TAB_SCENE;
            input_reset();
            scene_enter(f);
        }
    }
    if (out.leave) leave();
}

// SPEC 26: the depth of field follows the camera's lens. Each open tick, after the camera's frame: an aperture that
// is on takes the ledger's focus hold, or changes what it holds (the focus "on the car" is the camera's distance to
// the car's target point this frame); an aperture that is off gives it back, so nothing is written anywhere. Every
// way out of the mode is the ledger's own. If the game refuses the hold, the card says so once.
bool g_focus_said; // TIP_FOCUS_OFF was posted for the refusal (once a session)
void focus_frame() {
    const CamState& c = cam();
    const bool on     = c.aperture > 0 && feature(HOLD_FOCUS);
    const double m    = c.focus_m > 0 ? c.focus_m : c.dist_m > kFocusMinM ? c.dist_m : kFocusMinM;
    set_focus(on ? static_cast<float>(m) : 0.0f, on ? static_cast<float>(c.aperture) : 0.0f);
    if (focus_refused() && !g_focus_said) {
        g_focus_said = true;
        tip_post(TIP_FOCUS_OFF, 1);
    }
}

void fill_ui(UiInput& u, const Frame& f, int m) {
    u                 = UiInput{};
    u.now_ms          = f.now_ms;
    u.input_ms        = g_input_ms;
    u.keyboard        = (f.hud & FH2_HUD_KEYBOARD) != 0;
    u.tab             = g_tab;
    u.bar_hidden      = g_bar_hidden;
    u.card            = g_card;
    u.leave_countdown = leave_countdown();
    u.leaving         = m == MODE_LEAVING && leave_phase() >= LEAVE_HANDOVER; // the bar goes at the hand-over
    u.hold            = f.in.hold;
    u.hold_btn        = f.in.hold_btn;
    const CamState& c = cam();
    u.follow          = c.follow;
    u.speed           = c.speed;
    u.mm              = static_cast<int>(std::lround(c.mm));
    u.far_warn        = c.far_warn;
    u.far_m           = c.dist_m;
    u.world_speed     = scene_get().speed;
    u.rec_group       = recipes_group();
    u.rec_index       = recipes_index();
    u.rec_playing     = recipes_playing();
    u.rec_t           = recipes_t();
    u.rec_length      = recipes_length();
    const Shot& s     = shot_get();
    u.shot_count      = static_cast<int>(s.count);
    u.shot_current    = shot_current();
    u.shot_moved      = shot_moved();
    for (uint32_t i = 0; i < s.count && i < static_cast<uint32_t>(kMaxKeys); ++i) {
        u.key_t[i]      = s.keys[i].t;
        u.key_motion[i] = static_cast<uint8_t>(key_motion(s.keys[i]));
    }
    u.shot_length     = shot_length(s);
    u.play_state      = shot_play_state();
    u.play_t          = shot_play_t();
    u.play_from_scene = g_play_from_scene || g_play_slot;
    u.play_slot       = g_play_slot;
    if (g_action == ACT_COUNTDOWN) {
        const uint64_t el  = f.now_ms - g_action_t0;
        u.action_countdown = el >= 2000 ? 1 : el >= 1000 ? 2 : 3;
    }
    u.action     = g_action == ACT_PLAYING && shot_play_state() != PLAY_NONE;
    u.lens_row   = lens_selected();
    u.roll       = cam().roll;
    u.action_len = shot_length(shot_get());
    u.tab_count       = tabs_shown(u.tabs);
    u.slots           = saved_slots();
    u.slot_count      = saved_count();
    u.slot_sel        = saved_selected();
    u.scene           = scene_get();
    u.scene_row       = scene_selected();
    u.scene_now       = scene_now();
    for (int r = 0; r < ROW_COUNT; ++r) u.row_dim[r] = scene_row_dim(r);
    u.lens_off = feature(HOLD_FOCUS) ? 0 : focus_refused() ? 2 : 1; // SPEC 26
    u.aperture = u.lens_off ? 0.0 : c.aperture;
    u.focus_m  = c.focus_m;
    takes_fill_ui(u);
}

// ---- the frame ---------------------------------------------------------------------------------------------------------

void session_frame() {
    // 1. The clock and the requests.
    const uint64_t now = now_ms();
    double dt          = g_last_ms && now > g_last_ms ? (now - g_last_ms) / 1000.0 : 0.0;
    if (dt > kDtMax) dt = kDtMax;
    g_last_ms             = now;
    const uint32_t reqs   = g_req.exchange(0, std::memory_order_acq_rel);
    const uint64_t req_ms = g_req_toggle_ms.load(std::memory_order_acquire);
    if (reqs & (1u << REQ_WATCH)) {
        const int slot = g_watch_req.exchange(0);
        if (slot > 0 && slot <= kMaxSlots && saved_slot(slot - 1).used) {
            g_watch_slot    = slot;
            g_watch_said    = false;
            g_watch_rest_ms = 0;
            log_line("Saved slot %d waits to play: %s.", slot,
                     mode() == MODE_IDLE ? "Director Mode opens for it once you're in free roam with the car still"
                                         : "it plays as soon as the game carries on");
        }
    }
    if (reqs & (1u << REQ_TOUR_RESET)) {
        tour_reset();
        // Closed: "the next time you open" is news for the card. Open (away in the pause menu): the tour itself is
        // back on the card when the game carries on.
        if (mode() == MODE_IDLE) g_tour_card = true;
    }
    if (reqs & (1u << REQ_PAGE_PUT_BACK)) g_page_card = true; // the ledger's put-back closes the mode, if it's open
    note_mode(mode(), now);
    const int m = mode();

    // 2. The layer's lease, the car, the trace.
    Frame f{};
    f.n      = ++g_n;
    f.now_ms = now;
    f.dt     = dt;
    f.hud    = hud_bits();
    CarPose c{};
    if (ops_car(c)) g_car_good = c;
    f.car       = g_car_good;
    f.car.valid = c.valid;
    if (settings().trace) {
        GateReads r{};
        if (gate_read(r)) gate_trace(r);
    }

    // 3. Input (SPEC 5).
    const bool front = window_in_front();
    PadState pad{};
    const bool have_pad = ops_pad(pad);
    const bool allowed  = m == MODE_OPEN ? input_allowed() : open_allowed();
    const uint32_t mask = bit(BTN_L3) | (m == MODE_OPEN ? g_tab_hold_mask : 0u); // L3: a tap the speed, a hold the card
    input_frame(have_pad ? &pad : nullptr, front, allowed, mask, now, f.in);
    if (f.in.any) g_input_ms = now;
    // 0.2.1, Trace=1: each A, X, Y or R3 let go while open, with what its press saw (the 0.2.0 dry run's SAVED holds
    // never filled: was the hold missing from the mask, input not allowed, or the button not seen as held?).
    if (settings().trace && m == MODE_OPEN && f.in.note.btn >= 0) {
        static const char* const kBtn[BTN_COUNT] = {"A", "B", "X", "Y", "LB", "RB", "View", "L3", "R3",
                                                    "Up", "Down", "Left", "Right"};
        const InputFrame::PressNote& p = f.in.note;
        log_line("Input trace: %s was down %.2f s (%u ticks) on %s%s; a hold at the press: %s, for %u ticks; input not "
                 "allowed %u ticks; no pad read %u ticks; the hold fired: %s; the press ignored: %s; the mask now "
                 "0x%X; the pad reads 0x%04X now%s.",
                 kBtn[p.btn], p.ms / 1000.0, p.ticks, kTabName[g_tab],
                 g_tab == TAB_SAVED ? (saved_slot(saved_selected()).used ? " (a used slot)" : " (an empty slot)") : "",
                 p.masked_at_press ? "yes" : "no", p.masked, p.not_allowed, p.no_pad, p.fired ? "yes" : "no",
                 p.ignored ? "yes" : "no", mask, have_pad ? pad.buttons : 0u,
                 front ? "" : " (the window isn't in front)");
    }

    // The chord and REQ_TOGGLE are one press (SPEC 5.5).
    bool chord = f.in.chord, key = false;
    if (chord) {
        g_chord_edge_ms     = now;
        g_toggle_pending_ms = 0; // a toggle waiting for this edge pairs with it
    }
    if (reqs & (1u << REQ_TOGGLE)) {
        const uint64_t t = req_ms ? req_ms : now;
        if (g_chord_edge_ms && now - g_chord_edge_ms <= 500) {
        } // the platform's report of the press the tick saw itself: dropped
        else if (!have_pad) key = true; // no pad the game reads: the key, at once
        else g_toggle_pending_ms = t;
    }
    if (g_toggle_pending_ms && now - g_toggle_pending_ms >= 100) {
        key                 = true;
        g_toggle_pending_ms = 0;
    }

    // 4-5. By mode.
    switch (m) {
    case MODE_IDLE: idle_frame(f, chord, key, req_ms); break;
    case MODE_OPENING:
        cam_frame_end(f);
        ops_set_pose(cam().pose, cam().cut);
        break;
    case MODE_OPEN:
        open_frame(f, chord, key, front);
        if (mode() == MODE_OPEN || (mode() == MODE_LEAVING && leave_phase() == LEAVE_RELEASE)) {
            // 0.3.9: while a take's car is brought to its start, the camera stays with where the car was.
            if (const CarPose* held = takes_hold_car()) {
                Frame h = f;
                h.car   = *held;
                cam_frame_end(h);
            } else cam_frame_end(f);
            ops_set_pose(cam().pose, cam().cut);
            focus_frame(); // SPEC 26, after the pose: the game works the blur out from this frame's zoom
        }
        break;
    case MODE_LEAVING:
        if (leave_phase() == LEAVE_RELEASE) {
            cam_frame_end(f);
            ops_set_pose(cam().pose, cam().cut);
        }
        break;
    default: break; // AWAY: nothing but the lease (hud_bits above)
    }
    // TAKES: the recorder (while closed) and a take playing.
    takes_tick(f, mode(), front);

    // 6. The screens. 7. A close seen this tick, and the Mods page's cards.
    const int m2 = mode();
    note_mode(m2, now);
    if (m2 == MODE_IDLE) post_page_cards();
    if (m2 == MODE_OPENING || m2 == MODE_OPEN || m2 == MODE_LEAVING) {
        UiInput u;
        fill_ui(u, f, m2);
        ui_frame(u);
    } else if (m2 == MODE_IDLE || m2 == MODE_OFF)
        ui_closed_frame(now);
    save_if_changed(now, false);
}

// After a fault in the frame: only the refusal of the chord, and the out-of-mode tips.
void reduced_frame() {
    const uint64_t now  = now_ms();
    const uint32_t reqs = g_req.exchange(0, std::memory_order_acq_rel);
    PadState pad{};
    const bool have_pad = ops_pad(pad);
    InputFrame in{};
    input_frame(have_pad ? &pad : nullptr, window_in_front(), open_allowed(), 0, now, in);
    if ((in.chord || (reqs & (1u << REQ_TOGGLE))) && (!g_last_verdict_ms || now - g_last_verdict_ms >= 1000)) {
        g_last_verdict_ms = now;
        log_line("Director Mode can't open: it stopped itself after a fault in its frame (the lines above say more).");
        tip_post(TIP_REFUSE, REFUSE_FAULT);
    }
    // 0.3.0: a take that was playing when the frame faulted is taken off the game's test scene (the mode is closed, so
    // takes_tick ends it), and the recorder runs on.
    Frame f{};
    f.n      = ++g_n;
    f.now_ms = now;
    f.car    = g_car_good;
    takes_tick(f, mode(), false);
    ui_closed_frame(now);
}

// ---- the frame's guard (the only __try in this file; no objects with destructors in it) ---------------------------

using FrameFn = void (*)();
__attribute__((noinline)) bool guarded(FrameFn fn, unsigned long* code) {
    __try {
        fn();
        return true;
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- Vista's cards on cue (0.2.3; shot_tell) ------------------------------------------------------------------------

// Once a tick, after the frame: which shot plays (a saved slot by its number and its name as SAVED's list shows it,
// the player's own as 0), with Action's take as the clean one, and once that it stopped. Action's 3-2-1 isn't the shot
// yet, and a shot stops for Vista when the mode is no longer open (a leave, a pause, any put-back, a fault).
// Vista's shot() is another mod's code, so this runs under a guard of its own: a fault there isn't one of Director
// Mode's frame (which would close it for the session), and after one nothing more is told.
bool g_vista_off;

void tell_vista() {
    const int slot = g_play_slot;
    char name[25]  = "";
    if (slot) std::snprintf(name, sizeof name, "%.24s", saved_slot(slot - 1).name);
    shot_tell(!g_off && mode() == MODE_OPEN, slot, slot ? name : nullptr, g_action == ACT_PLAYING);
}

void vista_frame() {
    if (g_vista_off) return;
    unsigned long code = 0;
    if (guarded(&tell_vista, &code)) return;
    g_vista_off = true;
    log_line("Telling Vista which shot is playing failed (exception 0x%08lX, caught), so Director Mode tells it "
             "nothing more this session.",
             code);
}

// ---- the start-up thread ---------------------------------------------------------------------------------------------

DWORD WINAPI worker(LPVOID) {
    void* base = adapter_wait_for_code();
    if (!base) {
        log_line("Director Mode stays off: the game's code never became ready.");
        return 0;
    }
    log_line("The game's code is ready at 0x%llX, so Director Mode checks its sites.",
             static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(base)));
    if (reinterpret_cast<uintptr_t>(base) != kGameBase) // 1.0: no longer a refusal (D4 was)
        log_line("The game is mapped away from its usual 0x140000000 (Proton and Wine do this); Director Mode allows "
                 "for that.");
    if (!gate_start()) { // its lines say why
        gate_disk_done();
        return 0;
    }
    // Without the HUD layer (the interface missing, or add_hud_layer refused: C1) Director Mode can never open this
    // session, as the layer can only be added in fh2mod_init: so none of its hooks are made, and nothing runs each
    // frame.
    if (!hud_present()) {
        gate_disk_done();
        log_line("Director Mode won't open this session: there's no HUD layer for its bar, so it makes none of its "
                 "hooks.");
        return 0;
    }
    const Settings& s = settings();
    Config c;
    c.emergency_any_thread = s.emergency_any_thread != 0;
    c.countdown_mps        = s.countdown_kmh < 0 ? -1.0f : static_cast<float>(s.countdown_kmh / 3.6);
    c.resume_ease_ms       = s.resume_ease ? 1000u : 0u;
    ops_set_frame(&session_tick);
    const bool started = start(platform_ops(), game_ops(), c); // its lines say why if not
    gate_disk_done(); // the start-up checks (the gate's and ops' re-check) are over
    if (!started) ops_set_frame(nullptr);
    return 0;
}

} // namespace

// ---- public ------------------------------------------------------------------------------------------------------------

void session_tick_body();
void session_tick() { // 1.0: timed, for perf_note
    static LARGE_INTEGER freq{};
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER a{}, b{};
    QueryPerformanceCounter(&a);
    session_tick_body();
    QueryPerformanceCounter(&b);
    if (!freq.QuadPart) return;
    const double us = (b.QuadPart - a.QuadPart) * 1e6 / static_cast<double>(freq.QuadPart);
    perf_note(us);
    takes_cost(us); // 0.3.0: the same while a take plays, for its minute's line
}

void session_tick_body() {
    if (g_dead) return;
    unsigned long code = 0;
    if (!g_off) {
        if (guarded(&session_frame, &code)) {
            vista_frame();
            return;
        }
        g_off = true;
        log_line("Director Mode's own frame failed (exception 0x%08lX), so it puts everything back and stays closed "
                 "for the rest of the session.",
                 code);
        if (not_free()) put_back(WHY_FAULT);
        // The mode's screens go at once (nothing else would call ui_mode_closed now), so the bar doesn't stay up
        // with its last state and later refusals reach the tip card.
        unsigned long code2 = 0;
        if (!guarded(&ui_mode_closed, &code2))
            log_line("Closing Director Mode's screens failed too (exception 0x%08lX, caught).", code2);
        vista_frame(); // a shot that was playing has stopped
        return;
    }
    if (!guarded(&reduced_frame, &code)) {
        g_dead = true;
        log_line("Director Mode's frame failed again (exception 0x%08lX), so it does nothing more this session.", code);
    }
}

int session_tab() { return g_tab; }

// The bar's tabs: RECIPES, SHOT, LENS with Tools: Advanced, SCENE, TAKES when the recorder and takes are on, SAVED.
int tabs_shown(int out[TAB_COUNT]) {
    int n    = 0;
    out[n++] = TAB_RECIPES;
    out[n++] = TAB_SHOT;
    if (live_tools().load(std::memory_order_relaxed)) out[n++] = TAB_LENS; // Tools: Advanced
    out[n++] = TAB_SCENE;
    if (takes_tab()) out[n++] = TAB_TAKES; // 0.3.0: Takes=1 and the start-up checks passed
    out[n++] = TAB_SAVED;
    return n;
}

uint32_t session_opens() { return g_opens.load(std::memory_order_acquire); }

void session_watch(int slot) {
    g_watch_req.store(slot);
    session_request(REQ_WATCH);
}

void session_request(int r) {
    if (r < 0 || r >= REQ_COUNT) return;
    if (r == REQ_TOGGLE) g_req_toggle_ms.store(now_ms(), std::memory_order_release);
    g_req.fetch_or(1u << r, std::memory_order_acq_rel);
}

} // namespace dm

// ---- fh2mod_init (SPEC 14) ---------------------------------------------------------------------------------------------

FH2MOD_EXPORT int fh2mod_init(const FH2ModApi* a) {
    using namespace dm;
    if (!a || a->api_version < 1 || !a->register_mod) return 0;
    FH2ModInfo info{};
    info.size             = sizeof info;
    info.name             = kName;
    info.version          = DM_VERSION;
    info.github_repo      = nullptr; // no update check until there's a published release
    info.platform_version = "2.8.0";
    info.check_updates    = 0;
    info.description      = "Fly a camera round your car and use shot recipes. In free roam press LB + RB + X (F3 on "
                            "the keyboard).";
    info.offline_only     = 1;
    FH2Mod* m = a->register_mod(&info);
    if (!m) return 0; // started from the FH2MP launcher: nothing at all
    if (a->api_version < 9) {
        a->log(m, "Director Mode stays off: it needs FH2 Mod Platform 2.8.0 or later (API 9).");
        return 0;
    }
    // fh2-mods is the folder this DLL is in.
    wchar_t dir[MAX_PATH] = L"";
    HMODULE self          = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&fh2mod_init), &self) &&
        GetModuleFileNameW(self, dir, MAX_PATH)) {
        if (wchar_t* slash = wcsrchr(dir, L'\\')) *slash = 0;
    }
    // Online play, the player having switched "Load when playing online" on (else register_mod gave NULL above): it
    // stays off, and since 0.1.6 says so on the title screen and on its key (adapter_init_online).
    if (a->playing_online && a->playing_online()) {
        adapter_init_online(a, m, dir);
        return 0;
    }
    adapter_init(a, m, dir);
    takes_init(a, m); // TAKES: the take's files are claimed here, or the game never sees them; the kept takes are read
    if (HANDLE t = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr)) CloseHandle(t);
    else log_line("Director Mode stays off: its start-up thread couldn't start.");
    return 0;
}

#if DIRECTOR_TEST_EXPORTS
// The exe harness only (SPEC 15 (d)), never in a drop: a session request (0..REQ_COUNT-1), or 100 for the put-back
// key's request (as the platform's hotkey thread posts it).
extern "C" __declspec(dllexport) int director_test_request(int r) {
    if (r == 100) {
        dm::request_put_back(dm::WHY_KEY, false);
        return 1;
    }
    if (r < 0 || r >= dm::REQ_COUNT) return 0;
    dm::session_request(r);
    return 1;
}
extern "C" __declspec(dllexport) int director_test_mode() { return dm::mode(); }
#endif
