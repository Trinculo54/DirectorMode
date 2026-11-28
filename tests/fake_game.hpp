// Director Mode: the put-back harness's fake platform and fake game, behind the same interfaces the real ones use
// (dm::PlatformOps, dm::GameOps). Owner: spine (SPEC.txt sections 15 (a), 17). Ported from
// _scratch\director\restore\tests\fake_game.hpp to director.hpp, with what 0.1.0 adds: the identities the gate reads
// (simulation, view 0, the camera director, the car's dynamics, the replay recorder, the event context module), the
// track, the replay stream's id and mode, the render mode, the gate's verdict and the settle step's "settled", the
// leave input, and GameOps::keep.
//
// The fake follows CamProbe's findings where they matter to putting things back:
//  - the controllers' input-context stacks are owner-keyed, only the front entry counts, PopContext(owner) erases the
//    entry of that owner nearest the front, and the game pushes its own C0 entry while paused;
//  - SetGameSpeed is a store the game keeps until something sets it again; a new world comes with speed 1;
//  - the camera cache is rebuilt by the game every frame, and the PostUpdate detour writes over it after;
//  - the replay controls rewrite the speed every frame while a replay plays;
//  - the HUD layer's hold is counted and has a lease.
// Faults are real SEH exceptions (a write to a PAGE_NOACCESS page), raised inside the fake game's operations before or
// after they change anything, as a crash inside the game's code would be.
#pragma once

#include "director.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace fake {

// ---- fault and event points ------------------------------------------------------------------------------------
// Every fake operation has an id; F_TAKE + h is take(h), and so on.
constexpr int F_READ      = 0;
constexpr int F_TAKE      = 1;
constexpr int F_GIVE      = F_TAKE + dm::HOLD_COUNT;
constexpr int F_CHECK     = F_GIVE + dm::HOLD_COUNT;
constexpr int F_PLAIN     = F_CHECK + dm::HOLD_COUNT;
constexpr int F_KEEP      = F_PLAIN + dm::HOLD_COUNT;
constexpr int F_PREPARE   = F_KEEP + dm::HOLD_COUNT;
constexpr int F_HEARTBEAT = F_PREPARE + 1;
constexpr int F_WORKING   = F_PREPARE + 2;
constexpr int F_HUD       = F_PREPARE + 3; // the platform's hold_game_hud
constexpr int F_NOW       = F_PREPARE + 4; // the platform's clock (only while FakePlatform::now_point is set)
constexpr int F_COUNT     = F_PREPARE + 5;
std::string op_name(int op);

struct Fault {
    int op          = -1;
    int nth         = 1;     // the call that faults (1 = the first)
    bool after      = false; // after the operation changed the game, instead of before
    bool persistent = false; // every call from nth on
};
struct Event {
    int op  = -1;
    int nth = 1;
    std::function<void()> fn; // runs inside the operation, before it changes anything
};

struct Points {
    Fault fault;
    Event event;
    int calls[F_COUNT] = {};
    int raised         = 0;
    bool event_done    = false;
    void reset() {
        fault = Fault{};
        event = Event{};
        for (int& c : calls) c = 0;
        raised     = 0;
        event_done = false;
    }
    void hit(int op, bool after); // counts the call (before), runs the event, raises the fault
};

void raise_fault(); // a real access violation

// ---- the platform ------------------------------------------------------------------------------------------------
struct FakeHook {
    std::string name;
    uintptr_t rva;
    bool on;
};

class FakePlatform : public dm::PlatformOps {
public:
    uint32_t api   = 9;
    bool online    = false;
    uintptr_t base = 0x140000000ull;
    std::atomic<uint64_t> clock{100000};
    // Hooks.
    std::vector<FakeHook> hooks;
    uintptr_t refuse_rva = 0;            // hook_* refuses the hook at this rva
    int enable_fail_at   = -1;           // enable_all switches on hooks [0, k), then fails
    std::function<void()> during_enable; // runs after each hook switched on (the game keeps running meanwhile)
    int enable_calls = 0, disable_calls = 0;
    // The HUD layer.
    std::mutex hud_mu;
    int hud_holds     = 0; // 0 or 1: one mod's hold
    uint64_t hud_last = 0;
    uint32_t lease_ms = 5000;
    int lapses        = 0;
    bool hud_refuse   = false;
    bool hud_off      = false; // the hold is off this session: hold_game_hud returns 0, and a hold that was on is let go
    Points* points    = nullptr;
    bool now_point    = false; // now_ms is a fault point (single-threaded cases only)
    const char* log_fault = nullptr; // the next line logged with this in it faults first (once), as a fault in
                                     // the ledger's own code would
    // The log.
    std::mutex log_mu;
    std::vector<std::string> lines;
    FILE* out = nullptr;

