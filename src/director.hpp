// Director Mode: the shared header. Every type and function that more than one source file uses is declared here,
// and only here. SPEC.txt (J:\FH2_DEV\_scratch\director\spec) says what each one does, which file owns it and
// which thread may call it; the section numbers below are SPEC.txt's.
//
// Rules for every source file (SPEC 2):
//  - everything is in namespace dm; a file's own globals and helpers go in an anonymous namespace inside it;
//  - only the owner of a function defines it (SPEC 17); nobody but the spec (and, for phase 2's interface
//    requests, the integrator) edits this header;
//  - calls into the game, and reads of game memory, are spine's (ops.cpp and hooks\*.inc), on the game thread;
//  - SEH (__try/__except) only in small helpers with no objects that have destructors (WreckingBall 630cbea).
#pragma once

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>

#include "fh2mod.h"
#include "fh2mod_hud.h"

#ifndef DM_VERSION
#define DM_VERSION "0.3.10" // CMakeLists.txt passes project(... VERSION) in; this is only the fallback
#endif

#if defined(__GNUC__) || defined(__clang__)
#define DM_PRINTF(f, a) __attribute__((format(printf, f, a)))
#else
#define DM_PRINTF(f, a)
#endif

namespace dm {

// =====================================================================================================================
// 1. Names, limits and timings (SPEC 1, 5, 6)
// =====================================================================================================================

inline constexpr const char* kName       = "Director Mode";
inline constexpr int kMaxKeys            = 16;          // S-3: a shot holds up to 16 keys, the strip's marks
inline constexpr int kUndoSteps          = 20;          // X undoes the last 20 changes
inline constexpr uint32_t kHoldMs        = 600;         // every hold (A, X, R3, View)
inline constexpr uint32_t kRepeatDelayMs = 400;         // a held d-pad starts repeating after this ...
inline constexpr uint32_t kRepeatMs      = 150;         // ... and repeats this often
inline constexpr double kDtMax           = 0.1;         // seconds: the most one tick may move the camera (D-6, M14)
inline constexpr double kMinMm           = 14.0;        // focal lengths, 35 mm full-frame equivalent (24 mm high)
inline constexpr double kMaxMm           = 200.0;
inline constexpr double kNormalMm        = 35.0;        // "normal zoom" (hold R3, a new free camera)
inline constexpr uintptr_t kGameBase     = 0x140000000; // the exe's own base (1.0: it may be mapped elsewhere)
inline constexpr uint32_t kTrackMainland = 542;         // Anthem (U17: other worlds are refused)
inline constexpr uint32_t kTrackStorm    = 549;         // Test03, Storm Island

// =====================================================================================================================
// 2. Maths (SPEC 7.1). The game's world is left-handed, Y up; a car's level frame is x right, y up, z forward.
//    Seen from above, an azimuth that grows turns clockwise (0 = in front of the car, 90 = its right side).
// =====================================================================================================================

struct V3 {
    double x, y, z;
};
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline double len(V3 a) { return std::sqrt(dot(a, a)); }
inline V3 norm(V3 a) {
    const double l = len(a);
    return l > 1e-12 ? a * (1.0 / l) : V3{0, 0, 0};
}
inline bool finite3(V3 a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }
inline constexpr V3 kUp{0, 1, 0};
inline constexpr double kPi = 3.14159265358979323846;
inline double rad(double deg) { return deg * (kPi / 180.0); }
inline double deg(double r) { return r * (180.0 / kPi); }

// A camera: where it is, where it looks, which way is up, and its vertical field of view in radians (the game's
// own convention, CamProbe camera.md 3.1.5). fwd and up are unit length and perpendicular.
struct Pose {
    V3 eye;
    V3 fwd;
    V3 up;
    double fov;
    // Focus and aperture (SPEC 26), as a key's: key_pose and shot_eval fill them in, and cam_put and cam_glide take
    // them as they take the zoom. A pose made any other way has neither: on the car, and off.
    double focus;    // metres to what is sharpest; 0 = on the car
    double aperture; // the f-number; 0 = off
};
// Focal length (mm, 35 mm full frame, 24 mm high) to the vertical field of view and back.
inline double fov_from_mm(double mm) { return 2.0 * std::atan(12.0 / mm); }
inline double mm_from_fov(double fov) { return 12.0 / std::tan(fov * 0.5); }
// A level camera at `eye` looking at `target` (no roll; the game's own up fallback when looking straight up/down).
inline Pose look_at(V3 eye, V3 target, double fov) {
    Pose p{eye, norm(target - eye), kUp, fov};
    V3 r = cross(kUp, p.fwd);
    if (len(r) < 1e-6) r = cross(V3{0, 0, 1}, p.fwd);
    p.up = cross(p.fwd, norm(r));
    return p;
}

// =====================================================================================================================
// 3. The player's car (SPEC 7.2): read by ops on the game thread from its dynamics object (pure reads, byte-checked)
// =====================================================================================================================

struct CarPose {
    bool valid;         // read this tick and sane (finite, inside the map, steady)
    void* car;          // ForzaCar*: identity only, never dereferenced outside ops
    void* dyn;          // its ICarDynamics*: identity only
    V3 pos;             // dyn-0x390, metres
    V3 row[3];          // dyn-0x380, -0x370, -0x360: right, up, forward (row 2 is forward: checks.txt D13)
    V3 vel;             // dyn-0x350, m/s (the freeze keeps it)
    double speed_mps;   // |vel|
    V3 lfwd, lright;    // the level frame: forward with y = 0, normalised; right = cross(up, lfwd)
    double heading_deg; // atan2(lfwd.x, lfwd.z)
};
// Fills lfwd, lright and heading_deg from row[2] (falls back to (0, 0, 1) when the car points straight up).
inline void make_level_frame(CarPose& c) {
    V3 f{c.row[2].x, 0, c.row[2].z};
    c.lfwd        = len(f) < 1e-3 ? V3{0, 0, 1} : norm(f);
    c.lright      = cross(kUp, c.lfwd);
    c.heading_deg = deg(std::atan2(c.lfwd.x, c.lfwd.z));
}
inline V3 car_point(const CarPose& c, V3 l) { return c.pos + c.lright * l.x + kUp * l.y + c.lfwd * l.z; }
inline V3 car_dir(const CarPose& c, V3 l) { return c.lright * l.x + kUp * l.y + c.lfwd * l.z; }
inline V3 car_local(const CarPose& c, V3 w) {
    const V3 d = w - c.pos;
    return {dot(d, c.lright), d.y, dot(d, c.lfwd)};
}
inline V3 car_local_dir(const CarPose& c, V3 w) { return {dot(w, c.lright), w.y, dot(w, c.lfwd)}; }

// =====================================================================================================================
// 4. The put-back ledger's public face (SPEC 3, 4; from _scratch\director\restore\src\restore.hpp, with 0.1.0's
//    additions marked). restore.cpp implements it against PlatformOps and GameOps only, so the harness's fakes and
//    the real adapter and ops plug into the same module.
// =====================================================================================================================

// What Director Mode holds, in put_back()'s fixed order (restore DESIGN.txt section 2).
enum Hold : int {
    HOLD_OPEN,    // Director Mode's own "open" state
    HOLD_CAMERA,  // the camera override (CMultiCam::PostUpdate's detour writes the director's view)
    HOLD_DVR,     // the replay rate: kept for the ledger's shape, never taken in 0.1.0 (no DVR hook, SPEC 13)
    HOLD_MASK,    // Director Mode's entry on the controllers' input-context stacks (mask C0: car off, menus on)
    HOLD_SPEED,   // the game speed (0 for the frozen world; the speed rows)
    HOLD_TRAFFIC, // traffic and drivatars off
    HOLD_LABELS,  // the drivatars' name tags hidden (1.0: taken on opening; 0.1.x never took it, G2)
    HOLD_LINE,    // the racing line hidden (1.0: taken on opening)
    HOLD_WEATHER, // a weather preset
    HOLD_TIME,    // the time of day set and/or its clock stopped
    HOLD_HUD,     // the game's HUD hidden, through the HUD layer's hold_game_hud (B3: the only way)
    HOLD_FOCUS,   // the renderer's depth-of-field override (SPEC 26): only ever held with HOLD_CAMERA, and given back
                  //   before it on every way out, whatever its place here
    HOLD_COUNT
};

// Why everything is being put back (the log names it).
enum Why : int {
    WHY_LEAVE,        // the player left Director Mode
    WHY_PAUSE,        // the game paused (only the pause set: camera, replay rate, pad, speed)
    WHY_WORLD,        // the world changed under Director Mode
    WHY_TICK_STOPPED, // the watchdog: the game-thread tick stopped arriving
    WHY_HOOK_OFF,     // one of Director Mode's hooks stopped working (the HUD layer's own cases are WHY_LAYER)
    WHY_PAGE,         // the player chose "Put everything back now" (the mod's own page)
    WHY_KEY,          // the emergency key, Ctrl+Backspace
    WHY_FAULT,        // Director Mode's own frame work faulted (caught)
    WHY_OPEN_FAILED,  // opening didn't finish
    WHY_SHUTDOWN,     // the mod is stopping (the harness only)
    WHY_LAYER,        // 0.1.5: the bar couldn't show (the telemetry HUD), or the HUD layer lapsed or was taken
                      //   (main.cpp's layer_lost; it was WHY_HOOK_OFF, whose text named the hooks)
    WHY_COUNT
};

// The hooks Director Mode makes, each in its own module with an off switch and a byte check (D2, SPEC 13).
enum HookId : int {
    HOOK_TICK,   // CControllerManager::Update 0x141075490: the game-thread tick (essential)
    HOOK_PAD,    // the ReadPad call in it 0x141075580: the game's own pad read (optional)
    HOOK_CAMERA, // CMultiCam::PostUpdate 0x140FE61C0: the camera override (essential)
    HOOK_DVR,    // the DVR's play branch 0x140B6B501: not made in 0.1.0 (kept so the ledger's numbering stays)
    HOOK_COUNT
};

enum Op : int {
    OP_OK,       // done
    OP_NOTHING,  // nothing to do: it was already as before (or, for a take, already as asked)
    OP_GONE,     // the object it was on has gone (another world): nothing to give back
    OP_CHANGED,  // the game changed it itself since: left as it is
    OP_HARMLESS, // (plain give-back only) made harmless in place; the real give-back is still owed to the tick
    OP_PARTIAL,  // some of it is done, some isn't: try again
    OP_FAILED,   // couldn't (and nothing changed): try again
    OP_REFUSED,  // won't (a gate, or the feature is off)
    OP_FAULT     // the restore module's own: an exception inside the call, caught
};

enum State : int { ST_FREE, ST_BUSY, ST_HELD, ST_OWED, ST_PLAIN };

enum Mode : int {
    MODE_OFF,     // not started, or refused to start
    MODE_IDLE,    // ready, closed
    MODE_OPENING, // taking its holds over three ticks
    MODE_OPEN,
    MODE_AWAY,    // the game is paused: the pause set is given back, the rest kept (B1)
    MODE_LEAVING  // leaving: the phases of SPEC 3.6 (release, hand-over, countdown, ease), then put_back
};

// 0.1.0: the phases of MODE_LEAVING (SPEC 3.6). leave_phase() says which; LEAVE_NONE outside MODE_LEAVING.
enum LeavePhase : int {
    LEAVE_NONE,
    LEAVE_RELEASE,   // waiting for the leave input to be let go (B7), up to Config::release_wait_ms
    LEAVE_HANDOVER,  // the pad, the camera, the levers and the HUD hold go back; up to 1 s more if the pad mask
                     //   didn't come off (the world waits for it)
    LEAVE_COUNTDOWN, // 3-2-1 on the layer's countdown (only when the car was faster than Config::countdown_mps)
    LEAVE_EASE       // the game speed rises to what it was, over Config::resume_ease_ms
};

// What the game is doing, read on the game thread by GameOps::read_world (ops.cpp, from the gate's reads).
struct World {
    bool valid;       // the chain from the CForza global to view 0 could be read
    void* gm;         // CGameManager
    void* car;        // the car view 0 follows (ForzaCar), the player's in free roam; may be null
    float pos[3];     // its position, metres (the car's own, dyn-0x390: SPEC 7.2)
    float speed_mps;  // its speed, m/s (the freeze keeps it)
    bool paused;      // CGameManager+0x28
    bool view0_split; // view 0 is a SplitView (every free-roam view is)
    bool photo_cam;   // the active camera is photo mode's (CCamPhotoMode)
    bool replay;      // a rewind or a replay plays
    bool free_roam;   // the gate's per-tick subset says plain free roam (GATE part 2, last bullet)
    // 0.1.0: GATE.txt part 4's identity snapshot, compared by world_moved and the re-take test
    void* forza;
    void* sim;
    void* view0;
    void* mc;          // view 0's camera director (CMultiCam)
    void* dyn;         // the car's dynamics
    void* rc;          // CRecordReplayComponent
    void* ctx_module;  // EntityModel::UIContextModule
    void* cam_vt;      // the active camera's vtable
    uint32_t track;    // R11: 542 mainland, 549 Storm Island
    uint32_t rec_gen;  // R8: the main replay stream's id (new on every rebuild)
    uint32_t rec_mode; // R8: 1 open world, 0 race
    uint32_t ctx;      // R5: 2 SingleplayerFreeroam
    int32_t render;    // R2: 3, 4 or 6 in free roam
    int32_t gate;      // Refusal of the per-tick subset (REFUSE_NONE in plain free roam)
    double clock;      // CGameManager+0x40, the game clock in seconds
    bool settled;      // GATE part 4 B: game control free, pause-entry block <= 0, no game owner in the stacks
    int32_t gate_retake; // `gate` without the settle terms (game control, the block, the stacks' owners and whether
                         // those three could be read): B1's re-take test, where `settled` alone decides the wait
};

// What a take asks for.
struct Take {
    float value;   // HOLD_SPEED: the speed; HOLD_TIME: seconds into the day (the game's own, SetTime with remap 1)
    int choice;    // HOLD_WEATHER: a WeatherPick (SPEC 10.4); HOLD_TIME: 1 = the clock stopped, 0 = running
    uint32_t mask; // HOLD_MASK: the mask (0xC0)
    uint32_t set;  // HOLD_MASK: the controllers (bit i = c(i)), 0x0FF = c0-c7
    bool again;    // the hold is already on: change what it holds, keep what it recorded as "before"
    float aperture; // HOLD_FOCUS: the f-number (`value` is the distance in focus, metres)
};

// What a hold recorded: what was there before and what Director Mode wrote.
struct Record {
    void* obj;           // the game object the hold is on
    void* gm;            // the game manager of the world it was taken in
    uint32_t set;        // HOLD_MASK: the controllers Director Mode's entry may be on
    uint32_t u32;        // HOLD_MASK: the mask; HOLD_TRAFFIC: the spawn mode before; others: kind-specific
    float before, wrote; // HOLD_SPEED, HOLD_TIME: the value before and the value written
    float prev;          // after a take with `again`: the value written before it (still Director Mode's)
    int choice;
    alignas(8) unsigned char blob[160]; // kind-specific snapshot (the weather block, the time-of-day fields)
};

struct Features {
    bool hook[HOOK_COUNT];
    bool hold[HOLD_COUNT];
};

using InstrFn = void (*)(FH2Context* ctx, void* user);

// The platform, through one adapter (adapter.cpp; the restore harness has a fake). Thread rules: SPEC 3.8.
class PlatformOps {
public:
    virtual uint32_t api_version()     = 0;
    virtual bool playing_online()      = 0; // only asked when api_version() >= 9
    virtual uintptr_t game_base()      = 0;
    virtual void log(const char* line) = 0; // any thread; one plain sentence; DirectorMode.log and platform.log
    virtual uint64_t now_ms()          = 0; // any thread; a monotonic clock, never 0
    virtual void* hook_function(const char* name, uintptr_t rva, void* detour, void** original) = 0;
    virtual void* hook_call(const char* name, uintptr_t rva, void* detour, void** original)     = 0;
    virtual void* hook_instruction(const char* name, uintptr_t rva, InstrFn fn, void* user)     = 0;
    virtual int enable_all()            = 0; // enable_hooks(mod, NULL): 1 if every hook is on
    virtual int disable_all()           = 0; // disable_hooks(mod, NULL)
    virtual int hold_game_hud(int hold) = 0; // the HUD layer, any thread; 1 if done
    virtual uint32_t hud_status()       = 0; // keeps the layer's lease
    // 0.1.5: the folders the game's exe may be in (the platform's game_dir, then azimuth_dir), for the site checks'
    // fallback to the exe on disk (gate.cpp); nullptr or "" when unknown.
    virtual const wchar_t* game_dir() { return nullptr; }
    virtual const wchar_t* azimuth_dir() { return nullptr; }
};

// The game, behind one interface (ops.cpp; the restore harness has a fake). Thread rules: SPEC 3.8.
class GameOps {
public:
    virtual bool prepare(Features& f)                = 0; // worker thread, before any hook is on
    virtual bool read_world(World& w)                = 0; // game thread
    virtual Op take(Hold h, const Take& t, Record& r) = 0; // game thread
    virtual Op give_back(Hold h, Record& r)          = 0; // game thread (HOLD_CAMERA and HOLD_OPEN: any)
    virtual Op check(Hold h, const Record& r)        = 0; // still in place? OP_OK, OP_CHANGED or OP_GONE
    virtual Op give_back_plain(Hold h, Record& r)    = 0; // emergency, any thread: plain writes only
    virtual uint64_t heartbeat(HookId k)             = 0; // a per-frame detour's count of runs
    virtual bool hook_working(HookId k)              = 0; // its module's own off switch hasn't tripped
    // 0.1.0: "Keep this scene" (SPEC 10.6): hand a lever over to the game as it is now, game thread.
    // HOLD_TIME: the clock fields go back (stopped, speed, target, realtime), the time of day stays;
    // HOLD_WEATHER: nothing is written, the preset stays in force. Other holds: OP_REFUSED (put_back gives them back).
    virtual Op keep(Hold h, Record& r) = 0;
};

struct Config {
    uint32_t mask             = 0xC0;  // car and free cameras off, menus on (never 0x00: the pause menu must open)
    uint32_t mask_set         = 0x0FF; // c0-c7 (never c8, the "any pad" controller the game never pushes on)
    bool freeze_on_open       = true;  // RC1: the world is frozen while open
    bool allow_replay         = false; // RC1 refuses to open in a replay and closes when one starts
    int quiet_frames          = 10;    // input ignored for this many ticks after unpausing or coming back in front
    int hook_quiet_ticks      = 30;    // a per-frame hook that hasn't run for this many ticks counts as off
    int leave_ticks           = 0;     // restore's own countdown (unused in 0.1.0: the leave phases replace it)
    uint32_t tick_stale_ms    = 2000;  // the watchdog: no tick for this long gives back what other threads can
    uint32_t emergency_ms     = 10000; // ... and for this long allows the plain writes (if emergency_any_thread)
    bool emergency_any_thread = false; // D: off for RC1 (DESIGN.txt question 3, decided 4 November)
    bool watchdog_thread      = true;  // start the watchdog thread (the harness polls by hand instead)
    uint32_t watchdog_period_ms = 250;
    float retake_max_move_m   = 0.5f;  // B1: the car may have moved this far while paused
    float at_rest_mps         = 1.0f;  // D3: game speed rows only below this
    // 0.1.0 (SPEC 3.5, 3.6)
    int settle_ticks          = 30;    // GATE part 4 B: wait this long after unpausing for the game to settle
    int pause_entry_ticks     = 30;    // B1's way in: while open, only the settle terms changing waits this long
                                       // for the pause flag before closing (game control comes a tick early)
    uint32_t release_wait_ms  = 2000;  // leaving waits this long at most for the leave input to be let go
    float countdown_mps       = 8.33f; // leaving faster than this (30 km/h) shows 3-2-1 first; < 0 never
    uint32_t countdown_step_ms = 600;  // each number of the countdown
    uint32_t resume_ease_ms   = 1000;  // the world back up to speed over this long; 0 = at once
};

// What the tick passes in each frame.
struct TickInfo {
    bool front;        // Azimuth's window is in front
    bool key_put_back; // the tick saw Ctrl+Backspace go down itself
    bool leave_held;   // 0.1.0: the leave input (the chord's buttons, B, the open key, Backspace) is still held
};

// ---- lifecycle (restore.cpp) ----
bool start(PlatformOps* p, GameOps* g, const Config& c); // worker thread, after wait_for_code
void shutdown();                                        // the harness only

// ---- the game thread (restore.cpp) ----
void tick(const TickInfo& t);           // every frame, from the tick detour
void tick_guarded(const TickInfo& t);   // the same, with its own work guarded: a fault puts everything back
bool open();                            // take the holds (over three ticks); false if refused
bool leave();                           // the director's leave: the phases of SPEC 3.6
bool take_lever(Hold h, const Take& t); // a SCENE row: HOLD_TRAFFIC, HOLD_WEATHER, HOLD_TIME
bool release_lever(Hold h);
bool change_speed(float v);             // GAME SPEED: only while open, and only with the car at rest (D3)
void set_keep_scene(bool keep);         // 0.1.0: WHEN YOU LEAVE; read by put_back(WHY_LEAVE) only

// ---- any thread (restore.cpp) ----
bool put_back(Why why);
void request_put_back(Why why, bool post_only);
void watchdog_poll();
bool ready();
bool holding(Hold h);
bool input_allowed();        // game thread: director pad and key input counts now (mechanics 5)
bool open_allowed();         // game thread: the open chord counts now
int mode();                  // a Mode
int state(Hold h);           // a State
uint32_t not_free();         // bit h: entry h isn't ST_FREE
bool feature(Hold h);        // 0.1.0: that hold passed its byte checks at start-up (Features.hold)
const char* last_notice();   // the last message for the player, or ""
const char* hold_name(Hold h);
const char* why_text(Why w);
uint64_t ticks();
uint32_t tick_thread();      // the thread the tick last ran on (0 before the first tick)
int leave_phase();           // 0.1.0: a LeavePhase
int leave_countdown();       // 0.1.0: 3, 2 or 1 during LEAVE_COUNTDOWN, else 0
int last_why();              // 0.1.0: the Why of the put_back that last made the mode IDLE; -1 before any (SPEC 3.2)
// Focus and aperture (SPEC 26). set_focus: game thread, each tick while open, with the camera's lens: an aperture
// above 0 takes HOLD_FOCUS (or changes what it holds) while HOLD_CAMERA is held; 0 gives it back. A take the game
// refuses turns the hold off for the session (feature(HOLD_FOCUS) is false from then on, focus_refused() true), said
// once. Every way out that gives the camera back gives this back first.
bool set_focus(float focus_m, float aperture);
bool focus_refused();        // any thread

// =====================================================================================================================
// 5. The free-roam gate (SPEC 9; GATE.txt)
// =====================================================================================================================

// Why Director Mode won't open. The gate's own come first (GATE part 2, best message first); the rest are the
// director's. The tip card's texts are ui.cpp's (SPEC 11.4).
enum Refusal : int {
    REFUSE_NONE,
    REFUSE_OFF,         // the gate's byte checks failed at start-up, or start() refused
    REFUSE_ONLINE,
    REFUSE_PAUSED,      // logged only: the layer isn't on screen over a menu (SPEC 9.3)
    REFUSE_PHOTO,       // logged only, as PAUSED (photo mode pauses the game)
    REFUSE_REPLAY,
    REFUSE_REWIND,
    REFUSE_LOADING,
    REFUSE_CAR_MEET,
    REFUSE_EVENT,
    REFUSE_CUTSCENE,
    REFUSE_BUSY,
    REFUSE_NOT_READY,
    REFUSE_OTHER_WORLD,
    REFUSE_UNKNOWN,
    REFUSE_NO_HUD,      // C1: FH2Platform.HudLayer missing, or not AVAILABLE this session: logged, no tip possible
    REFUSE_OWED,        // something from the last time is still being given back
    REFUSE_FAULT,       // Director Mode stopped itself after a fault in its own frame this session
    REFUSE_COUNT
};

// Which reads worked this tick (GateReads::trusted).
enum GateRead : uint32_t {
    GR_BLOCK  = 1u << 0,  // R3
    GR_LOCK   = 1u << 1,  // R4
    GR_GM     = 1u << 2,  // R1
    GR_RENDER = 1u << 3,  // R2
    GR_CTX    = 1u << 4,  // R5
    GR_STACKS = 1u << 5,  // R6
    GR_VIEWER = 1u << 6,  // R7 viewer
    GR_STREAM = 1u << 7,  // R7 main stream state
    GR_REC    = 1u << 8,  // R8
    GR_VIEW   = 1u << 9,  // R9 view 0 and its camera director
    GR_CAM    = 1u << 10, // R9 the active camera
    GR_CAR    = 1u << 11, // R10
    GR_TRACK  = 1u << 12, // R11
};

// Every read of GATE.txt part 0, as gate_read fills them (guarded; re-resolved every tick).
struct GateReads {
    uint64_t tick;
    uint32_t trusted;           // GateRead bits
    bool online;                // R12
    int32_t block;              // R3: the pause-entry block counter
    void* gc_owner;             // R4: the game-control owner (null = free)
    uint32_t gc_count;
    void* forza;                // R1
    void* gm;
    uint8_t gm_flags[16];       // gm+0x28..+0x37: [0] paused, [1] stop-sim, [3] update on, [4] ready, [15] skipped
    float speed;                // gm+0x48
    double clock;               // gm+0x40
    void* sim;                  // R2
    int32_t render;
    void* ctx_module;           // R5
    uint32_t ctx;
    uint32_t owners[8];         // R6: bit per known game owner on c0-c7 (SPEC 9.1), Director Mode's own left out
    bool viewer;                // R7
    int32_t stream_state;       // R7: the main stream's state (2 recording, 3 playing)
    void* rc;                   // R8
    uint32_t rec_mode, rec_gen;
    void* view0;                // R9
    void* view0_vt;
    void* mc;
    void* cam;
    void* cam_vt;
    void* car;                  // R10
    int32_t car_kind;
    void* dyn;
    V3 car_pos;
    bool car_sane;              // finite, inside the bounds, steady over two reads
    uint32_t track;             // R11
};

bool gate_start();                                 // worker thread: every site of SPEC 13 checked; false = off
bool gate_on();                                    // the start-up checks passed
// Row `i` of hooks\sites.inc against memory, or, where memory differs (another mod's hook over it), against the
// game's exe on disk; without the exe, a jump out of the game followed by the expected bytes (0.1.5). Worker thread.
bool gate_site_check(int i);
void gate_disk_done();                             // worker thread: the start-up checks are over; closes the exe
bool gate_read(GateReads& r);                      // game thread; false if nothing could be read
Refusal gate_decide(const GateReads& r);           // GATE part 2's order; pure
void gate_trace(const GateReads& r);               // Trace=1: one line per change of any read (SPEC 9.5)
void gate_log_chord(const GateReads& r, Refusal v, const char* source); // one line with every read and the verdict
const char* refusal_name(Refusal v);               // "car meet", for the log

// =====================================================================================================================
// 6. Input (SPEC 5): pad and keys to logical buttons; spine's input.cpp. The tabs give the buttons their meaning.
// =====================================================================================================================

enum Btn : int {
    BTN_A,     // Space
    BTN_B,     // Backspace
    BTN_X,     // Ctrl+Z (tap); Delete is X held
    BTN_Y,     // Enter
    BTN_LB,    // Shift+Tab
    BTN_RB,    // Tab
    BTN_VIEW,  // I
    BTN_L3,    // (- and = step the speed: InputFrame::speed_step)
    BTN_R3,    // F; Home is R3 held
    BTN_UP,    // the arrow keys are the d-pad
    BTN_DOWN,
    BTN_LEFT,
    BTN_RIGHT,
    BTN_COUNT
};
constexpr uint32_t bit(Btn b) { return 1u << static_cast<int>(b); }

struct Buttons {
    uint32_t down;    // held now
    uint32_t pressed; // went down this tick: the action of a button with no hold in this state
    uint32_t tapped;  // a button with a hold in this state, let go before kHoldMs: its tap action (on release)
    uint32_t held;    // a button with a hold in this state reached kHoldMs this tick: its hold action (once)
    uint32_t repeat;  // a d-pad direction still held: once kRepeatDelayMs in, every kRepeatMs (hold to keep changing)
};

// Analog input after the dead zones, -1..1 (triggers 0..1); the keyboard's W A S D, Q E feed the same numbers.
struct Sticks {
    double lx, ly; // move (left stick; A/D and W/S)
    double rx, ry; // look (right stick only; InvertLook already applied to ry)
    double lt, rt; // down / up (triggers; Q / E)
    double mouse_yaw, mouse_pitch; // degrees this tick from the mouse with its right button held (SPEC 5.1),
                                   //   applied unsmoothed; 0 without MouseLook
};

struct InputFrame {
    Buttons b;
    Sticks s;
    bool chord;          // the open/leave chord went down this tick (pad, read from the game's own pad read)
    uint64_t chord_rb_ms; // when RB went down for that chord press (B4's camera ring), 0 if not known
    bool leave_held;     // a leave input is still held (the chord's buttons, B, the open key, Backspace): B7
    int tab_jump;        // keys 1, 2, 3: that tab; -1 none
    int speed_step;      // keys - and =: -1 or +1; 0 none
    bool fast, precise;  // Shift / Ctrl held while flying with the keyboard
    bool any;            // any button, key or stick this tick (the faded playing bar comes back)
    int hold_btn;        // the button whose hold is filling (a Btn), or -1
    float hold;          // 0..1 for hold_btn (FH2_HUD_HOLD)
    bool keyboard;       // the last input came from the keyboard or mouse (the layer decides the prompts)
    bool redo;           // 1.0: Ctrl+Shift+Z went down this tick (Ctrl+Z alone is X's tap, undo)
    bool action;         // 1.0: Ctrl+Enter went down this tick (Action, as Y held; Enter alone is Y)
    int roll;            // 1.0: [ held -1, ] held +1 (Tools: Advanced only), else 0
    bool level;          // 1.0: \ went down this tick (Tools: Advanced only): level the picture
    // 0.2.1: A, X, Y or R3 let go this tick, and what its press saw (Trace=1 logs it: the dry run's SAVED holds).
    struct PressNote {
        int btn;              // a Btn, or -1: none let go this tick
        uint32_t ms;          // how long it was down
        uint16_t ticks;       // ticks it was down
        uint16_t masked;      // ... of which the state gave it a hold
        uint16_t not_allowed; // ... input wasn't allowed
        uint16_t no_pad;      // ... with no pad read (or the window not in front)
        bool masked_at_press, ignored, fired;
    } note;
};

// XINPUT_STATE as ReadPad fills it (CamProbe mod_input.inc).
struct PadState {
    uint32_t packet;
    uint16_t buttons;
    uint8_t lt, rt;
    int16_t lx, ly, rx, ry;
};
static_assert(sizeof(PadState) == 16, "XINPUT_STATE");

// Game thread, every tick. `allowed` is input_allowed() (or open_allowed() while closed, for the chord only):
// when false, everything but the chord, chord_rb_ms and leave_held reads zero. `hold_mask` is the Btn bits that
// have a hold action in the state now (SPEC 5.2). `pad` may be null (no pad, or the pad read is off).
void input_frame(const PadState* pad, bool front, bool allowed, uint32_t hold_mask, uint64_t now_ms, InputFrame& out);
void input_reset();                                 // forget held buttons (on opening, after a pause, on a tab change)
void input_set_chord(uint32_t pad_bits, uint32_t vk, uint32_t mods); // the bindings (store, on_rebind)
bool input_leave_held(); // game thread: the last input_frame's leave_held (the tick passes it as TickInfo.leave_held)

// =====================================================================================================================
// 7. Keys and shots (SPEC 7.4, 7.5)
// =====================================================================================================================

enum KeyKind : uint8_t {
    KEY_FREE   = 0, // a place and a look direction, in the car's level frame
    KEY_FOLLOW = 1  // round the car's target point: azimuth, radius, height, and where the car sits in the frame
};

// 0.2.4: how the camera gets to a key from the one before (SPEC 25). Key 1 has none. The numbers are kept on disk.
enum KeyMotion : uint8_t {
    MOTION_SMOOTH      = 0, // the monotone cubic of SPEC 7.5: it glides through the keys (every shot before 0.2.4)
    MOTION_LINEAR      = 1, // a steady move
    MOTION_EASE_IN     = 2, // starts slowly
    MOTION_EASE_OUT    = 3, // settles onto the key
    MOTION_EASE_IN_OUT = 4, // starts and ends slowly
    MOTION_CUT         = 5, // stays on the key before, then jumps here at this key's time
    MOTION_COUNT
};

// One key. Every key is stored in the car's level frame, so a kept shot plays round the car wherever it is next.
struct Key {
    float t;          // seconds from the shot's start; keys[0].t == 0, strictly increasing
    uint8_t kind;     // KeyKind
    uint8_t motion;   // 0.2.4: a KeyMotion, how the camera arrives here (0.2.3's reserved[0]: 0, Smooth)
    uint8_t reserved[2];
    float mm;         // focal length, kMinMm..kMaxMm
    // KEY_FOLLOW
    float azimuth;    // degrees, unwrapped (an orbit goes 0, 90, 180; never folded into 0..360)
    float radius;     // metres from the vertical axis through the target point, 1..3000
    float height;     // metres above the target point
    float frame_yaw;  // degrees: the look turned this far right of the target (the car sits left of centre)
    float frame_pitch; // degrees: the look turned this far up from the target
    // KEY_FREE
    float ex, ey, ez; // metres: the eye, x right, y up, z forward from the car's position
    float yaw;        // degrees: 0 looks along the car's forward axis, positive turns right (unwrapped)
    float pitch;      // degrees: positive looks up, -85..85
    float roll;       // 1.0: degrees, -90..90; positive tilts the picture's top to the right (Tools: Advanced)
    float focus;      // SPEC 26: metres to what is sharpest; 0 = on the car (every key made before it)
    float aperture;   // SPEC 26: the f-number; 0 = off (every key made before it)
};

// Focus and aperture (SPEC 26; DOF.txt section 4). The focus is a distance in metres, or 0 for "on the car": the
// eye's distance to the car's target point, worked out every frame. The aperture is an f-number, or 0 for off. The
// game's depth of field takes its focal length from the field of view on the same 24 mm-high frame as the zoom's mm.
inline constexpr double kApertureMin  = 0.7;    // the least f-number the game is ever given ...
inline constexpr double kApertureMax  = 64.0;   // ... and the most; between keys, "off" counts as this
inline constexpr double kApertureHeld = 45.0;   // an aperture is on only under this (so off to f/2.8 opens up smoothly)
inline constexpr double kFocusMinM    = 0.5;    // the nearest focus ...
inline constexpr double kFocusMaxM    = 2000.0; // ... and the furthest
// An aperture as a key or the camera keeps it: 0 (off) unless it is a number under f/45; never under f/0.7.
inline double lens_aperture(double f) {
    return !(f > 0) || !(f < kApertureHeld) ? 0.0 : f < kApertureMin ? kApertureMin : f;
}
// A focus as a key or the camera keeps it: 0 (on the car), or 0.5 to 2000 m.
inline double lens_focus(double m) {
    return !(m > 0) || !std::isfinite(m) ? 0.0 : m < kFocusMinM ? kFocusMinM : m > kFocusMaxM ? kFocusMaxM : m;
}
// An aperture in stops, for moving between two: the logarithm of the f-number, off counting as f/64.
inline double aperture_stops(double f) { return std::log(lens_aperture(f) > 0 ? lens_aperture(f) : kApertureMax); }
// What the game is given (DOF.txt 3.1): it divides by 1/f - 1/focus and by the f-number, so the focus is never
// nearer than three focal lengths (or 0.5 m) nor beyond 2000 m, and the f-number stays within 0.7 to 64.
inline double focus_written(double m, double mm) {
    const double three = 3.0 * mm / 1000.0; // three focal lengths, in metres
    const double lo    = three > kFocusMinM ? three : kFocusMinM;
    return !(m > lo) ? lo : m > kFocusMaxM ? kFocusMaxM : m;
}
inline double aperture_written(double f) {
    return !(f > kApertureMin) ? kApertureMin : f > kApertureMax ? kApertureMax : f;
}
// What a thin lens keeps sharp, for LENS's readout: from near_m to far_m (infinity: to the horizon), for a focal
// length in mm on a 24 mm-high frame, a focus distance and an f-number, with a circle of confusion of 0.03 mm.
struct SharpRange {
    double near_m, far_m;
};
inline SharpRange sharp_range(double mm, double focus_m, double f_number) {
    const double f = mm / 1000.0;
    const double h = f * f / (f_number * 0.00003) + f; // the hyperfocal distance
    return {focus_m * (h - f) / (h + focus_m - 2.0 * f), focus_m < h ? focus_m * (h - f) / (h - focus_m) : INFINITY};
}

struct Shot {
    uint32_t count; // 0..kMaxKeys
    Key keys[kMaxKeys];
};
inline float shot_length(const Shot& s) { return s.count ? s.keys[s.count - 1].t : 0.0f; }
// A key's motion as the evaluator and the screens read it: a number this build doesn't know is Smooth.
inline int key_motion(const Key& k) { return k.motion < MOTION_COUNT ? k.motion : MOTION_SMOOTH; }

// The car's target point: what Follow keys circle and look at, Settings::target_height above the car's position.
V3 target_point(const CarPose& car);
// A key as a world pose round the car, and the camera's state as a key (camera.cpp).
Pose key_pose(const Key& k, const CarPose& car);
// Fills a key's other form from its own kind's (SPEC 7.4): a KEY_FOLLOW key gets its eye, yaw and pitch; a KEY_FREE
// key gets its azimuth (folded into -180..180), radius, height and frame angles. Pure (camera.cpp).
void key_fill(Key& k);
// The evaluator (shot.cpp; pure): the shot at t seconds, clamped to 0..length. Each segment moves by the motion of
// the key it arrives at (0.2.4, SPEC 25): Smooth is the monotone cubic per channel of SPEC 7.5, the others go
// straight from key to key on their own curve, and a Cut stays on the key before. Whatever the mix, no channel ever
// passes beyond the keys either side of it; a shot's ends ease in and out unless a motion says otherwise.
Pose shot_eval(const Shot& s, const CarPose& car, double t);

// =====================================================================================================================
// 8. The director's frame (SPEC 4, 6): spine's main.cpp drives it; the tabs' modules run inside it
// =====================================================================================================================

// 1.0 appends TAKES, SAVED and LENS, so the number keys 1-6 are the enum (the design's KB/MOUSE). The bar shows them
// in its own order, without the ones not on this build or setting: tabs_shown.
enum Tab : int { TAB_RECIPES, TAB_SHOT, TAB_SCENE, TAB_TAKES, TAB_SAVED, TAB_LENS, TAB_COUNT };

// One tick of the director's own frame, game thread.
struct Frame {
    uint64_t n;      // tick number
    uint64_t now_ms; // the adapter's real-time clock (shots run on it: the game's own time is 0 when frozen)
    double dt;       // real seconds since the last tick, 0..kDtMax
    CarPose car;     // this tick's (when car.valid is false, the last good one, and nothing moves round it)
    InputFrame in;   // gated (SPEC 5.4)
    uint32_t hud;    // hud_status bits this tick
};

// What a tab's frame tells the session (SPEC 6.3).
struct TabOut {
    bool busy;            // something plays or a choice is open: B and X go to the tab next tick
    uint32_t hold_mask;   // the Btn bits with a hold action in the tab's state now (for the next tick)
    bool to_shot;         // RECIPES kept a recipe: switch to SHOT
    bool play_scene;      // SCENE's Y: play the shot (the session shows SHOT's playing screen)
    bool play_done;       // SHOT's playback ended or was stopped this tick
    bool leave;           // B with nothing for the tab to stop: leave Director Mode
    int play_slot;        // 1.0: SAVED's Y: play this slot (1-based; 0 none) on SHOT's playing screen
    bool action;          // 1.0: Y held (Ctrl+Enter): play it as Action (the shot, SCENE's, or play_slot)
    bool stay_on_shot;    // 0.2.4: the playback stopped (play_done) because a key was added at the playhead: SHOT
                          //   stays the tab, even when SCENE's Y started the playback
};

// main.cpp (spine)
void session_tick();         // the director's frame, after restore's tick; ops' tick detour calls it
int session_tab();           // a Tab
int tabs_shown(int out[TAB_COUNT]); // 1.0: the bar's tabs, in its order; returns how many (any thread)
void session_request(int r); // any thread: a Request bit (below), taken by the next session_tick
uint32_t session_opens();    // any thread: how many times Director Mode has started opening this launch
// 1.0: watch saved slot `slot` (1-based) round the car: the title screen's list and MODS > Saved cinematics. Closed,
// Director Mode opens by itself once the game is in free roam with the car standing still, plays it as Action and
// leaves; open (away in the pause menu), it plays it when the game carries on and stays open. Any thread.
void session_watch(int slot);

enum Request : int {
    REQ_TOGGLE,       // the platform's hotkey (F3 or LB+RB+X): open, or leave (SPEC 5.5's de-duplication)
    REQ_TOUR_RESET,   // MODS > Run the tour again
    REQ_FEEL,         // Camera feel changed on the Mods page
    REQ_TIPS,         // Tips changed on the Mods page
    REQ_PAGE_PUT_BACK, // MODS > Put everything back now (the ledger's own request is posted beside it): its tip card
    REQ_WATCH,        // 1.0: a saved slot to watch (session_watch)
    REQ_TOOLS,        // 1.0: Tools changed on the Mods page (LENS comes or goes)
    REQ_COUNT
};

// =====================================================================================================================
// 9. The camera (SPEC 7.3; camera.cpp)
// =====================================================================================================================

enum CamFeel : int { FEEL_SMOOTH, FEEL_NORMAL, FEEL_SNAPPY };
enum CamSpeed : int { SPEED_SLOW, SPEED_NORMAL, SPEED_FAST };

struct CamState {
    Pose pose;       // what the override writes this frame
    bool follow;     // Follow car
    int speed;       // CamSpeed
    double mm;       // focal length
    // Follow car's place round the target point (car level frame), kept while follow is on
    double azimuth, radius, height, frame_yaw, frame_pitch;
    bool gliding;    // moving to a target over a fixed time (a key, back to the car, a recipe, the open ease)
    bool cut;        // a jump this frame: the override sets the motion-blur reset (camera.md 3.1.7)
    double roll;     // 1.0: degrees, -90..90, positive tilts the picture's top to the right; 0 level
    double dist_m;   // from the target point
    bool far_warn;   // dist_m > Settings::far_warning_m for 2 s (cleared under 90 % of it). Not "far": windows.h
                     //   defines far and near as nothing
    double focus_m;  // SPEC 26: metres to what is sharpest; 0 = on the car (dist_m, each frame)
    double aperture; // SPEC 26: the f-number; 0 = off (the default: nothing is written anywhere)
};

void cam_open(const Pose& game, const CarPose& car);    // on opening: start from the game's own camera
void cam_fly(const Frame& f);                           // the sticks fly it (SHOT, SCENE): free or Follow car
void cam_glide(const Pose& to, double seconds);         // ease there (smootherstep), no stick input meanwhile;
                                                        //   0 s is a cut (CamState.cut for that frame)
void cam_glide_key(const Key& k, const CarPose& car, double seconds); // to a key, taking its zoom and Follow; 0 s
                                                        //   is a cut
void cam_put(const Pose& p);                            // a pose made elsewhere (recipes, playback), no ease; never
                                                        //   a cut by itself
void cam_back_to_car(const CarPose& car);               // hold R3: behind it, level, normal zoom (a cut); it posts
                                                        //   TIP_BACK_AT_CAR itself
void cam_set_follow(bool on, const CarPose& car);
void cam_cycle_speed(int dir);                          // +1 (L3) wraps Slow, Normal, Fast; -1 (the - key) steps
                                                        //   down and +2 (the = key) steps up, neither wrapping
void cam_zoom(int steps, double seconds);               // the d-pad's focal stops (SPEC 7.3.5)
void cam_roll_by(double degrees);                       // 1.0: tilt the picture (Tools: Advanced), within +/-90
void cam_set_roll(double degrees);                      // 1.0: 0 levels it
void cam_frame_end(const Frame& f);                     // every tick after the tab: a glide's step, the far
                                                        //   warning, the cut flag, the 3 km limit (SPEC 4.1)
const CamState& cam();
Key cam_key(const CarPose& car, float t);               // the camera as a key (its Follow setting and zoom)
bool cam_at_key(const Key& k, const CarPose& car);      // the camera is on that key (not MOVED)
// SPEC 26: the camera's focus and aperture (LENS's rows). A glide under way stops where it is, as for the roll.
void cam_set_focus(double metres);                      // 0 puts it back on the car
void cam_step_focus(int dir);                           // about 5 % nearer (-1) or further (+1); from "on the car",
                                                        //   from the car's distance now
void cam_step_aperture(int dir);                        // through Off, f/1, f/1.4 ... f/22, stopping at the ends
void cam_toggle_aperture();                             // off, and back to the last value (f/4 the first time)

// =====================================================================================================================
// 10. SHOT, undo and RECIPES (SPEC 7.4-7.7; shot.cpp, recipes.cpp)
// =====================================================================================================================

enum PlayState : int { PLAY_NONE, PLAY_PLAYING, PLAY_PAUSED, PLAY_END_HOLD };

void shot_load(const Shot& s);                // the kept shot at start-up (no undo entry)
const Shot& shot_get();
void shot_enter(const Frame& f, bool from_lens = false); // SHOT became the tab: glide to the current key (from LENS,
                                                         // a camera changed there stays as it is: MOVED)
void shot_frame(const Frame& f, TabOut& out); // SHOT's buttons (SPEC 5.3), playback, MOVED
void shot_play(const Frame& f);               // play from the start (also SCENE's Y)
void shot_stop();                             // stop playing, on the key it was nearest
void shot_restore(const Shot& s);             // undo: the shot as it was; the camera stays (MOVED)
// RECIPES' A, or SAVED's A on a used slot (`slot` its number, 1-based): `keys` becomes the shot (an undo entry);
// false if empty.
bool shot_keep(const Shot& keys, int slot = 0);
int shot_current();                           // the key the bar shows, -1 for none
bool shot_moved();                            // the camera left the current key
int shot_play_state();                        // a PlayState
double shot_play_t();                         // seconds into the playback
// LENS's KEY, TIME and MOTION rows (SPEC 25.1): left or right (`dir`) on the current key, whether or not the camera
// is still on it. `row` is LENS_KEY, LENS_TIME or LENS_MOTION; `edge`: the d-pad went down this tick (else it is its
// repeat, which only TIME runs on with). With no key yet: the ERROR sound.
void shot_key_row(const Frame& f, int row, int dir, bool edge);
void shot_key_run_end();                      // LENS became the tab: the next change of TIME is a new undo entry
// 0.2.3: Vista's cards on cue (include\vista\vista_shots.h). The session calls it once a tick, after its frame.
// While the mode is open (`open`) and the shot plays, is paused or holds its last key, Vista is told which shot
// (`slot`: the saved slot playing, 1-based, 0 for the player's own; `name`: the slot's, or null), how far in it is
// and how long, with VISTA_SHOT_CLEAN for an Action take (`clean`). The first tick after that, once, it's told the
// shot stopped, however it stopped.
void shot_tell(bool open, int slot, const char* name, bool clean);

// Undo, shared by every tab: X undoes the newest change whatever the tab (SPEC 7.7).
enum UndoWhat : int {
    UNDO_KEY_ADDED,    // a = the key's number (1-based)
    UNDO_KEY_REPLACED,
    UNDO_KEY_DELETED,
    UNDO_RECIPE_KEPT,
    UNDO_LENGTH,       // shorter / longer while playing
    UNDO_LOOK, UNDO_TRAFFIC, UNDO_TIME, UNDO_WEATHER, UNDO_CLOCK, UNDO_SPEED, UNDO_LEAVE,
    UNDO_SLOT_SAVED, UNDO_SLOT_REPLACED, UNDO_SLOT_DELETED, // 1.0, a = the slot's number
    UNDO_KEY_TIME,     // 0.2.4, a = the key's number: one run of changes to its TIME (LENS's row)
    UNDO_KEY_MOTION,   // 0.2.4, a = the key's number: its MOTION changed
    UNDO_TAKE_KEPT, UNDO_TAKE_DELETED, // 0.3.0, a = the take's number (TAKES)
    UNDO_SLOT_OPENED,  // 0.3.4, a = the slot's number: SAVED's A made that slot the shot
    UNDO_WHAT_COUNT
};
enum UndoKind : int { UNDO_SHOT, UNDO_SCENE, UNDO_SLOT, UNDO_TAKE };

struct SceneValues {   // SCENE's rows (SPEC 10); every value an index into scene.cpp's tables
    int32_t look;      // 0 As it was, 1..7 the looks, -1 Custom (time or weather changed by hand)
    int32_t traffic;   // 0 As it was, 1 Off
    int32_t time_min;  // -1 As it was, else minutes into the day, 0..1425 in steps of 15
    int32_t weather;   // a WeatherPick
    int32_t clock;     // 0 As it was (running), 1 Stopped
    int32_t speed;     // 0 Frozen, 1 One tenth, 2 Quarter speed, 3 Half speed, 4 Normal speed
    int32_t leave;     // 0 Put the world back, 1 Keep this scene
};

struct UndoEntry {
    int kind;          // UndoKind
    int what;          // UndoWhat
    int a;             // the key's number for the key entries
    Shot shot;         // UNDO_SHOT: the shot before the change (UNDO_SLOT: the slot's shot)
    SceneValues scene; // UNDO_SCENE: the rows before the change (UNDO_SLOT: the slot's scene)
    // 1.0, UNDO_SLOT: the slot (0-based) and what it held before the change. 0.3.0, UNDO_TAKE: `slot` is the kept
    // take's serial number and `slot_used` whether it was kept before the change (takes.cpp holds the take itself)
    int slot;
    bool slot_used;
    char slot_name[32];
    char slot_made[24];
};
void undo_push_shot(int what, int a);         // before a shot change: snapshots shot_get(); clears the redo stack
void undo_push_scene(const SceneValues& before, int what); // the same for the scene
bool undo_pop(UndoEntry& out);                // the newest entry, removed; false if none
int undo_depth();
void undo_clear();                            // the undo ring and the redo stack
// 1.0: redo (Ctrl+Shift+Z). An undo pushes the state it undid onto the redo stack (the same kind, what and a, with the
// shot or scene as it was before the undo); a redo pops it and pushes the state it replaces back onto the undo ring
// (undo_push_entry, which keeps the redo stack). Any new change (undo_push_shot or _scene) clears the redo stack.
void redo_push(const UndoEntry& e);           // game thread (the session's undo)
bool redo_pop(UndoEntry& out);
int redo_depth();
void undo_push_entry(const UndoEntry& e);     // onto the undo ring, keeping the redo stack (the session's redo)
void undo_push_change(const UndoEntry& e);    // a new change of another kind (UNDO_SLOT): pushed, redo cleared

enum RecipeGroup : int { GROUP_STILLS, GROUP_MOVES, GROUP_COUNT };
inline constexpr int kRecipesPerGroup = 6;

struct Recipe {
    const char* name;  // line 1, capitals, 40 at most: "HERO"
    const char* line2; // 64 at most: "Front corner, low · a still"
    int group;         // RecipeGroup
    int key_count;     // 1 for a still, 2 or 3 for a move
    Key keys[3];       // in the car's level frame; a still's one key has t = 0
};

// The sticks' changes to a recipe while it's on screen (SPEC 7.6.3), applied to all its keys.
struct RecipeAdjust {
    double azimuth;      // degrees round the car
    double radius_scale; // 0.4..3
    double height;       // metres, -1..10
    double frame_yaw, frame_pitch; // degrees, -25..25
};

const Recipe& recipe(int group, int index);                     // index 0..kRecipesPerGroup-1
void recipe_keys(const Recipe& r, const RecipeAdjust& a, Shot& out); // the recipe as a shot, adjusted
void recipes_open(const Frame& f);            // on opening: Hero, eased in from the game's camera
void recipes_enter(const Frame& f);           // RECIPES became the tab
void recipes_frame(const Frame& f, TabOut& out);
int recipes_group();
int recipes_index();
bool recipes_playing();                       // a move plays (it loops)
double recipes_t();                           // seconds into the move
double recipes_length();                      // the current move's length in seconds (0 for a still)

// =====================================================================================================================
// 11. SCENE (SPEC 10; scene.cpp)
// =====================================================================================================================

enum SceneRow : int { ROW_LOOK, ROW_TRAFFIC, ROW_TIME, ROW_WEATHER, ROW_CLOCK, ROW_SPEED, ROW_LEAVE, ROW_COUNT };
enum WeatherPick : int { WX_AS_IT_WAS, WX_CLEAR, WX_CLOUDY, WX_THREATENING, WX_STORM, WX_COUNT };

// The game's own scene now, read by ops on the game thread (SPEC 10.7).
struct SceneNow {
    bool valid;
    float tod_s;        // the time of day, seconds (TOD+0x10)
    bool clock_stopped; // TOD+0x24
    int weather_sev;    // 0 Clear, 1 Cloudy, 2 Threatening, 3 Storm: the nearest of the four atmosphere values
    bool traffic_on;    // CarSpawnModule+0x1DC != 0
    float game_speed;   // CGameManager+0x48
    double car_mps;     // the car's speed
};
bool ops_scene_now(SceneNow& out);           // ops.cpp (spine), game thread

void scene_load(const SceneValues& v);       // the kept scene at start-up
const SceneValues& scene_get();
void scene_open(const Frame& f);             // the mode is open: the kept rows are applied (GAME SPEED: Frozen)
void scene_enter(const Frame& f);            // SCENE became the tab
void scene_frame(const Frame& f, TabOut& out);
void scene_restore(const SceneValues& v);    // undo: the rows as they were, applied through the levers
void scene_set(const SceneValues& v, const char* why); // 1.0: the same, logged with `why` (a saved slot's scene)
void scene_closed();                         // the mode closed: forget which levers are on (the ledger gave them back)
int scene_selected();                        // the selected SceneRow
bool scene_row_dim(int row);                 // the row is grey: its lever is off this session, or GAME SPEED with
                                             //   the car moving (SPEC 10.2)
const SceneNow& scene_now();                 // the newest ops_scene_now this module read (valid false before)

// =====================================================================================================================
// 12. The screens (SPEC 11; ui.cpp). ui_build is pure, so the UI test builds every state without a game.
// =====================================================================================================================

// What the screens show, gathered by the session from every module each tick.
// 0.3.0 TAKES: one row of the tab's list, and what the tab is playing (takes.cpp fills them; section 16 has the rest).
inline constexpr int kMaxKeptTakes = 8;                 // TAKE 1 .. TAKE 8
inline constexpr int kMaxTakeRows  = 2 + kMaxKeptTakes; // the last drive, the one before, the kept takes
enum TakeRowKind : uint8_t { TAKE_ROW_LAST, TAKE_ROW_BEFORE, TAKE_ROW_KEPT };
struct TakeRow {
    uint8_t kind;   // a TakeRowKind
    uint8_t number; // TAKE_ROW_KEPT: 1..kMaxKeptTakes
    float length;   // seconds
    char when[12];  // TAKE_ROW_KEPT: when it was kept, "18:30" today or "9 Nov" (ASCII)
};
// TAKE_LOADING (0.3.9): a take's car is being brought to its start; the take hasn't started for the player yet.
enum TakePlay : int { TAKE_IDLE, TAKE_PLAYING, TAKE_PAUSED, TAKE_LOADING };
// =====================================================================================================================
// 10b. SAVED (1.0; saved.cpp): the cinematic slots
// =====================================================================================================================

inline constexpr int kMaxSlots     = 20; // SlotCount's limit in DirectorMode.ini
inline constexpr int kDefaultSlots = 10;

struct SlotInfo {
    bool used;
    char name[32];     // ASCII: the look ("Golden hour"), the time, or "As it was"; the sample's own
    char made[24];     // ASCII: "6 Nov 2026 18:30", local time
    Shot shot;         // 2 keys or more when used
    SceneValues scene; // speed is always 0 (Frozen)
};

// LENS (1.0; lens.cpp): the camera's zoom and roll on the panel, with Tools: Advanced; focus and aperture: SPEC 26.
// After the camera's four rows, three of the shot's current key (SPEC 25.1): which key, when the camera gets to it and
// how. Those change the key itself, at once (shot_key_row).
enum LensRow : int { LENS_ZOOM, LENS_ROLL, LENS_FOCUS, LENS_APERTURE, LENS_KEY, LENS_TIME, LENS_MOTION, LENS_ROW_COUNT };
void lens_enter(const Frame& f);
void lens_frame(const Frame& f, TabOut& out);
int lens_selected();

// Session notes for testers (1.0; notes.cpp): opt-in, plain sentences with times, no names or places.
enum NoteCount : int { NC_OPEN, NC_STILL, NC_PLAY, NC_KEY, NC_ACTION, NC_UNDO, NC_REDO, NC_BACK, NC_SAVE, NC_REFUSAL,
                       NC_COUNT };
std::atomic<int>& live_notes();               // the Mods page's Session notes row, live
void notes_init(const wchar_t* work_dir, int on); // fh2mod_init
bool notes_on();
void notes_event(const char* fmt, ...) DM_PRINTF(1, 2); // game thread: one line, timed
void notes_count(NoteCount c);                // game thread: for the summary
void notes_change(int what, int a);           // game thread: an UndoWhat as it's pushed (a sentence and a count)
void notes_summary(bool stuck);               // game thread: each time the mode closes

void saved_load(const wchar_t* work_dir);     // fh2mod_init, after store_load: reads every slot file
int saved_count();                            // the slots shown (SlotCount)
int saved_used();                             // how many of them are used
const SlotInfo* saved_slots();                // kMaxSlots of them (the screens read the first saved_count())
const SlotInfo& saved_slot(int i);            // 0-based
int saved_selected();
void saved_enter(const Frame& f);             // SAVED became the tab: on the first empty slot
void saved_frame(const Frame& f, TabOut& out);
void saved_snapshot(int slot, UndoEntry& e);  // the slot as it is now, into e (slot, slot_used, name, made, shot, scene)
void saved_apply(const UndoEntry& e);         // undo and redo: the slot becomes what e holds (its file follows)

struct UiInput {
    uint64_t now_ms;
    uint64_t input_ms;   // now_ms of the last tick InputFrame.any was true (the faded playing bar comes back), 0 none
    bool keyboard;       // FH2_HUD_KEYBOARD: key caps
    int tab;             // a Tab
    bool bar_hidden;     // the clean frame (View)
    bool card;           // L3 held (I held), until L3, B or View closes it: the controls card for this tab
    int leave_countdown; // 3, 2, 1 during LEAVE_COUNTDOWN, else 0
    bool leaving;        // MODE_LEAVING (the bar is gone)
    float hold;          // the filling hold ring, 0..1, and which button: a Btn or -1
    int hold_btn;
    // the camera
    bool follow;
    int speed;           // CamSpeed
    int mm;              // focal length, rounded
    bool far_warn;       // CamState.far_warn
    double far_m;
    int world_speed;     // SceneValues::speed (the chip: WORLD FROZEN, SLOW MOTION, WORLD RUNNING)
    // RECIPES
    int rec_group, rec_index;
    bool rec_playing;
    double rec_t, rec_length;
    // SHOT
    int shot_count;
    int shot_current;    // -1 for none
    bool shot_moved;
    float key_t[kMaxKeys];
    double shot_length;
    int play_state;      // a PlayState
    double play_t;
    bool play_from_scene;
    // SCENE
    SceneValues scene;
    int scene_row;       // the selected SceneRow
    SceneNow scene_now;  // for "As it was" values and the at-rest rule
    bool row_dim[ROW_COUNT]; // a row whose lever failed its checks, or GAME SPEED while the car moves
    // 1.0
    int tabs[TAB_COUNT]; // the bar's tabs in order (tabs_shown); tab_count 0: RECIPES, SHOT, SCENE
    int tab_count;
    const SlotInfo* slots; // SAVED: saved_slots(), slot_count of them shown
    int slot_count;
    int slot_sel;
    int play_slot;       // the saved slot playing on SHOT's playing screen (1-based), 0 none
    int action_countdown; // Action's 3, 2, 1 (the bar gone), else 0
    bool action;         // Action plays: nothing of Director Mode's on screen
    double action_len;   // the length of what Action plays, for the countdown's label
    int lens_row;        // LENS: the selected LensRow
    double roll;         // the camera's roll, degrees (LENS, and the focal length's chip)
    // 0.2.4
    uint8_t key_motion[kMaxKeys]; // each key's KeyMotion (the rail's last word, LENS's MOTION row)
    // SPEC 26: focus and aperture (LENS's rows, line 1 and the focal length's chip)
    double aperture;     // the camera's f-number; 0 off (and 0 whenever lens_off is set: nothing is blurred then)
    double focus_m;      // its fixed focus distance, metres; 0: on the car, which is far_m away
    int lens_off;        // FOCUS and APERTURE are grey: 1 their checks failed at start-up, or Focus=0 in the ini;
                         //   2 the game refused the hold when the aperture was first turned on
    // 0.3.0 TAKES (takes_fill_ui)
    TakeRow take_rows[kMaxTakeRows]; // the list: the last drive, the one before, then the kept takes, newest first
    int take_count;      // how many rows it has (0: no drive yet)
    int take_sel;        // the selected row
    int take_style;      // the camera: a TakeStyle
    int take_play;       // a TakePlay: a take of the tab's plays or is paused
    TakeRow take_now;    // ... which one
    double take_t;       // ... and how far in it is, seconds (take_now.length is its length)
    bool take_can_pause, take_can_skip; // A pauses and left/right skip while it plays (TakePause, TakeSkip)
};

// One built frame: the state, which parts to show and the per-frame values. The texts it points to live in its
// own arena, so it must not be copied (ui.cpp compares two by content).
struct HudFrame {
    FH2HudState state;
    uint32_t parts;      // FH2_HUD_PART_ bits to show
    bool playhead;       // FH2_HUD_PLAYHEAD to set this frame ...
    float playhead_at;   // ... to this
    float hold;          // FH2_HUD_HOLD
    char arena[4096];
    uint32_t used;
    HudFrame() = default;
    HudFrame(const HudFrame&)            = delete;
    HudFrame& operator=(const HudFrame&) = delete;
};

void ui_build(const UiInput& in, HudFrame& out); // pure: no platform calls, no globals but the tip queue's state
void ui_frame(const UiInput& in);                // game thread: build, compare, push (SPEC 11.1's order rules)
void ui_closed_frame(uint64_t now_ms);           // game thread, while closed: out-of-mode tips, then nothing
void ui_mode_opened();                           // the mode opened: its screens begin, and TIP_HOLD_VIEW at the
                                                 //   third opening (called before the session adds this one to
                                                 //   Progress.opens). The session posts TIP_SHOW_BAR and counts
                                                 //   Progress.clean_hints itself
void ui_mode_closed();                           // hide everything (the out-of-mode tip may follow)
void ui_refuse_off(Refusal v = REFUSE_OFF);      // 0.1.6: REFUSE_ONLINE too (online play, nothing started)
                                                 // the hotkey's thread, Director Mode OFF (no tick): REFUSE_OFF's
                                                 //   tip alone for 3 s (SPEC 4.1); the only UI call off the game thread
// A refusal's tip card text as one line (before and after joined by a space), for the gate's log line. False, with
// `out` empty, for the refusals that show nothing (NONE, PAUSED, PHOTO, NO_HUD). Pure; any thread.
bool ui_refusal_text(Refusal v, char* out, std::size_t n);

// Messages on the tip card (SPEC 11.3), in their order of precedence.
enum TipId : int {
    // refusals: always shown, the ERROR sound; out of the mode on the tip card alone for 3 s
    TIP_REFUSE,          // a = a Refusal
    TIP_WORLD_CHANGED,   // "Director Mode closed: the world changed." / "Your work is kept."
    TIP_KEY_LIMIT,       // "A shot holds up to 16 keys"
    TIP_LENGTH_LIMIT,    // "A shot is 2:00 at most": a key, or room for one, past 2:00
    TIP_PLAY_REFUSED,    // SCENE's Y with fewer than 2 keys; a = the key count (0 or 1)
    TIP_NOTHING_TO_UNDO,
    TIP_NEEDS_REST,      // a GAME SPEED change while the car moves
    TIP_ROW_OFF,         // a = the SceneRow whose lever is off this session
    TIP_NO_BAR,          // closed because the layer stayed off screen (the telemetry HUD: SPEC 4.5, 11.7)
    // confirmations, 2 s
    TIP_KEPT,            // a = the shot's key count
    TIP_UNDONE,          // a = an UndoWhat, b = the key's number
    TIP_REPLACED,        // a = the key's number
    TIP_DELETED,         // a = the key's number
    TIP_BACK_AT_CAR,
    TIP_BACK_TO_DRIVING, // out of the mode, after a normal leave
    // contextual tips, once each (Settings > MODS > Tips turns them off)
    TIP_ONE_MORE_KEY,
    TIP_STICKS,          // a = the current key's number
    TIP_STILLS,
    TIP_WEATHER,
    TIP_SLOWMO,
    TIP_FAR,
    TIP_HOLD_VIEW,
    TIP_SHOW_BAR,        // the clean frame's first three times, 1.5 s
    // confirmations of the Mods page's actions, out of the mode once the game's HUD is back (0.1.4). Last, so the
    // saved Progress.tips_seen bits keep their meaning; slot_of puts them with the confirmations.
    TIP_PUT_BACK_DONE,   // MODS > Put everything back now
    TIP_TOUR_RESET,      // MODS > Run the tour again; a = 1 while Tips is off (the tour only shows with Tips on)
    // 1.0, appended (slot_of lists each): a confirmation and a refusal
    TIP_REDONE,          // a = an UndoWhat, b = the key's number
    TIP_NOTHING_TO_REDO,
    TIP_SAVED,           // confirmation: a = the slot's number
    TIP_SLOT_REPLACED,   // confirmation: a = the slot's number
    TIP_SLOT_DELETED,    // confirmation: a = the slot's number
    TIP_SAVE_REFUSED,    // refusal: a = the shot's key count (0 or 1)
    TIP_SLOT_USED,       // refusal: A tapped on a used slot; a = the slot's number
    TIP_SLOT_EMPTY,      // refusal: Y on an empty slot; a = the slot's number
    TIP_ACTION_HINT,     // contextual: after a shot first plays, "Hold Y for Action"
    TIP_WATCH_STOP,      // out of the mode, as the menu cards: a slot waits to play until the car stops; a = slot
    TIP_SLOT_FINISHED,   // out of the mode, as the menu cards: a watched slot played; a = slot
    TIP_KEY_HERE,        // 0.2.4, refusal: A held on a paused playback can't add a key there. a = 0: another key is
                         //   within 0.1 s; a = the saved slot playing (1-based): it isn't the player's shot
    TIP_APERTURE_HINT,   // SPEC 26, contextual, once a launch (never marked as seen): what shows the blur best
    TIP_FOCUS_OFF,       // SPEC 26, refusal: FOCUS and APERTURE are off. a = 0: this session (the log says why);
                         //   a = 1: the game refused the hold when the aperture was turned on
    // 0.3.0 TAKES, appended (slot_of lists each)
    TIP_TAKE_REFUSED,    // refusal: a = a TakeRefusal; b = TR_TOO_FAR's distance in tenths of a km
    TIP_TAKE_KEPT,       // confirmation: a = the take's number
    TIP_TAKE_DELETED,    // confirmation: a = the take's number
    TIP_TAKE_ENDED,      // contextual, once: "Your car is where the take ended."
    TIP_JUST_DROVE,      // a milestone, once a launch: "You just drove: watch it on TAKES"
    TIP_LENS_KEYS,       // contextual, once a launch (never marked as seen): with Tools: Basic, after the player's
                         //   own shot has played, a key's time and motion are on LENS (SPEC 25.1)
    TIP_SLOT_OPENED,     // 0.3.4, confirmation: SAVED's A made a slot the shot; a = the slot's number
    TIP_COUNT
};
void tip_post(TipId id, int a = 0, int b = 0); // game thread

enum TourEvent : int { TOUR_RECIPE_CHANGED, TOUR_STICKS, TOUR_MOVES, TOUR_KEPT, TOUR_PLAYED };
void tour_event(TourEvent e);  // game thread
void tour_reset();             // game thread (REQ_TOUR_RESET)

// The MODS > Controls page: a heading per tab and its rows, from the same tables as the bar's prompts and the
// controls card (SPEC 11.5). Fills up to `max` rows; returns how many. fh2mod_init's thread.
int ui_controls_page(FH2PageRow* rows, int max);

// =====================================================================================================================
// 13. Settings and the kept work (SPEC 12; store.cpp)
// =====================================================================================================================

// DirectorMode.ini, read once in fh2mod_init (SPEC 12.1 lists every key and its default).
struct Settings {
    int trace;             // Trace
    int feel;              // CameraFeel: a CamFeel
    int tips;              // Tips: 1 on
    int invert_look;       // InvertLook
    double look_speed;     // LookSpeed, 0.25..4
    int start_tab;         // StartIn: TAB_RECIPES or TAB_SHOT
    int resume_ease;       // Resume: 1 Ease, 0 Instant
    int when_leave;        // WhenYouLeave: 0 PutBack, 1 KeepScene (SCENE's row starts on it)
    double countdown_kmh;  // CountdownKmh
    double far_warning_m;  // FarWarningM
    double far_limit_m;    // FarLimitM
    int mouse_look;        // MouseLook
    double target_height;  // TargetHeight: metres above the car's position that Follow looks at
    uint32_t open_vk, open_mods, open_pad;    // [Keys] OpenKey, OpenKeyMods, OpenPad
    uint32_t back_vk, back_mods;              // [Keys] PutBackKey, PutBackKeyMods
    // [Off switches] (D2): 0 turns that module off
    int pad_read, camera_fix, traffic, weather, time_of_day, speed_rows;
    int emergency_any_thread; // [Advanced] EmergencyAnyThread: never 1 in RC1
    int name_tags, racing_line; // 1.0 [Off switches] NameTags, RacingLine: hidden while open
    int slot_count;             // 1.0 SlotCount: SAVED's slots, 1..kMaxSlots (10)
    int tools;                  // 1.0 Tools: 0 Basic, 1 Advanced (LENS and the roll keys)
    int session_notes;          // 1.0 SessionNotes: 1 writes session-notes.txt for testers
    int focus;                  // SPEC 26 [Off switches] Focus: 0 turns LENS's focus and aperture off
    int car_detail;             // 0.3.5 [Off switches] CarDetail: 0 keeps the car's driving detail while open
    int near_clip;              // 0.3.6 [Off switches] NearClip: 0 leaves the near clip to the game's camera
    // 0.3.0 [Takes]: each guess the TAKES tab rests on has its switch (takesprobe\PHASE3-BRIEF.txt)
    int takes;                  // Takes: 0 turns the recorder, the takes and the tab off
    int take_pause;             // TakePause: 1 A pauses a take and carries on; 0 A does nothing while it plays
    int take_skip;              // TakeSkip: a TakeSkip, how left and right skip 5 s
    int take_camera;            // TakeCamera: 1 Post (posed again after the game's update), 0 Tick
    double take_far_m;          // TakeFarM: a take that starts further than this from the car is refused
    int take_wait;              // 0.3.10 TakeWait: 1 every take of the tab's has its car brought first; 0 never
    int probe;                  // Probe: 1 turns the probe's keys (Ctrl+F5 and so on) on
};
enum TakeSkip : int { TSKIP_OFF, TSKIP_RELOAD, TSKIP_SETTIME };

// What the tour and the tips have done, kept across sessions.
struct Progress {
    int32_t tour;          // 0..3 the tour's steps 1-4 (RECIPES); 4 "That's your shot" (SHOT); 5 done
    uint32_t tips_seen;    // bit TipId for the contextual tips shown already
    int32_t opens;         // times Director Mode opened
    int32_t clean_hints;   // the clean frame's "Show the bar" hint, shown this many times (3 at most)
    int32_t first_launch_done; // the first launch's title-screen notice has been shown
    uint32_t tips_seen_hi;     // 1.0: tips_seen for TipIds 32-63 (TipsSeenHi)
};

const Settings& settings();                 // after store_load; never changes afterwards (except the live ones)
std::atomic<int>& live_feel();              // Camera feel, changed live by the Mods page row
std::atomic<int>& live_tips();              // Tips, the same
std::atomic<int>& live_tools();             // 1.0: Tools, the same (0 Basic, 1 Advanced)
std::atomic<int>& live_look();              // 1.0: Look, the same (InvertLook: 0 Normal, 1 Inverted)
Progress& progress();                       // game thread (store_load fills it first)
bool store_load(const wchar_t* fh2mods_dir); // fh2mod_init: DirectorMode.ini (written if missing), the kept work
void store_save_work();                     // game thread: copies the shot, the scene and the progress; the
                                            //   writer thread writes them (temp file, then rename)
void store_save_key(const char* section, const char* key, const char* value); // any thread: one ini key, queued
void store_flush();                         // waits until the writer has written everything (tests, leaving)
// 1.0: files of the mod's own (SAVED's slots), through the same writer thread, in the order asked.
const wchar_t* store_dir();                 // fh2-mods\DirectorMode
void store_write_file(const wchar_t* path, const char* text); // any thread: written as path.tmp, then renamed over it
void store_move_file(const wchar_t* from, const wchar_t* to); // any thread: renamed (replacing `to`); missing: nothing
bool store_read_text(const wchar_t* path, char* out, std::size_t n, std::size_t& got); // now, any thread
int store_shot_lines(const Shot& s, const SceneValues& v, char* out, std::size_t n); // work.txt's Scene and Key lines
bool store_parse_shot(char* text, Shot& s, SceneValues& v, const char*& why); // reads them back (text is changed)

// =====================================================================================================================
// 14. The platform adapter (SPEC 3.8, 12.3; adapter.cpp): every platform call goes through here (D2)
// =====================================================================================================================

bool adapter_init(const FH2ModApi* api, FH2Mod* mod, const wchar_t* fh2mods_dir); // fh2mod_init, after register_mod
// 0.1.6: online play with the player's "Load when playing online" on: only the logs, the ini, the tip card's layer, the
// open key (its press shows REFUSE_ONLINE) and the title-screen notice; no rows, pages, hooks or thread.
void adapter_init_online(const FH2ModApi* api, FH2Mod* mod, const wchar_t* fh2mods_dir);
const FH2ModApi* api();
FH2Mod* mod();
void* adapter_wait_for_code(); // worker thread: the platform's wait_for_code, without a time limit
PlatformOps* platform_ops();
uint64_t now_ms();                                   // any thread, monotonic, never 0
void log_line(const char* fmt, ...) DM_PRINTF(1, 2); // DirectorMode.log and platform.log
void log_own(const char* fmt, ...) DM_PRINTF(1, 2);  // DirectorMode.log only (the trace, per-second lines)
// The HUD layer (fh2mod_hud.h). hold_game_hud is the ledger's only (HOLD_HUD, through PlatformOps): B3.
bool hud_present();                                  // FH2Platform.HudLayer v1 was found and add_hud_layer worked
uint32_t hud_bits();                                 // hud_status: keeps the lease; any thread
uint32_t hud_status_seen();                          // the bits on_status last gave (the UI thread's copy)
bool hud_set(const FH2HudState& s);
bool hud_show(uint32_t parts);
bool hud_value(int which, float v);
bool hud_pulse();                                    // the shutter blink
bool hud_sound(uint32_t sound);
// 0.2.3: Vista.Shots (include\vista\vista_shots.h). Vista publishes it after Director Mode's fh2mod_init has returned
// (mods start in alphabetical order), so vista_find looks for it when a shot starts playing, each time until it's
// found; vista_shot is its shot(), and does nothing without it. Game thread.
void vista_find();
void vista_shot(uint32_t id, const char* name, float at, float length, uint32_t flags);

// =====================================================================================================================
// 15. The game operations (SPEC 7.2, 13; ops.cpp and hooks\*.inc): the only code that touches game memory
// =====================================================================================================================

GameOps* game_ops();
bool ops_car(CarPose& out);                     // game thread: the player's car, pure reads (SPEC 7.2)
bool ops_pad(PadState& out);                    // game thread: the pad used last, this tick (SPEC 5.1)
bool ops_game_pose(Pose& out);                  // the game's own camera as PostUpdate last built it
void ops_set_pose(const Pose& p, bool cut);     // game thread, each tick before PostUpdate: the override's view
int ops_cam_index();                            // view 0's camera index now (0..4 the driving cameras), -1 unknown
int ops_cam_index_before(uint64_t ms);          // from the 1 s ring: the index the last tick before `ms` saw
bool ops_set_cam_index(int index);              // B4: SetActiveCamera, game thread, behind the override; false if
                                                //   refused (its checks, its off switch, an index outside 0..4)
bool ops_detail(bool on);                       // 0.3.5 (C16), game thread: the full-detail car on (photo mode's
                                                //   render settings) or off again; false if nothing was changed
int ops_render_under(void* sim, int raw);       // the gate's read: the render mode without Director Mode's own 7
bool ops_hook_on(HookId k);                     // that hook module is made and its switch is on
void ops_set_frame(void (*fn)());               // the director's frame, called by the tick detour after restore's

// =====================================================================================================================
// 16. 1.0 TAKES: the recorder and playing a drive back (takes.cpp, takefile.cpp; the game side in hooks\takes.inc).
//     From CamProbe P9 (mod_carrec.inc, mod_cinematic.inc and their specs carrec.md, cinematic.md): the recorder
//     samples the player's car at the game's own 5 a second with its own packet builder; a take is a
//     Replay::SingleObjectReplay file (.fcx) played through a <CarRecording carid="player1"> cinematic on the test
//     scene global/cinematic_test_scene, with no Director, so Director Mode's camera stays on top.
// =====================================================================================================================

enum RecBoundsKind : int { RB_UNREADABLE, RB_CACHED, RB_DEFAULTS, RB_UNKNOWN };
// The physics world's bounds, which CMsgCarPosRaw's X and Z are quantised in (carrec.md 3.6). Y is fixed.
struct RecBounds {
    int kind;
    float min[4], max[4];
};
inline bool rec_bounds_known(const RecBounds& b) { return b.kind == RB_CACHED || b.kind == RB_DEFAULTS; }
inline bool rec_bounds_same(const RecBounds& a, const RecBounds& b) {
    return rec_bounds_known(a) == rec_bounds_known(b) && a.min[0] == b.min[0] && a.min[2] == b.min[2] &&
           a.max[0] == b.max[0] && a.max[2] == b.max[2];
}

// One sample of the player's car: the raw state the game's builder packs, and its own packet.
struct RecSample {
    double t;          // the game clock, seconds (CGameManager+0x40)
    float pos[4];      // dyn-0x390
    float rows[3][4];  // dyn-0x380, -0x370, -0x360
    float vel[4];      // dyn-0x350, m/s
    float in[5];       // the controls dyn+0xDF8: throttle, brake, steering, clutch, handbrake
    uint8_t in17;      // dyn+0xDF8+0x17
    uint8_t gear;      // dyn+0xAA1
    float engine;      // dyn+0x148
    float redline;     // dyn+0x1CC
    bool game_ok;      // the game's builder made `game`
    uint8_t game[21];  // its CMsgCarPosRaw, with the bounds `b`
    RecBounds b;
};

// What the recorder reads each tick (cheap: a few guarded reads).
struct RecTick {
    bool ok;        // the chain from the CForza global to the car could be read and is the player's
    double clock;   // CGameManager+0x40
    void* gm;
    void* sim;
    void* car;
    void* dyn;
    void* pw;       // the physics world
    bool paused;    // CGameManager+0x28
    bool replay;    // a rewind or a View replay plays
    float pos[3];
    float speed_mps;
};

// takefile.cpp: pure, no game (tests\takefile_test.cpp).
void take_quat(const float r0[4], const float r1[4], const float r2[4], float q[4]); // the builder's quaternion
void take_encode(const RecSample& s, const RecBounds& b, uint8_t out[21]);           // CMsgCarPosRaw (carrec.md 3.5)
void take_decode_pos(const uint8_t* p, const RecBounds& b, double out[3]);
// The .fcx: `pk[i]` the packet of sample i at time `t[i]` seconds from the take's start (t[0] = 0). `ghost`: the
// hero car doesn't collide (CamProbe's version D: a CMsgCollidableState written in twice).
void take_fcx(std::string& o, const float* t, const uint8_t (*pk)[21], int n, bool ghost);
struct TakeXml {
    const char* recording;  // RecordingFile, e.g. "dm_take.fcx"
    double start;           // the recording's StartTime (0, or a skip's offset)
    double length;          // the recording's last sample time
    const float* pos;       // the car's position at `start` (the cinematic's PosX/Y/Z)
    bool lod0;              // UseLOD0
    const char* note;       // the XML comment
};
// The cinematic: no Director, one CarRecording on player1, no 'false' key before the timeline ends (CamProbe's E: the
// car is handed back still moving), timeline length - start + 0.05 s.
void take_xml(std::string& o, const TakeXml& x);
double take_xml_duration(const TakeXml& x);
void take_placeholder_fcx(std::string& o); // a two-sample still recording at the origin, never played
void take_placeholder_xml(std::string& o); // an empty cinematic, never played

// The game side (ops.cpp, hooks\takes.inc), game thread unless said.
bool ops_takes_checked(bool& recorder, bool& takes); // any thread: the start-up checks of their sites passed
bool ops_rec_tick(RecTick& out);
bool ops_rec_sample(RecSample& s, const char** why); // the builder (guarded; off for the session after a fault)
bool ops_rec_bounds(void* pw, RecBounds& b);
int ops_game_sees(const char* game_path);            // CFileSys::Exists: 1 yes, 0 no, -1 couldn't ask
struct CinPoll {
    bool ok;          // the component could be asked
    uint32_t state;   // its load state 0..4
    bool failed;      // the file couldn't be read (the resource's state 6)
    bool ready;       // IsCinematicReady
    bool finished;    // IsFinished (once ready)
    bool playing;     // IsPlaying (once ready)
    float t;          // GetTime
    float duration;   // the timeline's length, once ready (0 before)
};
bool ops_cin_load(const char* file, char* why, std::size_t n); // the test scene: unload, fields, Load
bool ops_cin_poll(CinPoll& p);
bool ops_cin_play();
bool ops_cin_set_time(float t);                  // Cinematic::SetTime(cin, t, 0): a seek (PR4)
void ops_cin_end(char* note, std::size_t n);     // Stop, the car-control value back, Unload, the fields back
bool ops_cin_busy();                             // a take's cinematic is loaded (any thread)
bool ops_car_flags(uint8_t out[4]);              // car+0x50F5, +0x59BA, +0x59C9, +0x59C8 (read only)
// The camera while a take plays (PR5), hooks\camera.inc.
enum TakeCam : int {
    TCAM_TICK, // Director Mode's camera as always: posed in the tick, from the car as the tick read it
    TCAM_POST, // the same framing, posed again in PostUpdate from the car as it is after the game's update
    TCAM_GAME, // the game's own camera (the override writes nothing)
    TCAM_COUNT
};
void ops_take_camera(int style);
struct PostStats {
    uint32_t frames;  // frames posed in PostUpdate since the last reset
    double sum_m;     // how far the PostUpdate eye was from the tick's, summed
    double max_m;
};
void ops_post_stats(PostStats& out, bool reset);

// takes.cpp
void takes_init(const FH2ModApi* api, FH2Mod* mod); // fh2mod_init: claim the take files (set_file placeholders)
void takes_tick(const Frame& f, int mode, bool front); // game thread, every tick, every mode (after the session)
bool takes_playing();                               // a take is being written, loaded or played (any thread)
// 0.3.9, game thread: the car as it was when the take was started, while the take's car is brought to its start
// (the camera stays with it); null at any other time.
const CarPose* takes_hold_car();

// restore.cpp: a take plays. While relaxed, world_moved (not strict) lets the car move any distance and the gate's
// verdict and render mode change (Trace logs them); the identity checks still close.
void set_take_relax(bool on);
bool take_relaxed();
bool take_speed(float v); // game thread, MODE_OPEN: HOLD_SPEED to v whatever the car's speed (a take's)

// ---- 0.3.0: the TAKES tab (SPEC 27; takes.cpp, takecam.cpp, and the kept take's text in takefile.cpp) ---------------

// The cameras a take is watched from, in the tab's order, and their names on line 2 ("Camera  < Chase >").
enum TakeStyle : int {
    TSTYLE_CHASE,      // behind and a little above, looking past the car
    TSTYLE_LOW_CHASE,  // the same, low and close
    TSTYLE_HELICOPTER, // high and behind, a long lens
    TSTYLE_ORBIT,      // a slow circle round the car at eye height
    TSTYLE_YOUR_SHOT,  // SHOT's keys round the moving car, once, then held on the last key (2 keys or more)
    TSTYLE_FREE,       // the sticks fly while the drive plays
    TSTYLE_COUNT
};
inline constexpr const char* kTakeStyleNames[TSTYLE_COUNT] = {"Chase", "Low chase", "Helicopter",
                                                              "Orbit", "Your shot", "Free"};
// A style's own small state: the heading it looks along (it lags the car's, so corners read), the speed its distance
// follows, and the road's slope under the car. `on` false starts it afresh on the car (a new take, a skip, a jump).
struct TakeCamState {
    bool on;
    double heading; // degrees
    double speed;   // m/s
    double slope;   // rise per metre forward, from the car's pitch
};
// takecam.cpp, pure: the style's pose from the car's pose now, `t` seconds into the take, `dt` since the last call.
// False for TSTYLE_FREE (the sticks fly it: cam_fly), for YOUR SHOT with fewer than 2 keys, and for a car that can't
// be used; `out` is left alone then.
bool take_cam_pose(int style, TakeCamState& st, const CarPose& car, const Shot& shot, double t, double dt, Pose& out);

// Why the tab won't play or keep a take (TIP_TAKE_REFUSED's a; ui.cpp has the cards).
enum TakeRefusal : int {
    TR_NO_DRIVE,     // no drive of 2 s or more yet
    TR_CINEMATIC,    // another cinematic is on the game's test scene
    TR_OTHER_MAP,    // recorded on the other map (the mainland against Storm Island)
    TR_TOO_FAR,      // it starts further than TakeFarM from the car
    TR_FILES,        // the game doesn't see the take's files (PR1)
    TR_SHOT_PLAYING, // a shot, a saved slot or Action is playing
    TR_FULL,         // kMaxKeptTakes are kept already
    TR_FAILED,       // anything else: the log says what
    TR_COUNT
};

// takefile.cpp, pure: a kept take as text (fh2-mods\DirectorMode\takes\take-NN.txt): a version line, when it was kept,
// the map, the bounds its game packets were made with, the count, a line a sample (the raw state, and the game's own 21
// bytes where it had them for those bounds), and a checksum of everything above it.
inline constexpr int kTakeMaxSamples = 301; // 60 s at 5 a second
void take_text(std::string& o, int number, const char* kept, uint32_t map, const RecSample* s, int n);
// Reads it back: false with `why` for anything but a whole, unchanged file of this version. `kept` holds 20 characters.
bool take_parse(const char* text, char* kept, uint32_t& map, RecSample* s, int max, int& n, const char*& why);

int ops_cin_other();                 // game thread: 1 the test scene holds a cinematic that isn't Director Mode's (a
                                     //   take would unload it), 0 it's free, -1 it couldn't be asked
bool takes_tab();                    // any thread: the tab shows (Takes=1 and both start-up checks passed)
void takes_enter(const Frame& f);    // TAKES became the tab
void takes_frame(const Frame& f, TabOut& out);
void takes_stop(const char* why);    // game thread: a take the tab plays stops now, the world frozen again (leaving)
void takes_opened();                 // the mode opened: the milestone tip, once a launch, after a drive of 10 s
void takes_fill_ui(UiInput& u);      // the tab's part of UiInput
void takes_snapshot(int serial, UndoEntry& e); // undo and redo: whether that kept take is there now
void takes_apply(const UndoEntry& e);          // ... and it becomes what e says (kept again, or deleted again)
void takes_cost(double us);          // game thread: what the session's tick just cost (the minute's line, Trace=1)

} // namespace dm
