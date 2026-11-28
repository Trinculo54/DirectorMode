// Director Mode: the game operations, the only code that reads or writes game memory or calls game code (with the
// gate's reads, which go through the same guarded readers). Owner: spine (SPEC.txt section 17). What it does: SPEC.txt
// sections 7.2, 10.3, 10.7 and 13: GameOps (the ledger's takes and give-backs), the car, the pad, the camera's pose,
// the camera index, and the hook modules (hooks\tick.inc, pad.inc, camera.inc, camfix.inc), each fenced (D2): its
// byte checks, its off switch, its heartbeat and its manifest entry.
//
// Ported from _scratch\director\restore\src\game_ops_real.inc, which came from CamProbe (camprobe.cpp,
// mod_input.inc, mod_camera.inc, mod_timeworld.inc) and its specs (input.md, camera.md, timeworld.md); finished here:
// the car's position and speed from its dynamics (SPEC 7.2), the world from the gate's reads (SPEC 3.4), and the
// weather presets (CamProbe tw_wx_storm, generalised). "Ran in CamProbe" marks what its sessions proved in game;
// everything else is new and runs first in the dry run.
//
// Every address is for forza_durango_release_final.exe of 24 Nov 2015 as linked at 0x140000000; VA() maps it to this
// run's mapping (1.0: Proton and Wine can map the game elsewhere).
// Threads: prepare on the worker thread before any hook is on; read_world, take, give_back, check and keep on the
// game thread (the tick); HOLD_CAMERA's give_back and give_back_plain on any thread (the mod's own atomics, or one
// aligned store), and HOLD_FOCUS's give_back (four plain stores); the detours on the game's threads; the ops_
// functions on the game thread.
#include "director.hpp"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace dm {
namespace {

#include "hooks/memory.inc"
#include "hooks/sites.inc"

// ---- the classes and globals the operations use -------------------------------------------------------------------

constexpr uintptr_t VA_CFORZA_PTR = 0x1434ABA60; // CForza* (D1, F1)
constexpr uintptr_t VT_CFORZA     = 0x142C47AE0;
constexpr uintptr_t VT_GM         = 0x142C5F8C8; // CGameManager (CForza+0x48)
constexpr uintptr_t VT_SIM        = 0x142C5FAE0; // ForzaSimulation (CGameManager+0x10, D2)
constexpr uintptr_t VT_MCVIEW     = 0x142E6E890; // MultiCamView
constexpr uintptr_t VT_SIMVIEW    = 0x142E6F570; // SimulationView
constexpr uintptr_t VT_SPLITVIEW  = 0x142C66188; // SplitView (every free-roam view 0)
constexpr uintptr_t VT_FMULTICAM  = 0x142C6C840; // ForzaMultiCam (view+0x40)
constexpr uintptr_t VT_CMULTICAM  = 0x142E70080; // CMultiCam
constexpr uintptr_t VT_CAMPHOTO   = 0x142C6C578; // Camera::CCamPhotoMode
constexpr uintptr_t VT_FORZACAR   = 0x142C5CB80; // ForzaCar (view+0x20)
constexpr uintptr_t VT_DYN_A      = 0x142EB4BB8; // CCarDynamics (D14-D16: slots 0x270, 0x2E0, 0x288)
constexpr uintptr_t VT_DYN_B      = 0x142EB5E18; // its reference-counted form (D17-D19)
constexpr uintptr_t VA_INPUT_MGR  = 0x14365D7C8; // CControllerManager* (F2)
constexpr uintptr_t VT_INPUT_MGR  = 0x142E7A2E8; // (F3)
constexpr uintptr_t VA_PUSH_CONTEXT = 0x141073090; // PushContext(ctrl, mask, owner) (C1; ran in CamProbe P4)
constexpr uintptr_t VA_POP_CONTEXT  = 0x141072F60; // PopContext(ctrl, owner) (C2; ran in CamProbe P4)
constexpr uintptr_t VA_SET_SPEED    = 0x1402F6800; // CGameManager::SetGameSpeed(gm, xmm1), vtable slot 17 (C3, C3c)
constexpr uintptr_t VA_WATCH_PTR    = 0x1434D58C8; // CWatchReplayComponent* (R7)
constexpr uintptr_t VT_WATCH        = 0x142D38890;
constexpr uintptr_t VT_SPAWN        = 0x142CD2008; // EntityModel::CarSpawnModule (+0x1DC the spawn mode)
constexpr uintptr_t VA_DESPAWN_FEST = 0x1407257A0; // DespawnFestival(cs, u8 fade) (C4)
constexpr uintptr_t VA_DESPAWN_TRAF = 0x1407257E0; // DespawnTraffic(cs, u8 fade) (C5)
constexpr uintptr_t VA_SPAWN_BOTH   = 0x1407258E0; // InstantSpawnBoth(cs) (C6)
constexpr uintptr_t VT_WEATHER      = 0x142F64920; // Weather::WeatherManager (sim+0x488, D22; F4)
constexpr uintptr_t VA_WX_SET_CTRL  = 0x141981860; // Weather::SetControl(w, const WeatherControl*) (C7)
constexpr uintptr_t VA_TOD_SET_TIME = 0x14197AEC0; // TOD::SetTime(tod, float seconds, int remap) (C8)
constexpr uintptr_t VT_LABELS       = 0x142C818C0; // EntityModel::CarLabelModule (+0x70: 1 hides the name tags; C10)
constexpr uintptr_t VA_SET_LINE     = 0x140FDBC20; // SimulationView::SetRacingLineMode(view, u8 mode), slot 9 (C11)
constexpr uintptr_t VA_SPLIT_LINE   = 0x14034EC00; // SplitView's own slot 9, which passes the mode on to it (C11e)

constexpr uint32_t kOwner    = 0xC7A24E5B; // the game's name hash of "DirectorMode" (input.md 3.9's hash)
constexpr uint32_t kOwnerCut = 0x6109A895; // PlayerCarControlWrapper
constexpr uint32_t kOwnerCar = 0x8D4D37FF; // PlayerCarControl
constexpr uint32_t kOwnerCam = 0x8E6C3AE8; // CMultiCam::SetActiveCamera

// ---- the hook modules' shared state, and the module guard ---------------------------------------------------------

std::atomic<bool> g_on[HOOK_COUNT];     // each module's own off switch (a caught fault turns it off)
std::atomic<uint64_t> g_hb[HOOK_COUNT]; // runs of its detour since start
bool g_made[HOOK_COUNT];
bool g_sv[SV_COUNT];                    // prepare's re-check of the site table, per what a row serves
bool g_detail_on;                         // 0.3.5 (C16) prepare: the full-detail car's checks passed and CarDetail=1
std::atomic<void*> g_detail_sim{nullptr}; // the simulation whose render mode 7 is Director Mode's own
std::atomic<int> g_detail_before{-1};     // ... and the mode it had before (3, 4 or 6)

// The ops' only __try for whole operations (the readers have their own). No objects with destructors in it.
__attribute__((noinline)) bool guard(void (*fn)(void*), void* ctx, unsigned long* code) {
    __try {
        fn(ctx);
        return true;
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- the game's objects, looked up afresh each time (CamProbe camprobe.cpp 353-439) ------------------------------

struct Game {
    void* forza;
    void* gm;
    void* sim;
    void* view0;
    void* mc;
    void* car;
};
Game game() {
    Game g{};
    void* p = nullptr;
    if (!ptr_at(VA<void>(VA_CFORZA_PTR), 0, p) || !vtable_is(p, VT_CFORZA)) return g;
    g.forza = p;
    if (!ptr_at(g.forza, 0x48, p) || !vtable_is(p, VT_GM)) return g;
    g.gm = p;
    if (!ptr_at(g.gm, 0x10, p) || !vtable_is(p, VT_SIM)) return g;
    g.sim    = p;
    void* vb = nullptr;
    void* ve = nullptr;
    if (!rd_at(g.sim, 0x2D0, vb) || !rd_at(g.sim, 0x2D8, ve) || !vb || ve <= vb) return g;
    if (!ptr_at(vb, 0, p)) return g;
    if (!vtable_is(p, VT_MCVIEW) && !vtable_is(p, VT_SIMVIEW) && !vtable_is(p, VT_SPLITVIEW)) return g;
    g.view0 = p;
    if (ptr_at(g.view0, 0x20, p) && vtable_is(p, VT_FORZACAR)) g.car = p;
    if (!ptr_at(g.view0, 0x40, p) || (!vtable_is(p, VT_FMULTICAM) && !vtable_is(p, VT_CMULTICAM))) return g;
    void* c0 = nullptr;
    if (!vtable_is(g.view0, VT_SIMVIEW) && (!rd_at(g.view0, 0xC0, c0) || c0 != p)) return g;
    g.mc = p;
    return g;
}

#include "hooks/camera.inc"
#include "hooks/camfix.inc"
#include "hooks/pad.inc"
#include "hooks/tick.inc"
#include "hooks/takes.inc"
#include "hooks/focus.inc"

void* view0_mc() { return game().mc; }

// ---- the car (SPEC 7.2): pure reads of its dynamics -------------------------------------------------------------------

struct CarCache {
    uint64_t tick;  // the tick it was read on (0: never)
    CarPose pose;   // this tick's read (valid false if it wasn't sane)
    CarPose good;   // the last good one
    void* car;      // last tick's, for "steady"
    void* dyn;
    V3 pos;
    uint64_t ms;
};
CarCache g_car;

bool read_car(CarPose& c) {
    c          = CarPose{};
    const Game g = game();
    void* car  = g.car;
    int32_t kind = -1;
    void* dyn  = nullptr;
    if (!car || !rd_at(car, 0x4D08, kind) || kind != 0 || !ptr_at(car, 0x4C08, dyn)) return false;
    if (!vtable_is(dyn, VT_DYN_A) && !vtable_is(dyn, VT_DYN_B)) return false;
    float pos[4] = {}, rows[12] = {}, vel[4] = {};
    if (!read_ok(static_cast<char*>(dyn) - 0x390, pos, sizeof pos) ||
        !read_ok(static_cast<char*>(dyn) - 0x380, rows, sizeof rows) ||
        !read_ok(static_cast<char*>(dyn) - 0x350, vel, sizeof vel))
        return false;
    c.car    = car;
    c.dyn    = dyn;
    c.pos    = V3{pos[0], pos[1], pos[2]};
    c.row[0] = V3{rows[0], rows[1], rows[2]};
    c.row[1] = V3{rows[4], rows[5], rows[6]};
    c.row[2] = V3{rows[8], rows[9], rows[10]};
    c.vel    = V3{vel[0], vel[1], vel[2]};
    c.speed_mps = len(c.vel);
    make_level_frame(c);
    bool sane = finite3(c.pos) && finite3(c.vel) && std::fabs(c.pos.x) < 20000 && std::fabs(c.pos.z) < 20000 &&
                c.pos.y > -1000 && c.pos.y < 5000;
    for (int i = 0; i < 3 && sane; ++i) sane = finite3(c.row[i]) && std::fabs(len(c.row[i]) - 1.0) <= 0.05;
    const uint64_t ms = now_ms();
    const double dt   = g_car.ms && ms > g_car.ms ? (ms - g_car.ms) / 1000.0 : 0;
    const bool steady = g_car.car == car && g_car.dyn == dyn && g_car.ms && len(c.pos - g_car.pos) <= c.speed_mps * dt + 1.0;
    g_car.car = car;
    g_car.dyn = dyn;
    g_car.pos = c.pos;
    g_car.ms  = ms;
    c.valid   = sane && steady;
    return c.valid;
}

// This tick's car (read once a tick on the game thread, the last good one kept).
const CarPose& car_now() {
    const uint64_t t = ticks();
    if (g_car.tick != t || !t) {
        g_car.tick = t;
        if (!read_car(g_car.pose)) {
            if (!g_car.pose.car) {
                g_car.car = g_car.dyn = nullptr;
                g_car.ms              = 0;
            }
        } else g_car.good = g_car.pose;
    }
    return g_car.pose;
}

// ---- the controllers' input-context stacks (CamProbe mod_input.inc 398-529) -------------------------------------------

constexpr std::size_t INPUT_CTRL0 = 0x10, INPUT_CTRL_SIZE = 0x1300, INPUT_STACK = 0x38, INPUT_CONNECTED = 0x04,
                      INPUT_RAW = 0xBC, INPUT_LAST_USED = 0xAB28;
constexpr int INPUT_NCTRL = 9;
struct InputEntry {
    uint32_t owner, mask;
};
struct InputDeque {
    void* proxy;
    void** map;
    uint64_t mapsize, off, size;
};
struct InputStack {
    int n;
    InputEntry e[16];
    void* at[16]; // where each entry is (the plain-write fallback writes its mask in place)
};
using PushFn = void (*)(void* ctrl, uint32_t mask, uint32_t owner);
using PopFn  = void (*)(void* ctrl, uint32_t owner);

void* input_manager() {
    void* m = nullptr;
    if (!ptr_at(VA<void>(VA_INPUT_MGR), 0, m) || !vtable_is(m, VT_INPUT_MGR)) return nullptr;
    return m;
}
void* input_ctrl(void* mgr, int i) {
    return static_cast<char*>(mgr) + INPUT_CTRL0 + static_cast<std::size_t>(i) * INPUT_CTRL_SIZE;
}
bool read_stack(void* ctrl, InputStack& s) {
    s = InputStack{};
    InputDeque h{};
    if (!rd_at(ctrl, INPUT_STACK, h)) return false;
    void* cont = nullptr;
    if (!rd(h.proxy, cont) || cont != static_cast<char*>(ctrl) + INPUT_STACK) return false;
    if (!h.map || h.mapsize < 1 || h.mapsize > 4096 || (h.mapsize & (h.mapsize - 1)) || h.size > 16) return false;
    for (uint64_t k = 0; k < h.size; ++k) {
        const uint64_t pos   = h.off + k;
        const uint64_t block = (pos >> 1) & (h.mapsize - 1);
        void* bp             = nullptr;
        if (!rd(h.map + block, bp) || !bp) return false;
        s.at[k] = static_cast<char*>(bp) + (pos & 1) * sizeof(InputEntry);
        if (!rd(s.at[k], s.e[k])) return false;
    }
    s.n = static_cast<int>(h.size);
    return true;
}
int count_ours(const InputStack& s) {
    int n = 0;
    for (int k = 0; k < s.n; ++k) n += s.e[k].owner == kOwner;
    return n;
}
// Game calls, on the game thread only (PushContext may allocate and has no lock: input.md 3.7). A fault inside is
// caught by the ledger's guard round the whole operation.
void push(void* c, uint32_t mask) { reinterpret_cast<PushFn>(VA<void>(VA_PUSH_CONTEXT))(c, mask, kOwner); }
void pop(void* c) { reinterpret_cast<PopFn>(VA<void>(VA_POP_CONTEXT))(c, kOwner); } // never owner 0
bool pop_all(void* c) {
    InputStack s;
    for (int k = 0; k < 4; ++k) {
        if (read_stack(c, s) && count_ours(s) == 0) return true;
        pop(c);
    }
    return read_stack(c, s) && count_ours(s) == 0;
}

bool in_replay_viewer() {
    void* watch = nullptr;
    uint32_t id = 0;
    return ptr_at(VA<void>(VA_WATCH_PTR), 0, watch) && vtable_is(watch, VT_WATCH) && rd_at(watch, 0x40, id) && id;
}

void* labels_module() {
    const uintptr_t vts[1] = {VT_LABELS};
    void* m[1]             = {};
    return find_modules(vts, 1, m) ? m[0] : nullptr;
}

// The racing-line function in a view's vtable slot 9, only if it's the game's own for that kind of view: SetRacingLineMode
// for SimulationView and MultiCamView, SplitView's wrapper for SplitView (free roam's view 0; CamProbe Session 3).
void* line_fn(void* view) {
    void* vt = nullptr;
    void* fn = nullptr;
    if (!view || !rd(view, vt) || !rd_at(vt, 0x48, fn)) return nullptr;
    if ((vt == VA<void>(VT_SIMVIEW) || vt == VA<void>(VT_MCVIEW)) && fn == VA<void>(VA_SET_LINE)) return fn;
    if (vt == VA<void>(VT_SPLITVIEW) && fn == VA<void>(VA_SPLIT_LINE)) return fn;
    return nullptr;
}
// The simulation's views (sim+0x2D0 .. +0x2D8), at most 8; -1 if they can't be read.
int sim_views(void* sim, void*& begin) {
    void* end = nullptr;
    begin     = nullptr;
    if (!sim || !rd_at(sim, 0x2D0, begin) || !rd_at(sim, 0x2D8, end) || !begin || end < begin) return -1;
    const std::size_t bytes = static_cast<char*>(end) - static_cast<char*>(begin);
    if (bytes % 8) return -1;
    return bytes / 8 > 8 ? 8 : static_cast<int>(bytes / 8);
}
struct LineBlob { // HOLD_LINE's record: each view's racing-line style before (+0x88: 0 none, 1 full, 2 braking only)
    void* view[8];
    int32_t before[8];
};
static_assert(sizeof(LineBlob) <= sizeof(Record::blob), "LineBlob fits the record");

void* spawn_module() {
    const uintptr_t vts[1] = {VT_SPAWN};
    void* m[1]             = {};
    return find_modules(vts, 1, m) ? m[0] : nullptr;
}

// ---- the weather (CamProbe timeworld.md 3.6, mod_timeworld.inc tw_wx_storm and tw_wx_restore) -------------------

struct WeatherControl { // the game's control block, 0x3C bytes at w+0xE0
    uint8_t preset_on, _a[3];
    int32_t preset_index;
    uint8_t severity_on, _b[3];
    int32_t severity;
    uint8_t atmosphere_on, _c[3];
    float atmosphere;
    uint8_t road_on, _d[3];
    float road_wet;
    uint8_t rain_on, _e[3];
    float rain;
    uint8_t extra_on, _f[3];
    float extra;
    uint16_t tail0;
    uint8_t tail1, _g;
    float tail2;
    uint8_t tail3, _h[3];
};
static_assert(sizeof(WeatherControl) == 0x3C, "the weather control block is 0x3C bytes");
WeatherControl wx_tail(WeatherControl b) { // the standard tail FreezeCurrent and ReleaseControl use
    b.tail0 = 0;
    b.tail1 = 1;
    b.tail2 = 1.0f;
    b.tail3 = 1;
    return b;
}
struct WxView {
    WeatherControl block; // w+0xE0
    float atmos, road, rain;
    int32_t sel_a[4], sel_b[4];
    float sev_atmos[4];
    void* presets;
};
bool wx_read(void* w, WxView& v) {
    unsigned char b[0x1D0];
    if (!w || !read_ok(w, b, sizeof b)) return false;
    std::memcpy(&v.block, b + 0xE0, sizeof v.block);
    std::memcpy(&v.atmos, b + 0x08, 4);
    std::memcpy(&v.road, b + 0x18, 4);
    std::memcpy(&v.rain, b + 0x5C, 4);
    std::memcpy(v.sel_a, b + 0xA8, sizeof v.sel_a);
    std::memcpy(v.sel_b, b + 0xB8, sizeof v.sel_b);
    std::memcpy(&v.presets, b + 0x158, sizeof v.presets);
    std::memcpy(v.sev_atmos, b + 0x1C0, sizeof v.sev_atmos);
    return true;
}
void* weather_of(const Game& g) {
    void* w = nullptr;
    if (!g.sim || !ptr_at(g.sim, 0x488, w) || !vtable_is(w, VT_WEATHER)) return nullptr;
    return w;
}
// A preset's name (an MSVC std::string at entry+0x00: inline when its capacity at +0x18 is under 16).
void preset_name(const void* entry, char* out, std::size_t n) {
    unsigned char s[0x20];
    std::size_t k = 0;
    if (read_ok(entry, s, sizeof s)) {
        uint64_t size = 0, cap = 0;
        std::memcpy(&size, s + 0x10, 8);
        std::memcpy(&cap, s + 0x18, 8);
        k = size < n - 1 ? static_cast<std::size_t>(size) : n - 1;
        if (cap < 16) {
            if (k > 15) k = 15;
            std::memcpy(out, s, k);
        } else {
            const void* p = nullptr;
            std::memcpy(&p, s, sizeof p);
            if (!read_ok(p, out, k)) k = 0;
        }
    }
    out[k] = 0;
    for (std::size_t i = 0; i < k; ++i)
        if (out[i] < 0x20 || out[i] > 0x7E) out[i] = '?';
}
// The preset for a WeatherPick (SPEC 10.3): by name, else the first of that severity; -1 if there's none.
int find_preset(void* presets, int pick, int& sev_out, char* name_out, std::size_t name_n) {
    static const char* const kWant[WX_COUNT] = {nullptr, "Clear", "CloudyA", "ThreateningStormACloudyA", "StormBCloudyA"};
    sev_out = -1;
    if (!presets || pick <= WX_AS_IT_WAS || pick >= WX_COUNT) return -1;
    void* begin = nullptr;
    void* end   = nullptr;
    if (!rd_at(presets, 0x0, begin) || !rd_at(presets, 0x8, end) || !begin || end < begin ||
        (static_cast<char*>(end) - static_cast<char*>(begin)) % 0xC8)
        return -1;
    int count = static_cast<int>((static_cast<char*>(end) - static_cast<char*>(begin)) / 0xC8);
    if (count > 64) count = 64;
    const int want_sev = pick - 1; // Clear 0, Cloudy 1, Threatening 2, Storm 3
    int by_sev         = -1;
    for (int i = 0; i < count; ++i) {
        const char* e = static_cast<char*>(begin) + static_cast<std::ptrdiff_t>(i) * 0xC8;
        char nm[64];
        preset_name(e, nm, sizeof nm);
        int32_t sev = -1;
        rd_at(e, 0x64, sev);
        if (std::strcmp(nm, kWant[pick]) == 0) {
            sev_out = sev;
            std::snprintf(name_out, name_n, "%s", nm);
            return i;
        }
        if (by_sev < 0 && sev == want_sev) by_sev = i;
    }
    if (by_sev >= 0) {
        const char* e = static_cast<char*>(begin) + static_cast<std::ptrdiff_t>(by_sev) * 0xC8;
        preset_name(e, name_out, name_n);
        sev_out = want_sev;
    }
    return by_sev;
}
struct WxBlob { // what HOLD_WEATHER's record keeps
    WeatherControl block;
    float atmos, road, rain;
    int32_t sel_a[4], sel_b[4];
    int32_t prev_index; // the preset Director Mode set before the current one (-1: none)
    int32_t sev;        // the current preset's severity
};
static_assert(sizeof(WxBlob) <= sizeof(Record::blob), "the weather snapshot fits a record");

// ---- the time of day (CamProbe timeworld.md 3.5) ---------------------------------------------------------------------

struct TodBlob { // the time-of-day fields CamProbe's restore writes back
    float t, speed, target, tstart;
    uint8_t stopped, custom, has_target, realtime;
};
static_assert(sizeof(TodBlob) <= sizeof(Record::blob), "the time snapshot fits a record");
void* tod_of(const Game& g) {
    void* t = nullptr;
    return g.sim && ptr_at(g.sim, 0x480, t) ? t : nullptr;
}

// ---- prepare's re-check of the site table ---------------------------------------------------------------------------

void recheck_sites() {
    for (bool& b : g_sv) b = true;
    for (int i = 0; i < kSiteCount; ++i)
        if (!gate_site_check(i)) g_sv[kSites[i].serves] = false; // memory, else the exe on disk (0.1.5)
}

void log_manifest() {
    for (int i = 0; i < kManifestCount; ++i) {
        const ManifestRow& m = kManifest[i];
        const char* off      = nullptr;
        switch (m.id[0] == 'K' ? m.id[1] : 0) {
        case '1': off = g_made[HOOK_TICK] ? nullptr : "not made"; break;
        case '2': off = g_made[HOOK_PAD] ? nullptr : settings().pad_read ? "not made: its check failed" : "off in DirectorMode.ini"; break;
        case '3': off = g_made[HOOK_CAMERA] ? nullptr : "not made"; break;
        case '4': off = g_near_made ? nullptr : !settings().near_clip ? "off in DirectorMode.ini" : g_sv[SV_NEAR] ? "not made" : "off: its check failed"; break;
        default: break;
        }
        if (m.id[0] == 'C') {
            const int c = std::atoi(m.id + 1);
            if ((c == 4 || c == 5 || c == 6) && !(g_sv[SV_TRAFFIC] && settings().traffic))
                off = g_sv[SV_TRAFFIC] ? "off in DirectorMode.ini" : "off: its check failed";
            if (c == 7 && !(g_sv[SV_WEATHER] && settings().weather))
                off = g_sv[SV_WEATHER] ? "off in DirectorMode.ini" : "off: its check failed";
            if (c == 8 && !(g_sv[SV_TIME] && settings().time_of_day))
                off = g_sv[SV_TIME] ? "off in DirectorMode.ini" : "off: its check failed";
            if (c == 9 && !g_camfix_on) off = g_sv[SV_CAMFIX] ? "off in DirectorMode.ini" : "off: its check failed";
            if (c == 10 && !(g_sv[SV_LABELS] && settings().name_tags))
                off = g_sv[SV_LABELS] ? "off in DirectorMode.ini" : "off: its check failed";
            if (c == 11 && !(g_sv[SV_LINE] && settings().racing_line))
                off = g_sv[SV_LINE] ? "off in DirectorMode.ini" : "off: its check failed";
            if (c == 15 && !(g_sv[SV_FOCUS] && settings().focus))
                off = g_sv[SV_FOCUS] ? "off in DirectorMode.ini" : "off: its check failed";
            if (c == 16 && !g_detail_on) off = g_sv[SV_DETAIL] ? "off in DirectorMode.ini" : "off: its check failed";
        }
        log_line("Private site: %s %s at 0x%llX (%s): %s; to be replaced by %s.%s%s%s", m.id, m.name,
                 static_cast<unsigned long long>(m.va), m.kind, m.why, m.replaced_by, off ? " (" : "", off ? off : "",
                 off ? ")" : "");
    }
}

// ---- GameOps ---------------------------------------------------------------------------------------------------------

class RealGameOps final : public GameOps {
public:
    bool prepare(Features& f) override {
        f      = Features{};
        g_base = reinterpret_cast<char*>(platform_ops()->game_base());
        for (int k = 0; k < HOOK_COUNT; ++k) {
            g_on[k].store(true);
            g_hb[k].store(0);
            g_made[k] = false;
        }
        recheck_sites(); // the gate logged every mismatch already; this only says which modules can run
        const Settings& s = settings();
        const bool chain  = g_sv[SV_GATE] && g_sv[SV_CHAIN] && g_sv[SV_CAR];
        if (chain && g_sv[SV_TICK]) f.hook[HOOK_TICK] = make_tick_hook();
        if (chain && g_sv[SV_PAD] && s.pad_read) f.hook[HOOK_PAD] = make_pad_hook();
        else if (!s.pad_read)
            log_line("Director Mode reads the pad from the controllers' own copy: PadRead=0 in DirectorMode.ini.");
        if (chain && g_sv[SV_CAMERA]) f.hook[HOOK_CAMERA] = make_camera_hook();
        f.hold[HOLD_MASK]  = chain && g_sv[SV_MASK] && kOwner != kOwnerCut && kOwner != kOwnerCar && kOwner != kOwnerCam;
        f.hold[HOLD_SPEED] = chain && g_sv[SV_SPEED];
        f.hold[HOLD_CAMERA] = f.hook[HOOK_CAMERA];
        f.hold[HOLD_TRAFFIC] = chain && g_sv[SV_TRAFFIC] && s.traffic;
        f.hold[HOLD_WEATHER] = chain && g_sv[SV_WEATHER] && s.weather;
        f.hold[HOLD_TIME]    = chain && g_sv[SV_TIME] && s.time_of_day;
        f.hold[HOLD_DVR]    = false; // never yet (SPEC 13.1)
        f.hold[HOLD_LABELS] = chain && g_sv[SV_LABELS] && s.name_tags;
        f.hold[HOLD_LINE]   = chain && g_sv[SV_LINE] && s.racing_line;
        f.hold[HOLD_OPEN] = f.hold[HOLD_HUD] = true;
        f.hold[HOLD_FOCUS] = chain && g_sv[SV_FOCUS] && s.focus; // SPEC 26: not fatal (LENS's two rows are grey)
        if (!s.focus) log_line("LENS's focus and aperture rows are off: Focus=0 in DirectorMode.ini.");
        g_detail_on = chain && g_sv[SV_DETAIL] && s.car_detail;
        if (!s.car_detail) log_line("The full-detail car is off: CarDetail=0 in DirectorMode.ini.");
        g_near_made = false; // 0.3.6 (K4): not fatal, and not one of the ledger's hooks (it writes nothing)
        if (f.hook[HOOK_CAMERA] && g_sv[SV_NEAR] && s.near_clip && !make_near_hook())
            log_line("The close near clip's hook couldn't be made, so in a cabin what is nearest the camera is cut away.");
        if (!s.near_clip) log_line("The close near clip is off: NearClip=0 in DirectorMode.ini.");
        g_camfix_on = chain && g_sv[SV_CAMFIX] && s.camera_fix;
        if (!s.traffic) log_line("SCENE's traffic row is off: Traffic=0 in DirectorMode.ini.");
        if (!s.weather) log_line("SCENE's weather row is off: Weather=0 in DirectorMode.ini.");
        if (!s.time_of_day) log_line("SCENE's time and clock rows are off: TimeOfDay=0 in DirectorMode.ini.");
        if (!s.camera_fix) log_line("Putting back the car camera the chord's RB changed is off: CameraFix=0 in DirectorMode.ini.");
        if (!s.name_tags) log_line("Hiding the name tags is off: NameTags=0 in DirectorMode.ini.");
        if (!s.racing_line) log_line("Hiding the racing line is off: RacingLine=0 in DirectorMode.ini.");
        log_manifest();
        return chain;
    }

    // The world, from the gate's reads (SPEC 3.4) and the car's dynamics (SPEC 7.2).
    bool read_world(World& w) override {
        w = World{};
        GateReads r;
        if (!gate_read(r)) return false;
        g_view0_mc.store(r.mc, std::memory_order_release);
        const CarPose& c = car_now();
        w.gm          = r.gm;
        w.car         = r.car;
        w.forza       = r.forza;
        w.sim         = r.sim;
        w.view0       = r.view0;
        w.mc          = r.mc;
        w.dyn         = r.dyn;
        w.rc          = r.rc;
        w.ctx_module  = r.ctx_module;
        w.cam_vt      = r.cam_vt;
        w.pos[0]      = static_cast<float>(r.car_pos.x);
        w.pos[1]      = static_cast<float>(r.car_pos.y);
        w.pos[2]      = static_cast<float>(r.car_pos.z);
        w.speed_mps   = c.car == r.car ? static_cast<float>(c.speed_mps) : 0.0f;
        w.paused      = (r.trusted & GR_GM) && r.gm_flags[0];
        w.view0_split = r.view0 && r.view0_vt == VA<void>(VT_SPLITVIEW);
        w.photo_cam   = r.cam_vt && r.cam_vt == VA<void>(VT_CAMPHOTO);
        w.replay      = (r.trusted & GR_VIEWER ? r.viewer : false) || r.speed < 0 ||
                   ((r.trusted & GR_STREAM) && r.stream_state == 3);
        w.track    = r.track;
        w.rec_gen  = r.rec_gen;
        w.rec_mode = r.rec_mode;
        w.ctx      = r.ctx;
        w.render   = r.render;
        // free_roam is the whole gate (open() asks it once more); gate is the per-tick subset of SPEC 9.2 (R1, R3, R4,
        // R5, R2, R8, R7, the camera class, the car pointer, R11 and the stacks), so the frozen car's position, which
        // the identity checks of world_moved compare anyway, can't close Director Mode by itself.
        w.free_roam = gate_decide(r) == REFUSE_NONE;
        GateReads sub = r;
        sub.car_sane  = true;
        if (sub.car) sub.car_kind = 0;
        if (sub.trusted & GR_VIEW) sub.trusted |= GR_CAR;
        w.gate = gate_decide(sub);
        // B1's re-take compares this one instead: while the game settles after a pause, game control, the block and
        // the owners on the stacks are what the settle step waits for, so they mustn't close the mode as well.
        GateReads re = sub;
        re.gc_owner  = nullptr;
        if (re.block > 0) re.block = 0;
        for (uint32_t& o : re.owners) o = 0;
        re.trusted |= GR_LOCK | GR_BLOCK | GR_STACKS;
        w.gate_retake = gate_decide(re);
        w.clock    = r.clock;
        uint32_t owners = 0;
        for (uint32_t o : r.owners) owners |= o;
        w.settled = (r.trusted & GR_LOCK) && !r.gc_owner && (r.trusted & GR_BLOCK) && r.block <= 0 &&
                    (r.trusted & GR_STACKS) && !(owners & 7u);
        w.valid = (r.trusted & GR_GM) && r.sim && r.view0 && r.mc;
        return w.valid;
    }

    Op take(Hold h, const Take& t, Record& r) override {
        switch (h) {
        case HOLD_CAMERA: {
            const Game g = game();
            if (!g.mc) return OP_GONE;
            r.obj = g.mc;
            r.gm  = g.gm;
            g_cam_release.store(0);
            g_cam_cut.store(true);
            g_cam_last.store(g.mc, std::memory_order_release);
            g_cam_target.store(g.mc, std::memory_order_release);
            return OP_OK;
        }
        case HOLD_MASK: return take_mask(t, r);
        case HOLD_SPEED: return take_speed(t, r);
        case HOLD_TRAFFIC: return take_traffic(t, r);
        case HOLD_TIME: return take_time(t, r);
        case HOLD_WEATHER: return take_weather(t, r);
        case HOLD_LABELS: return take_labels(t, r);
        case HOLD_LINE: return take_line(t, r);
        case HOLD_FOCUS: return take_focus(t, r);
        default: return OP_REFUSED; // HOLD_DVR: never yet
        }
    }

    Op give_back(Hold h, Record& r) override {
        switch (h) {
        case HOLD_CAMERA: // any thread: the mod's own atomics only; the game rebuilds its cache every frame
            g_cam_target.store(nullptr, std::memory_order_release);
            g_cam_release.store(2, std::memory_order_release);
            return OP_OK;
        case HOLD_MASK: return give_mask(r);
        case HOLD_SPEED: return give_speed(r);
        case HOLD_TRAFFIC: return give_traffic(r);
        case HOLD_TIME: return give_time(r);
        case HOLD_WEATHER: return give_weather(r);
        case HOLD_LABELS: return give_labels(r);
        case HOLD_LINE: return give_line(r);
        case HOLD_FOCUS: return give_focus(r); // any thread: four plain stores (hooks\focus.inc)
        default: return OP_NOTHING;
        }
    }

    Op check(Hold h, const Record& r) override {
        if (h == HOLD_SPEED) {
            const Game g = game();
            float s      = 0;
            if (!g.gm || g.gm != r.obj || !rd_at(g.gm, 0x48, s)) return OP_GONE;
            return same(s, r.wrote) || same(s, r.prev) ? OP_OK : OP_CHANGED;
        }
        if (h == HOLD_MASK) {
            void* mgr = input_manager();
            if (!mgr || mgr != r.obj) return OP_GONE;
            for (int i = 0; i < INPUT_NCTRL; ++i) {
                if (!(r.set & (1u << i))) continue;
                InputStack s;
                if (read_stack(input_ctrl(mgr, i), s) && count_ours(s) != 1) return OP_CHANGED; // unreadable: unknown
            }
        }
        return OP_OK;
    }

    // Any thread, the tick has stopped (or, on the game thread, the game's call keeps failing). Each is one aligned
    // store, after the same checks as the real give-back. Never used from another thread in RC1 (EmergencyAnyThread=0).
    // D2: they're in the manifest's C2 and C3 rows, and their off switches are those holds' own (SV_MASK, SV_SPEED):
    // a hold that is off is never taken, so there is nothing to write back.
    Op give_back_plain(Hold h, Record& r) override {
        if (h == HOLD_SPEED) {
            const Game g = game();
            float s      = 0;
            if (!g.gm || g.gm != r.obj || !rd_at(g.gm, 0x48, s)) return OP_GONE;
            if (r.before < 0) return OP_REFUSED; // a sign change needs CReplayManager::SetReverse: a game call
            if (!same(s, r.wrote) && !same(s, r.prev)) return same(s, r.before) ? OP_NOTHING : OP_CHANGED;
            // SetGameSpeed for a change that keeps the sign is exactly this store plus an empty stub (timeworld.md
            // 273-277: GameManagerBase::SetGameSpeed's vmovss at 0x140FC7DCB, then 0x1401DB440: ret), byte-checked
            // as C3d-C3f under SV_SPEED, so a mismatch turns the speed hold (and with it this fallback) off.
            return wr_at(g.gm, 0x48, r.before) ? OP_OK : OP_FAILED;
        }
        if (h == HOLD_MASK) {
            void* mgr = input_manager();
            if (!mgr || mgr != r.obj) return OP_GONE;
            bool found = false;
            for (int i = 0; i < INPUT_NCTRL; ++i) {
                if (!(r.set & (1u << i))) continue;
                InputStack s;
                if (!read_stack(input_ctrl(mgr, i), s)) continue;
                for (int k = 0; k < s.n; ++k)
                    if (s.e[k].owner == kOwner)
                        found = wr_at(s.at[k], offsetof(InputEntry, mask), 0xFFFFFFFFu) || found; // in place
            }
            return found ? OP_HARMLESS : OP_NOTHING;
        }
        return OP_REFUSED;
    }

    uint64_t heartbeat(HookId k) override { return g_hb[k].load(std::memory_order_relaxed); }
    bool hook_working(HookId k) override { return g_made[k] && g_on[k].load(std::memory_order_relaxed); }

    // Keep this scene (SPEC 10.6), game thread, in the leave's hand-over only.
    Op keep(Hold h, Record& r) override {
        if (h == HOLD_WEATHER) {
            const Game g = game();
            void* w      = weather_of(g);
            if (!w || w != r.obj) return OP_GONE;
            return OP_OK; // nothing written: the preset stays in force, and the game's own control carries on from it
        }
        if (h == HOLD_TIME) {
            const Game g = game();
            void* tod    = tod_of(g);
            if (!tod || tod != r.obj) return OP_GONE;
            TodBlob s{};
            std::memcpy(&s, r.blob, sizeof s);
            // The clock's fields as they were, the time of day as it is: the day runs on from the scene's time.
            uint8_t lock = 0;
            rd_at(tod, 0x27, lock);
            if (!lock) wr_at(tod, 0x24, s.stopped);
            wr_at(tod, 0x18, s.speed);
            wr_at(tod, 0x1C, s.target);
            wr_at(tod, 0x20, s.tstart);
            wr_at(tod, 0x28, s.has_target);
            wr_at(tod, 0x361, s.realtime);
            return OP_OK;
        }
        return OP_REFUSED;
    }

private:
    // ---- the pad mask (CamProbe input_block_on / input_block_off; ran in CamProbe P4 with masks C0 and 00) ----------
    Op take_mask(const Take& t, Record& r) {
        void* mgr = input_manager();
        if (!mgr) return OP_GONE;
        r.obj      = mgr;
        r.u32      = t.mask;
        bool wrong = false;
        for (int i = 0; i < INPUT_NCTRL; ++i) {
            if (!(t.set & (1u << i))) continue;
            void* c = input_ctrl(mgr, i);
            InputStack s;
            if (!read_stack(c, s)) {
                wrong = true; // CamProbe leaves a controller it can't read alone
                continue;
            }
            if (count_ours(s) && !pop_all(c)) {
                wrong = true;
                continue;
            }
            r.set |= 1u << i; // may be on from here
            push(c, t.mask);
            if (!read_stack(c, s) || s.n == 0 || s.e[0].owner != kOwner || s.e[0].mask != t.mask || count_ours(s) != 1) {
                wrong = true;
                if (pop_all(c)) r.set &= ~(1u << i);
            }
        }
        return wrong ? OP_PARTIAL : r.set ? OP_OK : OP_FAILED;
    }
    Op give_mask(Record& r) {
        void* mgr = input_manager();
        if (!mgr) return OP_FAILED; // the global is empty: try again (it's made once and never freed)
        if (mgr != r.obj) return OP_GONE;
        bool had      = false;
        uint32_t left = 0;
        for (int i = 0; i < INPUT_NCTRL; ++i) {
            if (!(r.set & (1u << i))) continue;
            void* c = input_ctrl(mgr, i);
            InputStack s;
            if (read_stack(c, s) && count_ours(s)) had = true;
            if (!pop_all(c)) left |= 1u << i;
        }
        r.set = left;
        return left ? OP_PARTIAL : had ? OP_OK : OP_NOTHING;
    }

    // ---- the game speed (CamProbe tw_speed_apply / tw_speed_restore; speed 0 ran once in CamProbe, 7 s) -----------
    void* speed_fn(void* gm) {
        void* vt = nullptr;
        void* fn = nullptr;
        if (!rd(gm, vt) || !rd_at(vt, 0x88, fn) || fn != VA<void>(VA_SET_SPEED)) return nullptr;
        return fn;
    }
    Op take_speed(const Take& t, Record& r) {
        const Game g = game();
        float s = 0, ramp = 0;
        if (!g.gm || !rd_at(g.gm, 0x48, s) || !rd_at(g.gm, 0x70, ramp)) return OP_GONE;
        if (ramp > 0 || s < 0 || in_replay_viewer()) return OP_REFUSED; // easing back, a rewind, or the DVR's
        void* fn = speed_fn(g.gm);
        if (!fn) return OP_REFUSED; // another mod changed the slot
        if (t.again) {
            if (r.obj != g.gm) return OP_GONE;
            r.prev = r.wrote;
        } else {
            r.obj    = g.gm;
            r.gm     = g.gm;
            r.before = s;
            r.prev   = t.value;
            if (same(s, t.value)) {
                r.wrote = t.value;
                return OP_NOTHING;
            }
        }
        r.wrote = t.value; // before the call, so a fault after the store still matches
        reinterpret_cast<void (*)(void*, float)>(fn)(g.gm, t.value);
        float now = s;
        rd_at(g.gm, 0x48, now);
        return same(now, t.value) ? OP_OK : OP_FAILED;
    }
    Op give_speed(Record& r) {
        const Game g = game();
        float s      = 0;
        if (!g.gm || g.gm != r.obj || !rd_at(g.gm, 0x48, s)) return OP_GONE;
        if (!same(s, r.wrote) && !same(s, r.prev)) return same(s, r.before) ? OP_NOTHING : OP_CHANGED;
        void* fn = speed_fn(g.gm);
        if (!fn) return OP_FAILED; // the plain store takes over after three tries
        reinterpret_cast<void (*)(void*, float)>(fn)(g.gm, r.before >= 0 ? r.before : 1.0f);
        return OP_OK;
    }

    // ---- the name tags (1.0; CamProbe tw_labels_hide / tw_labels_restore, ran in P10 step 6) -------------------------
    // CarLabelModule+0x70 = 1 is what the game's own HackHideCarLabels writes (C10). Tags already on screen can stay
    // until their car leaves and comes back (P10).
    Op take_labels(const Take& t, Record& r) {
        void* lm = labels_module();
        if (!lm) return OP_GONE;
        uint8_t f = 0;
        if (!rd_at(lm, 0x70, f)) return OP_FAILED;
        if (!t.again) {
            r.obj = lm;
            r.u32 = f;
        } else if (r.obj != lm) return OP_GONE;
        if (f == 1) return t.again ? OP_OK : OP_NOTHING; // the game hides them already
        if (!wr_at(lm, 0x70, static_cast<uint8_t>(1))) return OP_FAILED;
        return rd_at(lm, 0x70, f) && f == 1 ? OP_OK : OP_FAILED;
    }
    Op give_labels(Record& r) {
        void* lm  = labels_module();
        uint8_t f = 0xFF;
        if (!lm || lm != r.obj || !rd_at(lm, 0x70, f)) return OP_GONE;
        if (f != 1) return OP_CHANGED;
        return wr_at(lm, 0x70, static_cast<uint8_t>(r.u32)) ? OP_OK : OP_FAILED;
    }

    // ---- the racing line (1.0; CamProbe tw_line_hide / tw_line_restore, ran in P10 step 7 through SplitView) ------
    // Each view with a line gets mode 2 (off) through its own slot 9; the style it had is put back the same way
    // (style 1 <- mode 0, style 2 <- mode 1). A view whose style the game changed since is left alone.
    Op take_line(const Take& t, Record& r) {
        const Game g = game();
        void* begin  = nullptr;
        const int n  = g.sim ? sim_views(g.sim, begin) : -1;
        if (n < 0) return OP_GONE;
        LineBlob b{};
        if (t.again) {
            if (r.obj != g.sim) return OP_GONE;
            std::memcpy(&b, r.blob, sizeof b);
        } else {
            r.obj = g.sim;
            r.gm  = g.gm;
            r.set = 0;
        }
        int tried = 0, hidden = 0;
        for (int i = 0; i < n; ++i) {
            void* view = nullptr;
            if (!rd_at(begin, static_cast<std::size_t>(i) * 8, view) || !view) continue;
            void* fn      = line_fn(view);
            int32_t style = -1;
            if (!fn || !rd_at(view, 0x88, style) || style <= 0 || style > 2) continue; // no line here, or unknown
            ++tried;
            if (!((r.set & (1u << i)) && b.view[i] == view)) {
                b.view[i]   = view;
                b.before[i] = style;
                r.set |= 1u << i;
            }
            reinterpret_cast<void (*)(void*, uint8_t)>(fn)(view, 2);
            int32_t now = -1;
            hidden += rd_at(view, 0x88, now) && now == 0;
        }
        std::memcpy(r.blob, &b, sizeof b);
        if (!tried) return t.again ? OP_OK : OP_NOTHING;
        return hidden == tried ? OP_OK : hidden ? OP_PARTIAL : OP_FAILED;
    }
    Op give_line(Record& r) {
        const Game g = game();
        void* begin  = nullptr;
        const int n  = g.sim && g.sim == r.obj ? sim_views(g.sim, begin) : -1;
        if (n < 0) return OP_GONE;
        LineBlob b{};
        std::memcpy(&b, r.blob, sizeof b);
        int back = 0, changed = 0;
        for (int i = 0; i < 8; ++i) {
            if (!(r.set & (1u << i))) continue;
            void* view = nullptr;
            if (i >= n || !rd_at(begin, static_cast<std::size_t>(i) * 8, view) || view != b.view[i]) continue;
            void* fn    = line_fn(view);
            int32_t now = -1;
            if (!fn || !rd_at(view, 0x88, now) || now != 0) {
                ++changed;
                continue;
            }
            const uint8_t mode = b.before[i] == 1 ? 0 : b.before[i] == 2 ? 1 : 2;
            reinterpret_cast<void (*)(void*, uint8_t)>(fn)(view, mode);
            ++back;
        }
        r.set = 0;
        return back ? OP_OK : changed ? OP_CHANGED : OP_GONE;
    }

    // ---- traffic (CamProbe tw_traffic_hold / tw_traffic_put_back; ran in CamProbe P10 step 8 at speed 1) ------------
    Op take_traffic(const Take& t, Record& r) {
        void* cs = spawn_module();
        if (!cs) return OP_GONE;
        uint8_t mode = 0;
        if (!rd_at(cs, 0x1DC, mode)) return OP_FAILED;
        if (!t.again) {
            r.obj = cs;
            r.u32 = mode;
        } else if (r.obj != cs) return OP_GONE;
        if (mode == 0) return OP_NOTHING;
        if (mode > 3) return OP_REFUSED;
        if (!wr_at(cs, 0x1DC, static_cast<uint8_t>(0))) return OP_FAILED;
        // Fade 0: in a frozen world a fade wouldn't run (mechanics item 2). New at speed 0: the dry run checks it.
        reinterpret_cast<void (*)(void*, uint8_t)>(VA<void>(VA_DESPAWN_FEST))(cs, 0);
        reinterpret_cast<void (*)(void*, uint8_t)>(VA<void>(VA_DESPAWN_TRAF))(cs, 0);
        rd_at(cs, 0x1DC, mode);
        return mode == 0 ? OP_OK : OP_PARTIAL;
    }
    Op give_traffic(Record& r) {
        void* cs     = spawn_module();
        uint8_t mode = 0xFF;
        if (!cs || cs != r.obj || !rd_at(cs, 0x1DC, mode)) return OP_GONE;
        if (mode != 0) return OP_CHANGED;
        if (r.u32 == 0) return OP_NOTHING;
        if (!wr_at(cs, 0x1DC, static_cast<uint8_t>(r.u32))) return OP_FAILED;
        // The cars come back at once only with the car at rest (M15); otherwise the game spawns them out of view.
        uint8_t gate = 0;
        const CarPose& c = car_now();
        if (c.valid && c.speed_mps < 1.0 && rd_at(cs, 0x1A0, gate) && gate)
            reinterpret_cast<void (*)(void*)>(VA<void>(VA_SPAWN_BOTH))(cs);
        return OP_OK;
    }

    // ---- the time of day (CamProbe tw_tod_stop / tw_tod_restore; ran in P10 steps 1-2) --------------------------------
    Op take_time(const Take& t, Record& r) {
        const Game g = game();
        void* tod    = tod_of(g);
        unsigned char b[0x2C];
        uint8_t realtime = 0;
        if (!tod || !read_ok(tod, b, sizeof b) || !rd_at(tod, 0x361, realtime)) return OP_GONE;
        if (b[0x25]) return OP_REFUSED; // fixed by the command line
        if (!(t.value >= 0.0f) || !(t.value < 86400.0f)) return OP_REFUSED;
        TodBlob s{};
        if (!t.again) {
            std::memcpy(&s.t, b + 0x10, 4);
            std::memcpy(&s.speed, b + 0x18, 4);
            std::memcpy(&s.target, b + 0x1C, 4);
            std::memcpy(&s.tstart, b + 0x20, 4);
            s.stopped    = b[0x24];
            s.custom     = b[0x26];
            s.has_target = b[0x28];
            s.realtime   = realtime;
            std::memcpy(r.blob, &s, sizeof s);
            r.obj    = tod;
            r.gm     = g.gm;
            r.before = s.t;
        } else {
            if (r.obj != tod) return OP_GONE;
            std::memcpy(&s, r.blob, sizeof s);
            r.prev = r.wrote;
        }
        reinterpret_cast<void (*)(void*, float, int)>(VA<void>(VA_TOD_SET_TIME))(tod, t.value, 1);
        if (!b[0x27]) { // StopTimeOfDay's lock (C8c): never write the stopped flag while it's set
            if (t.choice == 1) wr_at(tod, 0x24, static_cast<uint8_t>(1));
            else if (t.again) wr_at(tod, 0x24, s.stopped); // CLOCK back to running: the clock as it was
        }
        float now = t.value;
        rd_at(tod, 0x10, now); // the remap moves it: what the clock reads is what Director Mode wrote
        r.wrote  = now;
        r.choice = t.choice;
        if (!t.again) r.prev = now;
        return OP_OK;
    }
    Op give_time(Record& r) {
        const Game g = game();
        void* tod    = tod_of(g);
        float now    = 0;
        if (!tod || tod != r.obj || !rd_at(tod, 0x10, now)) return OP_GONE;
        // A stopped clock still reads what Director Mode wrote; a running one has moved on from it (the world runs
        // during a speed row), so with the clock running the time counts as Director Mode's while it's near.
        const bool ours = same(now, r.wrote) || same(now, r.prev) || (r.choice == 0 && std::fabs(now - r.wrote) < 600.0f);
        if (!ours) return OP_CHANGED;
        TodBlob s{};
        std::memcpy(&s, r.blob, sizeof s);
        wr_at(tod, 0x10, s.t);
        wr_at(tod, 0x18, s.speed);
        wr_at(tod, 0x1C, s.target);
        wr_at(tod, 0x20, s.tstart);
        uint8_t lock = 0;
        rd_at(tod, 0x27, lock);
        if (!lock) wr_at(tod, 0x24, s.stopped); // StopTimeOfDay's lock (C8c): never write the stopped flag under it
        wr_at(tod, 0x26, s.custom);
        wr_at(tod, 0x28, s.has_target);
        wr_at(tod, 0x361, s.realtime);
        return OP_OK;
    }

    // ---- the weather presets (CamProbe tw_wx_storm, generalised; tw_wx_restore's three steps) -----------------------
    Op take_weather(const Take& t, Record& r) {
        if (t.choice <= WX_AS_IT_WAS || t.choice >= WX_COUNT) return OP_REFUSED;
        const Game g = game();
        void* w      = weather_of(g);
        WxView v{};
        if (!w || !wx_read(w, v)) return OP_GONE;
        int sev = -1;
        char name[64] = "?";
        const int idx = find_preset(v.presets, t.choice, sev, name, sizeof name);
        static const char* const kPick[WX_COUNT] = {"", "Clear", "Cloudy", "Threatening", "Storm"};
        if (idx < 0 || sev < 0 || sev > 3) {
            log_line("This world's weather has no %s preset, so SCENE's weather row can't set it.", kPick[t.choice]);
            return OP_REFUSED;
        }
        WxBlob s{};
        if (!t.again) {
            s.block = v.block;
            s.atmos = v.atmos;
            s.road  = v.road;
            s.rain  = v.rain;
            std::memcpy(s.sel_a, v.sel_a, sizeof s.sel_a);
            std::memcpy(s.sel_b, v.sel_b, sizeof s.sel_b);
            s.prev_index = -1;
            r.obj        = w;
            r.gm         = g.gm;
        } else {
            if (r.obj != w) return OP_GONE;
            std::memcpy(&s, r.blob, sizeof s);
            s.prev_index = static_cast<int32_t>(r.u32);
        }
        s.sev = sev;
        std::memcpy(r.blob, &s, sizeof s);
        r.u32    = static_cast<uint32_t>(idx); // before the call: a fault after it still compares as Director Mode's
        r.choice = t.choice;
        static const float kRoad[WX_COUNT] = {0, 0.0f, 0.0f, 0.2f, 1.0f}, kRain[WX_COUNT] = {0, 0.0f, 0.0f, 0.0f, 1.0f};
        WeatherControl b{};
        b.preset_on    = 1;
        b.preset_index = idx;
        b.road_on      = 1;
        b.road_wet     = kRoad[t.choice];
        b.rain_on      = 1;
        b.rain         = kRain[t.choice];
        b              = wx_tail(b);
        reinterpret_cast<void (*)(void*, const void*)>(VA<void>(VA_WX_SET_CTRL))(w, &b);
        WxView n{};
        wx_read(w, n);
        log_own("The weather is preset %d \"%s\" (%s) now: the game holds atmosphere %.2f, road %.2f, rain %.2f "
                "(it limits the rain to what the weather allows); control preset %u, index %d.",
                idx, name, kPick[t.choice], n.atmos, n.road, n.rain, n.block.preset_on, n.block.preset_index);
        return OP_OK;
    }
    Op give_weather(Record& r) {
        const Game g = game();
        void* w      = weather_of(g);
        WxView v{};
        if (!w || w != r.obj || !wx_read(w, v)) return OP_GONE;
        WxBlob s{};
        std::memcpy(&s, r.blob, sizeof s);
        const int ours = static_cast<int>(r.u32);
        const bool still = v.block.preset_on == 1 && (v.block.preset_index == ours || (s.prev_index >= 0 && v.block.preset_index == s.prev_index));
        if (!still) {
            // The game changed the control itself: leave it, but put back the preset slots that still hold Director
            // Mode's preset (CamProbe tw_wx_restore's partial put-back).
            if (s.sev >= 0 && s.sev < 4) {
                if (v.sel_a[s.sev] == ours) wr_at(w, 0xA8 + 4 * s.sev, s.sel_a[s.sev]);
                if (v.sel_b[s.sev] == ours) wr_at(w, 0xB8 + 4 * s.sev, s.sel_b[s.sev]);
            }
            return OP_CHANGED;
        }
        // (a) the values snap back, (b) the preset slots, (c) the original control block.
        WeatherControl fz{};
        fz.atmosphere_on = 1;
        fz.atmosphere    = s.atmos;
        fz.road_on       = 1;
        fz.road_wet      = s.road;
        fz.rain_on       = 1;
        fz.rain          = s.rain;
        fz               = wx_tail(fz);
        reinterpret_cast<void (*)(void*, const void*)>(VA<void>(VA_WX_SET_CTRL))(w, &fz);
        write_ok(static_cast<char*>(w) + 0xA8, s.sel_a, sizeof s.sel_a);
        write_ok(static_cast<char*>(w) + 0xB8, s.sel_b, sizeof s.sel_b);
        const WeatherControl& ob = s.block;
        const bool skip = (ob.preset_on && !v.presets) || (ob.severity_on && (ob.severity < 0 || ob.severity > 3));
        if (!skip) reinterpret_cast<void (*)(void*, const void*)>(VA<void>(VA_WX_SET_CTRL))(w, &ob);
        else log_own("The weather's own control block wasn't put back: it names a preset or a severity the game "
                     "doesn't have now.");
        return OP_OK;
    }
};
RealGameOps g_ops;

} // namespace

// ---- public ------------------------------------------------------------------------------------------------------------

GameOps* game_ops() { return &g_ops; }

bool ops_car(CarPose& out) {
    if (!g_base) {
        out = CarPose{};
        return false;
    }
    out = car_now();
    return out.valid;
}

// The pad the game used last, this tick (SPEC 5.1): the ReadPad capture, else the controller's own copy at +0xBC.
bool ops_pad(PadState& out) {
    out = PadState{};
    if (!g_base) return false;
    void* mgr       = input_manager();
    const bool copy = g_sv[SV_PADCOPY] && mgr;
    const bool hook = g_made[HOOK_PAD] && g_on[HOOK_PAD].load(std::memory_order_relaxed);
    const uint64_t t = ticks();
    uint16_t conn    = 0;
    PadState st[8]   = {};
    bool have[8]     = {};
    for (int i = 0; i < 8; ++i) {
        const bool cap = hook && g_pad_cap[i].tick == t;
        if (cap) {
            st[i]   = g_pad_cap[i].s;
            have[i] = true;
            if (g_pad_cap[i].ret == 0) conn |= static_cast<uint16_t>(1u << i);
        }
        if (copy) {
            uint8_t c = 0;
            if (rd_at(input_ctrl(mgr, i), INPUT_CONNECTED, c) && c) conn |= static_cast<uint16_t>(1u << i);
            if (!have[i]) have[i] = rd_at(input_ctrl(mgr, i), INPUT_RAW, st[i]);
        }
    }
    int active = -1;
    void* last = nullptr;
    if (copy && ptr_at(mgr, INPUT_LAST_USED, last)) {
        const intptr_t d  = static_cast<char*>(last) - static_cast<char*>(input_ctrl(mgr, 0));
        const intptr_t sz = static_cast<intptr_t>(INPUT_CTRL_SIZE);
        if (d >= 0 && d % sz == 0 && d / sz < 8 && (conn & (1u << (d / sz)))) active = static_cast<int>(d / sz);
    }
    for (int i = 0; active < 0 && i < 8; ++i)
        if (conn & (1u << i)) active = i;
    if (active < 0 || !have[active]) return false;
    out = st[active];
    return true;
}

bool ops_game_pose(Pose& out) {
    if (!g_game_pose_ok) return false;
    out = g_game_pose;
    return true;
}

void ops_set_pose(const Pose& p, bool cut) {
    if (!finite3(p.eye) || !finite3(p.fwd) || !finite3(p.up) || !std::isfinite(p.fov) || len(p.fwd) < 0.5) return;
    const V3 f = norm(p.fwd), u = norm(p.up);
    g_pose.e[0] = p.eye.x;
    g_pose.e[1] = p.eye.y;
    g_pose.e[2] = p.eye.z;
    g_pose.f[0] = float(f.x);
    g_pose.f[1] = float(f.y);
    g_pose.f[2] = float(f.z);
    g_pose.u[0] = float(u.x);
    g_pose.u[1] = float(u.y);
    g_pose.u[2] = float(u.z);
    g_pose.fov  = float(p.fov < 0.05 ? 0.05 : p.fov > 2.5 ? 2.5 : p.fov);
    g_pose.valid = true;
    if (cut) g_cam_cut.store(true, std::memory_order_release);
    g_near.store(near_for(p.eye, car_now()), std::memory_order_relaxed); // 0.3.6 (K4): a cabin shot's near clip
    // 1.0 TAKES (PR5): the same pose in the car's level frame, for PostUpdate to pose again from the car after the
    // game's update.
    if (g_take_cam.load(std::memory_order_relaxed) == TCAM_POST) {
        const CarPose& c = car_now();
        g_post_local.valid = c.valid && c.dyn;
        if (g_post_local.valid) {
            g_post_local.dyn = c.dyn;
            g_post_local.eye = car_local(c, p.eye);
            g_post_local.fwd = car_local_dir(c, f);
            g_post_local.up  = car_local_dir(c, u);
        }
    }
}

void ops_take_camera(int style) {
    g_take_cam.store(style >= 0 && style < TCAM_COUNT ? style : TCAM_TICK, std::memory_order_relaxed);
    g_post_local.valid = false;
}

void ops_post_stats(PostStats& out, bool reset) {
    out = g_post_stats;
    if (reset) g_post_stats = PostStats{};
}

int ops_cam_index() {
    if (!g_base) return -1;
    int idx = -1;
    return cur_index(view0_mc(), idx) ? idx : -1;
}

int ops_cam_index_before(uint64_t ms) {
    int found      = -1;
    uint64_t found_ms = 0;
    for (int k = 0; k < g_ring_count; ++k) {
        const RingEntry& e = g_ring[(g_ring_head + 128 - 1 - k) % 128];
        if (e.ms < ms && e.ms >= found_ms) {
            found    = e.index;
            found_ms = e.ms;
            break; // newest first: the first one before `ms` is the one
        }
    }
    return found;
}

bool ops_set_cam_index(int index) {
    if (!g_base || !g_camfix_on) return false;
    if (tick_thread() != GetCurrentThreadId()) return false;
    void* mc = view0_mc();
    int cur  = -1;
    if (!cur_index(mc, cur)) {
        log_line("Director Mode didn't change the car camera: the game's camera stack can't be read.");
        return false;
    }
    char buf[120];
    if (const char* why = camfix_unsafe(mc, index, cur, buf, sizeof buf)) {
        log_line("Director Mode didn't change the car camera: %s.", why);
        return false;
    }
    SetCall c{mc, index};
    unsigned long code = 0;
    if (!guard(set_active_body, &c, &code)) {
        g_camfix_on = false;
        log_line("CMultiCam::SetActiveCamera failed (exception 0x%08lX, caught), so putting back the car camera is off "
                 "for the rest of the session.",
                 code);
        return false;
    }
    int now = -1;
    if (!cur_index(mc, now) || now != index) {
        log_line("After SetActiveCamera(%d) the game reports camera %d.", index, now);
        return false;
    }
    return true;
}

// ---- the full-detail car (0.3.5; C16) -------------------------------------------------------------------------------
// The driving render settings keep the player's car off its top model (renderscenarios\Global.xml: CarFocusLODMinMax
// min 1); photo mode's allow it (PhotoMode.xml: min 0, with 2048 shadows and sharper textures). Photo mode's own switch
// 0x1403227B0 reads the render mode, calls the setter with (sim, 7, 0), and with the mode it read afterwards. Director
// Mode makes the same two calls: on opening, and as it leaves. The free-roam check reads 7 as photo mode, so the gate's
// read takes ops_render_under's answer: the mode underneath, while 7 is Director Mode's own on this simulation.
// shortcut: not a lever of the ledger, so if the frame stops the settings stay until the game next sets its render mode
// (any event, fast travel or photo mode), at the cost of frame rate; make it a Hold if that ever shows.
constexpr uintptr_t VA_SET_RENDER   = 0x140FAF8B0; // void (ForzaSimulation*, int mode, int flag): every caller passes 0
constexpr uintptr_t VA_SETTINGS_MGR = 0x14367BC78; // the render settings' manager, which the setter's loader reads

int ops_render_under(void* sim, int raw) {
    return raw == 7 && sim && sim == g_detail_sim.load(std::memory_order_acquire)
               ? g_detail_before.load(std::memory_order_acquire)
               : raw;
}

struct RenderCall {
    void* sim;
    int mode;
};
static void set_render_body(void* c) {
    auto* a = static_cast<RenderCall*>(c);
    reinterpret_cast<void (*)(void*, int, int)>(VA<void>(VA_SET_RENDER))(a->sim, a->mode, 0);
}

bool ops_detail(bool on) {
    if (!g_base || tick_thread() != GetCurrentThreadId()) return false;
    void* held = g_detail_sim.load(std::memory_order_acquire);
    if (on ? !g_detail_on : !held) return false;
    const Game g = game();
    int32_t mode = -1;
    if (!g.sim || !rd_at(g.sim, 0x3CC, mode)) {
        if (!on) g_detail_sim.store(nullptr, std::memory_order_release); // that world has gone, and its mode with it
        return false;
    }
    if (on) {
        if (held == g.sim && mode == 7) return true; // still on from the last time (its way back failed)
        if (mode != 3 && mode != 4 && mode != 6) {
            log_line("The car keeps its driving detail: the game's render mode is %d, not free roam's.", mode);
            return false;
        }
        void* a = nullptr;
        void* b = nullptr;
        void* m = nullptr;
        if (!ptr_at(VA<void>(VA_APP), 0, a) || !ptr_at(a, 0x28, b) || !ptr_at(VA<void>(VA_SETTINGS_MGR), 0, m)) {
            log_line("The car keeps its driving detail: the game's renderer or its render settings can't be read.");
            return false;
        }
        g_detail_before.store(mode, std::memory_order_release); // before the call, so a fault after the store matches
        g_detail_sim.store(g.sim, std::memory_order_release);
    } else if (held != g.sim || mode != 7) {
        g_detail_sim.store(nullptr, std::memory_order_release);
        log_line("The game has set its render mode itself since Director Mode opened (it is %d now), so Director Mode "
                 "left it.",
                 mode);
        return false;
    }
    RenderCall c{g.sim, on ? 7 : g_detail_before.load(std::memory_order_acquire)};
    unsigned long code = 0;
    const bool ran     = guard(set_render_body, &c, &code);
    int32_t now        = -1;
    rd_at(g.sim, 0x3CC, now);
    if (now != 7) g_detail_sim.store(nullptr, std::memory_order_release); // not, or no longer, Director Mode's own
    if (!ran) {
        g_detail_on = false;
        log_line("The game's render mode setter failed (exception 0x%08lX, caught; the mode is %d), so the full-detail "
                 "car is off for the rest of the session.",
                 code, now);
        return false;
    }
    if (on)
        log_line(now == 7 ? "The full-detail car is on: the game uses photo mode's render settings while Director Mode "
                            "is open (its render mode was %d, and goes back as you leave)."
                          : "The game kept its render mode at %d, so the car keeps its driving detail.",
                 now == 7 ? mode : now);
    else
        log_line(now == c.mode ? "The full-detail car is off again: the game's render mode is back at %d."
                               : "Director Mode asked for the render mode it found, and the game reports %d.",
                 now);
    return now == c.mode;
}

bool ops_hook_on(HookId k) {
    if (k < 0 || k >= HOOK_COUNT) return false;
    return g_made[k] && g_on[k].load(std::memory_order_relaxed);
}

void ops_set_frame(void (*fn)()) { g_frame.store(fn, std::memory_order_release); }

// SCENE's view of the game (SPEC 10.7), game thread.
bool ops_scene_now(SceneNow& out) {
    out = SceneNow{};
    if (!g_base) return false;
    const Game g = game();
    if (!g.gm) return false;
    rd_at(g.gm, 0x48, out.game_speed);
    const CarPose& c = car_now();
    out.car_mps      = c.valid ? c.speed_mps : g_car.good.speed_mps;
    bool ok          = true;
    if (void* tod = tod_of(g)) {
        float t     = 0;
        uint8_t st  = 0;
        ok          = rd_at(tod, 0x10, t) && rd_at(tod, 0x24, st);
        out.tod_s   = t;
        out.clock_stopped = st != 0;
    } else ok = false;
    WxView v{};
    if (void* w = weather_of(g); w && wx_read(w, v)) {
        int best      = 0;
        float best_d  = 1e9f;
        for (int i = 0; i < 4; ++i) {
            const float d = std::fabs(v.sev_atmos[i] - v.atmos);
            if (d < best_d) {
                best_d = d;
                best   = i;
            }
        }
        out.weather_sev = best;
    } else ok = false;
    if (void* cs = spawn_module()) {
        uint8_t mode = 0;
        if (rd_at(cs, 0x1DC, mode)) out.traffic_on = mode != 0;
    }
    out.valid = ok;
    return ok;
}

} // namespace dm