    void reset();
    bool hook_on(uintptr_t rva) const;
    void set_hook(uintptr_t rva, bool on);
    bool any_hook_on() const;
    void lease_check();
    bool logged(const char* part);
    int count_logged(const char* part);
    int first_logged(const char* part); // the index of the first line with `part` in it, or -1
    bool hud_shown();

    uint32_t api_version() override { return api; }
    bool playing_online() override { return online; }
    uintptr_t game_base() override { return base; }
    void log(const char* line) override;
    uint64_t now_ms() override {
        if (now_point && points) points->hit(F_NOW, false);
        return clock.load();
    }
    void* hook_function(const char* name, uintptr_t rva, void* detour, void** original) override;
    void* hook_call(const char* name, uintptr_t rva, void* detour, void** original) override;
    void* hook_instruction(const char* name, uintptr_t rva, dm::InstrFn fn, void* user) override;
    int enable_all() override;
    int disable_all() override;
    int hold_game_hud(int hold) override;
    uint32_t hud_status() override;

private:
    void* make(const char* name, uintptr_t rva);
};

// ---- the game ----------------------------------------------------------------------------------------------------
constexpr uint32_t kOwner          = 0xC7A24E5B; // the game's name hash of "DirectorMode"
constexpr uint32_t kOwnerGamePause = 0x6109A895; // DisablePlayerCarControlsWrapper (the game's own C0)
constexpr uint32_t kBase           = 0xFFFFFFFFu;
constexpr uintptr_t RVA_TICK = 0x1075490, RVA_PAD = 0x1075580, RVA_CAMERA = 0xFE61C0, RVA_DVR = 0xB6B501;

struct FEntry {
    uint32_t owner, mask;
    bool operator==(const FEntry& o) const { return owner == o.owner && mask == o.mask; }
};
struct FObj {
    int id     = 0;
    bool alive = true;
};
struct FGm : FObj {
    float speed  = 1.0f;
    bool paused  = false;
    double clock = 0;
};
struct FCar : FObj {
    float pos[3]    = {100, 5, 200};
    float speed_mps = 0;
};
struct FSpawn : FObj {
    uint8_t mode = 3;
    int cars     = 20;
};
struct FWeather : FObj {
    int preset  = 2;
    bool frozen = false;
    float rain  = 0;
};
struct FTod : FObj {
    float t      = 43200;
    bool stopped = false;
};
struct FLabels : FObj {
    uint8_t hidden = 0;
};
struct FLine : FObj {
    int mode = 1;
};
struct FCam : FObj {};
// SPEC 26: the depth-of-field part of the render thread object, as its constructor builds it (DOF.txt 1.2 A). The
// object is made once and outlives every world.
struct FRt : FObj {
    uint8_t forced      = 0;                                     // rt+0x590: the game's "enabledof" option
    float built[6]      = {1.0f, 2.0f, 30.0f, 0.1f, 50.0f, 1.0f}; // rt+0x594..+0x5AB: the fingerprint ...
    uint8_t switches[2] = {1, 1};                                // ... rt+0x5AC, +0x5AD
    uint8_t override_on = 0;                                     // rt+0x5AE
    float focus = 1.0f, aperture = 1.0f;                         // rt+0x5B0, +0x5B4
    float tail          = 0.04f;                                 // rt+0x5B8
};

struct FWorld {
    int id;
    FGm* gm;
    FCar* car;
    FSpawn* spawn;
    FWeather* wx;
    FTod* tod;
    FLabels* labels;
    FLine* line;
    FCam* mc;
    // 0.1.0: the other identities the gate reads (only compared, never written)
    FObj* forza;
    FObj* sim;
    FObj* view0;
    FObj* dyn;
    FObj* rc;
    FObj* ctx_module;
};

// What the harness compares.
struct Snap {
    std::deque<FEntry> ctrl[9];
    int world;
    float speed;
    uint8_t traffic;
    int cars;
    int preset;
    bool frozen;
    float rain;
    float tod;
    bool stopped;
    uint8_t labels;
    int line;
    // SPEC 26: the render thread object's four values (not a world's: compared with what they were before opening)
    uint8_t dof_forced, dof_override;
    float dof_focus, dof_aperture;
};

class FakeGame : public dm::GameOps {
public:
    explicit FakeGame(FakePlatform& p) : P(p) {}
    FakePlatform& P;
    Points pts;
    // The game.
    std::deque<FEntry> ctrl[9];
    FWorld cur{};
    std::vector<FObj*> objs; // every object ever made (never freed during a run, so stale pointers stay readable)
    std::vector<Snap> fresh; // each world's values as it was made
    bool view0_split = true, photo = false, replay = false, free_roam = true;
    bool tick_blocked = false; // another mod's detour on the tick stopped calling on
    float throttle    = 0;
    int dead_writes   = 0; // writes to an object of a world that has gone: must stay 0
    // 0.1.0: the gate's reads, as the real read_world fills them from GateReads.
    uint32_t track    = 542; // R11
    uint32_t rec_gen  = 15;  // R8: a new world rebuilds the stream
    uint32_t rec_mode = 1;   // R8: 1 open world
    uint32_t ctx      = 2;   // R5: SingleplayerFreeroam
    int32_t render    = 3;   // R2: Race
    int32_t gate      = dm::REFUSE_NONE; // the per-tick subset's verdict while unpaused, apart from the settle terms
                                         // (read_world says busy while settled() is false, as the real gate does)
    int unsettle_ticks = 0;  // after an unpause, World.settled stays false this many frames (-1: never)
    int unsettle_left  = 0;
    bool leave_held    = false; // TickInfo.leave_held each frame
    bool rc1           = false; // prepare as the real ops do in 0.1.0: no DVR hook, no labels or racing line
    int plain_fails    = -1;    // give_back_plain fails for this hold (OP_FAILED): a write that isn't safe now
    // The camera.
    float cache[3]     = {};
    const float dir[3] = {3000, 120, 0}; // the director's camera, 3 km away
    std::atomic<FCam*> cam_target{nullptr};
    std::atomic<int> release_frames{0};
    uint64_t overrides = 0, cuts = 0;
    // The replay rate.
    std::atomic<float> dvr_rate{-0.5f};
    // Per-frame hooks and their modules' own switches.
    std::atomic<uint64_t> hb[dm::HOOK_COUNT];
    std::atomic<bool> working[dm::HOOK_COUNT];
    bool bad_code[dm::HOLD_COUNT] = {}; // prepare: this hold's code "doesn't match"
    int mask_bad_at               = -1; // take(MASK): controller k "doesn't look right after the push"
    uint64_t frames_run           = 0;
    // SPEC 26: the depth of field.
    FRt* rt = nullptr;   // the render thread object (made by reset, never by a new world)
    int focus_asked = 0; // calls of take(HOLD_FOCUS), refused ones too
    std::string dof_log; // every store to its four values, in order: f focus, a aperture, o override, e forced
    int dof_alone = 0;   // frames that ended with the override on and the camera not the director's: must stay 0
                         // (but for a give-back made to fail)

    void reset();
    void new_world();
    void set_paused(bool p);
    void set_replay(bool on);
    void frame(bool front = true, bool key = false);
    void game_cam(float out[3]) const;
    bool car_controllable() const; // c0-c7's front entries let the car's context (bit 0) through
    bool menus_work() const;       // ... and the menus' (bit 7)
    bool ours_on_pad() const;      // an entry of Director Mode's is on any controller
    bool ours_front_all() const;   // Director Mode's entry is the front on c0-c7
    bool settled() const;          // GATE part 4 B, as the fake models it
    FObj* fresh_obj();             // a new object (for the identity tests)
    Snap snap() const;

    // dm::GameOps
    bool prepare(dm::Features& f) override;
    bool read_world(dm::World& w) override;
    dm::Op take(dm::Hold h, const dm::Take& t, dm::Record& r) override;
    dm::Op give_back(dm::Hold h, dm::Record& r) override;
    dm::Op check(dm::Hold h, const dm::Record& r) override;
    dm::Op give_back_plain(dm::Hold h, dm::Record& r) override;
    uint64_t heartbeat(dm::HookId k) override;
    bool hook_working(dm::HookId k) override;
    dm::Op keep(dm::Hold h, dm::Record& r) override;

private:
    template <class T> T* make() {
        T* o  = new T();
        o->id = static_cast<int>(objs.size()) + 1;
        objs.push_back(o);
        return o;
    }
    void touch(const FObj* o) {
        if (!o->alive) ++dead_writes;
    }
    int count_ours(int i) const;
    void pop_owner(int i, uint32_t owner);
};

// The fake's detours (the platform "calls" them through FakeGame::frame).
void d_readpad(FakeGame& g);
void d_postupdate(FakeGame& g);
float d_dvr(FakeGame& g, float own);

// restore.cpp's per-step sentences go to dm::log_own; the harness sends them to the fake platform's log.
void set_log_target(FakePlatform* p);

} // namespace fake
