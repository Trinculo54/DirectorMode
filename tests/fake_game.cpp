// Director Mode: the put-back harness's fake platform and fake game (fake_game.hpp says what they model). Owner: spine
// (SPEC.txt sections 15 (a), 17). Ported from _scratch\director\restore\tests\fake_game.cpp.
// No function that a fault can pass through holds an object with a destructor (WreckingBall 630cbea): the fault
// points are hit before any lock is taken, and the locked parts are helpers of their own.
#include "fake_game.hpp"

#include <windows.h>

#include <cstdarg>
#include <cstring>

namespace fake {

std::string op_name(int op) {
    static const char* const kHold[dm::HOLD_COUNT] = {"open",   "camera", "dvr",     "mask", "speed", "traffic",
                                                      "labels", "line",   "weather", "time", "hud",   "focus"};
    if (op == F_READ) return "read_world";
    if (op >= F_TAKE && op < F_GIVE) return std::string("take(") + kHold[op - F_TAKE] + ")";
    if (op >= F_GIVE && op < F_CHECK) return std::string("give_back(") + kHold[op - F_GIVE] + ")";
    if (op >= F_CHECK && op < F_PLAIN) return std::string("check(") + kHold[op - F_CHECK] + ")";
    if (op >= F_PLAIN && op < F_KEEP) return std::string("give_back_plain(") + kHold[op - F_PLAIN] + ")";
    if (op >= F_KEEP && op < F_PREPARE) return std::string("keep(") + kHold[op - F_KEEP] + ")";
    if (op == F_PREPARE) return "prepare";
    if (op == F_HEARTBEAT) return "heartbeat";
    if (op == F_WORKING) return "hook_working";
    if (op == F_HUD) return "hold_game_hud";
    if (op == F_NOW) return "now_ms";
    return "?";
}

namespace {
volatile int* g_noaccess;
FakePlatform* g_log_target;
} // namespace

void set_log_target(FakePlatform* p) { g_log_target = p; }

__attribute__((noinline)) void raise_fault() {
    if (!g_noaccess)
        g_noaccess = static_cast<volatile int*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS));
    *g_noaccess = 1; // EXCEPTION_ACCESS_VIOLATION
}

void Points::hit(int op, bool after) {
    if (!after) {
        ++calls[op];
        if (event.fn && !event_done && event.op == op && calls[op] == event.nth) {
            event_done = true;
            event.fn();
        }
    }
    if (fault.op != op || fault.after != after) return;
    const bool now = fault.persistent ? calls[op] >= fault.nth : calls[op] == fault.nth;
    if (now) {
        ++raised;
        raise_fault();
    }
}

// ---- the platform --------------------------------------------------------------------------------------------------

namespace {
int hud_apply(FakePlatform& p, int hold) {
    std::lock_guard<std::mutex> lk(p.hud_mu);
    p.hud_last = p.clock.load();
    if (p.hud_off) { // as the platform: the hold's code is off, and a hold that was on was let go
        p.hud_holds = 0;
        return 0;
    }
    if (hold) {
        if (p.hud_refuse) return 0;
        p.hud_holds = 1;
    } else p.hud_holds = 0;
    return 1;
}
} // namespace

void FakePlatform::reset() {
    api    = 9;
    online = false;
    base   = 0x140000000ull;
    clock.store(100000);
    hooks.clear();
    refuse_rva     = 0;
    enable_fail_at = -1;
    during_enable  = nullptr;
    enable_calls = disable_calls = 0;
    {
        std::lock_guard<std::mutex> lk(hud_mu);
        hud_holds = 0;
        hud_last  = 0;
    }
    lease_ms   = 5000;
    lapses     = 0;
    hud_refuse = false;
    hud_off    = false;
    now_point  = false;
    log_fault  = nullptr;
    std::lock_guard<std::mutex> lk(log_mu);
    lines.clear();
}

bool FakePlatform::hook_on(uintptr_t rva) const {
    for (const FakeHook& h : hooks)
        if (h.rva == rva) return h.on;
    return false;
}
void FakePlatform::set_hook(uintptr_t rva, bool on) {
    for (FakeHook& h : hooks)
        if (h.rva == rva) h.on = on;
}
bool FakePlatform::any_hook_on() const {
    for (const FakeHook& h : hooks)
        if (h.on) return true;
    return false;
}

void FakePlatform::lease_check() {
    bool lapsed = false;
    {
        std::lock_guard<std::mutex> lk(hud_mu);
        if (hud_holds && clock.load() - hud_last > lease_ms) {
            hud_holds = 0;
            ++lapses;
            lapsed = true;
        }
    }
    if (lapsed) log("[platform] HUD layer: Director Mode's lease ran out, so its hold was let go.");
}

bool FakePlatform::logged(const char* part) { return count_logged(part) > 0; }
int FakePlatform::count_logged(const char* part) {
    std::lock_guard<std::mutex> lk(log_mu);
    int n = 0;
    for (const std::string& l : lines) n += l.find(part) != std::string::npos;
    return n;
}
int FakePlatform::first_logged(const char* part) {
    std::lock_guard<std::mutex> lk(log_mu);
    for (std::size_t i = 0; i < lines.size(); ++i)
        if (lines[i].find(part) != std::string::npos) return static_cast<int>(i);
    return -1;
}
bool FakePlatform::hud_shown() {
    std::lock_guard<std::mutex> lk(hud_mu);
    return hud_holds == 0;
}

namespace {
void log_locked(FakePlatform& p, const char* line) {
    std::lock_guard<std::mutex> lk(p.log_mu);
    p.lines.emplace_back(line);
    if (p.out) std::fprintf(p.out, "    %s\n", line);
}
} // namespace

void FakePlatform::log(const char* line) {
    // The fault comes before any lock is taken (the locked part is a helper of its own).
    if (log_fault && std::strstr(line, log_fault)) {
        log_fault = nullptr;
        raise_fault();
    }
    log_locked(*this, line);
}

void* FakePlatform::make(const char* name, uintptr_t rva) {
    if (refuse_rva && rva == refuse_rva) {
        char l[200];
        std::snprintf(l, sizeof l, "[platform] refused the hook %s at game+0x%llX.", name,
                      static_cast<unsigned long long>(rva));
        log(l);
        return nullptr;
    }
    hooks.push_back(FakeHook{name, rva, false});
    return reinterpret_cast<void*>(static_cast<uintptr_t>(hooks.size()));
}
void* FakePlatform::hook_function(const char* name, uintptr_t rva, void*, void** original) {
    if (original) *original = nullptr;
    return make(name, rva);
}
void* FakePlatform::hook_call(const char* name, uintptr_t rva, void*, void** original) {
    if (original) *original = nullptr;
    return make(name, rva);
}
void* FakePlatform::hook_instruction(const char* name, uintptr_t rva, dm::InstrFn, void*) { return make(name, rva); }

int FakePlatform::enable_all() {
    ++enable_calls;
    for (std::size_t i = 0; i < hooks.size(); ++i) {
        if (static_cast<int>(i) == enable_fail_at) {
            log("[platform] couldn't switch one of Director Mode's hooks on.");
            return 0;
        }
        hooks[i].on = true;
        if (during_enable) during_enable();
    }
    return 1;
}
int FakePlatform::disable_all() {
    ++disable_calls;
    for (FakeHook& h : hooks) h.on = false;
    return 1;
}

int FakePlatform::hold_game_hud(int hold) {
    if (points) points->hit(F_HUD, false);
    return hud_apply(*this, hold);
}
uint32_t FakePlatform::hud_status() {
    std::lock_guard<std::mutex> lk(hud_mu);
    hud_last = clock.load();
    return hud_holds ? 0x020u : 0u;
}

// ---- the game --------------------------------------------------------------------------------------------------------

void FakeGame::reset() {
    for (FObj* o : objs) delete o;
    objs.clear();
    fresh.clear();
    pts.reset();
    P.points = &pts;
    for (auto& c : ctrl) {
        c.clear();
        c.push_back(FEntry{0, kBase});
    }
    cur         = FWorld{};
    view0_split = true;
    photo = replay = false;
    free_roam      = true;
    tick_blocked   = false;
    throttle       = 0;
    dead_writes    = 0;
    track          = 542;
    rec_gen        = 15;
    rec_mode       = 1;
    ctx            = 2;
    render         = 3;
    gate           = dm::REFUSE_NONE;
    unsettle_ticks = 0;
    unsettle_left  = 0;
    leave_held     = false;
    rc1            = false;
    plain_fails    = -1;
    cam_target.store(nullptr);
    release_frames.store(0);
    overrides = cuts = 0;
    dvr_rate.store(-0.5f);
    for (int k = 0; k < dm::HOOK_COUNT; ++k) {
        hb[k].store(0);
        working[k].store(true);
    }
    for (bool& b : bad_code) b = false;
    mask_bad_at = -1;
    frames_run  = 0;
    rt          = make<FRt>(); // built once, before any world
    focus_asked = 0;
    dof_log.clear();
    dof_alone = 0;
    new_world();
    game_cam(cache);
}

void FakeGame::new_world() {
    FObj* old[] = {cur.gm, cur.car, cur.spawn, cur.wx, cur.tod, cur.labels, cur.line, cur.mc,
                   cur.sim, cur.view0, cur.dyn, cur.rc, cur.ctx_module};
    const bool paused = cur.gm && cur.gm->paused; // a load from the pause menu comes back with the menu up
    for (FObj* o : old)
        if (o) o->alive = false;
    if (!cur.forza) cur.forza = make<FObj>(); // CForza is made once and never freed
    cur.gm         = make<FGm>();
    cur.gm->paused = paused;
    cur.car        = make<FCar>();
    cur.spawn      = make<FSpawn>();
    cur.wx         = make<FWeather>();
    cur.tod        = make<FTod>();
    cur.labels     = make<FLabels>();
    cur.line       = make<FLine>();
    cur.mc         = make<FCam>();
    cur.sim        = make<FObj>();
    cur.view0      = make<FObj>();
    cur.dyn        = make<FObj>();
    cur.rc         = make<FObj>();
    cur.ctx_module = make<FObj>();
    cur.id         = static_cast<int>(fresh.size()) + 1;
    ++rec_gen; // every world rebuilds the replay streams
    fresh.push_back(snap());
}

FObj* FakeGame::fresh_obj() { return make<FObj>(); }

void FakeGame::set_paused(bool p) {
    if (cur.gm->paused == p) return;
    cur.gm->paused = p;
    for (int i = 0; i < 8; ++i) {
        if (p) ctrl[i].push_front(FEntry{kOwnerGamePause, 0xC0}); // the pause flow's own entry, over everything
        else pop_owner(i, kOwnerGamePause);
    }
    if (!p) unsettle_left = unsettle_ticks;
}

void FakeGame::set_replay(bool on) {
    if (replay && !on) cur.gm->speed = 1.0f; // leaving the viewer: the replay HUD sets 1.00 (0x140E61200)
    replay = on;
}

void FakeGame::game_cam(float out[3]) const {
    out[0] = cur.car->pos[0];
    out[1] = cur.car->pos[1] + 2.0f;
    out[2] = cur.car->pos[2] - 6.0f;
}

int FakeGame::count_ours(int i) const {
    int n = 0;
    for (const FEntry& e : ctrl[i]) n += e.owner == kOwner;
    return n;
}
void FakeGame::pop_owner(int i, uint32_t owner) {
    for (auto it = ctrl[i].begin(); it != ctrl[i].end(); ++it)
        if (it->owner == owner) {
            ctrl[i].erase(it);
            return;
        }
}

bool FakeGame::car_controllable() const {
    for (int i = 0; i < 8; ++i)
        if (ctrl[i].empty() || !(ctrl[i].front().mask & 0x01)) return false;
    return true;
}
bool FakeGame::menus_work() const {
    for (int i = 0; i < 8; ++i)
        if (ctrl[i].empty() || !(ctrl[i].front().mask & 0x80)) return false;
    return true;
}
bool FakeGame::ours_on_pad() const {
    for (int i = 0; i < 9; ++i)
        if (count_ours(i)) return true;
    return false;
}
bool FakeGame::ours_front_all() const {
    for (int i = 0; i < 8; ++i)
        if (ctrl[i].empty() || ctrl[i].front().owner != kOwner) return false;
    return true;
}
bool FakeGame::settled() const {
    if (cur.gm->paused || unsettle_left != 0) return false;
    for (int i = 0; i < 8; ++i)
        for (const FEntry& e : ctrl[i])
            if (e.owner == kOwnerGamePause) return false;
    return true;
}

Snap FakeGame::snap() const {
    Snap s{};
    for (int i = 0; i < 9; ++i) s.ctrl[i] = ctrl[i];
    s.world   = cur.id;
    s.speed   = cur.gm->speed;
    s.traffic = cur.spawn->mode;
    s.cars    = cur.spawn->cars;
    s.preset  = cur.wx->preset;
    s.frozen  = cur.wx->frozen;
    s.rain    = cur.wx->rain;
    s.tod     = cur.tod->t;
    s.stopped = cur.tod->stopped;
    s.labels  = cur.labels->hidden;
    s.line    = cur.line->mode;
    s.dof_forced   = rt->forced;
    s.dof_override = rt->override_on;
    s.dof_focus    = rt->focus;
    s.dof_aperture = rt->aperture;
    return s;
}

// One frame, in CForza::Update's order: CControllerManager::Update (the pad read, then the tick after the original),
// the game update (the replay controls' speed, the simulation), then the camera's PostUpdate.
void FakeGame::frame(bool front, bool key) {
    P.clock.fetch_add(16);
    P.lease_check();
    if (P.hook_on(RVA_PAD)) d_readpad(*this);
    if (P.hook_on(RVA_TICK) && !tick_blocked) {
        dm::TickInfo t{front, key, leave_held};
        dm::tick_guarded(t);
    }
    FGm* gm = cur.gm;
    if (replay && !gm->paused) {
        const float own = 1.0f; // (LT 0 - 0.5) * -2
        gm->speed       = P.hook_on(RVA_DVR) ? d_dvr(*this, own) : own;
    }
    if (!gm->paused) {
        gm->clock += 0.016 * gm->speed;
        if (throttle > 0 && car_controllable()) cur.car->pos[2] += throttle * 0.016f * gm->speed * 20.0f;
        if (unsettle_left > 0) --unsettle_left;
    }
    game_cam(cache); // the game rebuilds its camera cache every frame
    if (P.hook_on(RVA_CAMERA)) d_postupdate(*this);
    // SPEC 26: the renderer's override is only ever on under the director's camera.
    if (rt->override_on && !(dm::holding(dm::HOLD_CAMERA) && cam_target.load() == cur.mc)) ++dof_alone;
    ++frames_run;
}

// ---- dm::GameOps -------------------------------------------------------------------------------------------------------

namespace {
void dummy_detour() {}
struct WxBlob {
    int preset, frozen;
    float rain;
    int prev_choice, has_prev;
};
struct TodBlob {
    float t;
    int stopped;
};
struct FocusBlob { // the render thread object's four values as they were
    uint8_t forced, override_on;
    float focus, aperture;
};
static_assert(sizeof(WxBlob) <= sizeof(dm::Record::blob), "blob");
} // namespace

bool FakeGame::prepare(dm::Features& f) {
    pts.hit(F_PREPARE, false);
    f            = dm::Features{};
    void* orig   = nullptr;
    void* detour = reinterpret_cast<void*>(&dummy_detour);
    f.hook[dm::HOOK_TICK] = P.hook_function("CControllerManager::Update (the tick)", RVA_TICK, detour, &orig) != nullptr;
    f.hook[dm::HOOK_PAD]  = P.hook_call("the ReadPad call (the chord)", RVA_PAD, detour, &orig) != nullptr;
    f.hook[dm::HOOK_CAMERA] =
        P.hook_function("CMultiCam::PostUpdate (the camera override)", RVA_CAMERA, detour, &orig) != nullptr;
    if (!rc1) // 0.1.0 doesn't make the DVR hook (SPEC 13.1)
        f.hook[dm::HOOK_DVR] =
            P.hook_instruction("the DVR's play branch (the replay rate)", RVA_DVR, nullptr, nullptr) != nullptr;
    for (int h = 0; h < dm::HOLD_COUNT; ++h) f.hold[h] = !bad_code[h];
    f.hold[dm::HOLD_CAMERA] = f.hold[dm::HOLD_CAMERA] && f.hook[dm::HOOK_CAMERA];
    f.hold[dm::HOLD_DVR]    = f.hold[dm::HOLD_DVR] && f.hook[dm::HOOK_DVR];
    if (rc1) f.hold[dm::HOLD_DVR] = f.hold[dm::HOLD_LABELS] = f.hold[dm::HOLD_LINE] = false; // G2, SPEC 3.9
    pts.hit(F_PREPARE, true);
    return true;
}

bool FakeGame::read_world(dm::World& w) {
    pts.hit(F_READ, false);
    w             = dm::World{};
    w.valid       = true;
    w.gm          = cur.gm;
    w.car         = cur.car;
    w.pos[0]      = cur.car->pos[0];
    w.pos[1]      = cur.car->pos[1];
    w.pos[2]      = cur.car->pos[2];
    w.speed_mps   = cur.car->speed_mps;
    w.paused      = cur.gm->paused;
    w.view0_split = view0_split;
    w.photo_cam   = photo;
    w.replay      = replay;
    w.forza       = cur.forza;
    w.sim         = cur.sim;
    w.view0       = cur.view0;
    w.mc          = cur.mc;
    w.dyn         = cur.dyn;
    w.rc          = cur.rc;
    w.ctx_module  = cur.ctx_module;
    w.cam_vt      = nullptr;
    w.track       = track;
    w.rec_gen     = rec_gen;
    w.rec_mode    = rec_mode;
    w.ctx         = ctx;
    w.render      = render;
    w.gate        = cur.gm->paused ? dm::REFUSE_PAUSED : gate;
    w.gate_retake = w.gate;
    w.clock       = cur.gm->clock;
    w.settled     = settled();
    // As the real read_world: the per-tick verdict counts the settle terms too (game control, the pause-entry block,
    // a game owner on the stacks), so while the game hasn't settled it says busy; the re-take's leaves them out.
    if (!w.paused && w.gate == dm::REFUSE_NONE && !w.settled) w.gate = dm::REFUSE_BUSY;
    w.free_roam   = free_roam && w.gate == dm::REFUSE_NONE;
    pts.hit(F_READ, true);
    return true;
}

dm::Op FakeGame::take(dm::Hold h, const dm::Take& t, dm::Record& r) {
    const int op = F_TAKE + h;
    switch (h) {
    case dm::HOLD_CAMERA:
        r.obj = cur.mc;
        r.gm  = cur.gm;
        pts.hit(op, false);
        cam_target.store(cur.mc);
        pts.hit(op, true);
        return dm::OP_OK;
    case dm::HOLD_DVR:
        r.obj   = cur.gm;
        r.gm    = cur.gm;
        r.wrote = t.value;
        pts.hit(op, false);
        dvr_rate.store(t.value);
        pts.hit(op, true);
        return dm::OP_OK;
    case dm::HOLD_MASK: {
        r.u32 = t.mask;
        r.gm  = cur.gm;
        pts.hit(op, false);
        bool all = true;
        for (int i = 0; i < 9; ++i) {
            if (!(t.set & (1u << i))) continue;
            while (count_ours(i)) pop_owner(i, kOwner); // left over from before
            r.set |= 1u << i;                           // may be on from here
            ctrl[i].push_front(FEntry{kOwner, t.mask});
            if (i == mask_bad_at || ctrl[i].front().owner != kOwner || count_ours(i) != 1) {
                all = false; // CamProbe takes an entry that doesn't look right off again at once
                pop_owner(i, kOwner);
                if (!count_ours(i)) r.set &= ~(1u << i);
            }
        }
        pts.hit(op, true);
        return all ? dm::OP_OK : dm::OP_PARTIAL;
    }
    case dm::HOLD_SPEED: {
        FGm* gm = cur.gm;
        if (t.again) {
            if (r.obj != gm) return dm::OP_GONE;
            r.prev = r.wrote;
        } else {
            r.obj    = gm;
            r.gm     = gm;
            r.before = gm->speed;
            r.prev   = t.value;
            if (gm->speed == t.value) {
                r.wrote = t.value;
                return dm::OP_NOTHING;
            }
        }
        r.wrote = t.value; // before the call: a fault after the store still leaves a record that matches
        pts.hit(op, false);
        touch(gm);
        gm->speed = t.value;
        pts.hit(op, true);
        return dm::OP_OK;
    }
    case dm::HOLD_TRAFFIC: {
        FSpawn* cs = cur.spawn;
        if (!t.again) {
            r.obj    = cs;
            r.gm     = cur.gm;
            r.u32    = cs->mode;
            r.choice = cs->cars;
        } else if (r.obj != cs) return dm::OP_GONE;
        if (cs->mode == 0) return dm::OP_NOTHING;
        pts.hit(op, false);
        touch(cs);
        cs->mode = 0; // DespawnFestival and DespawnTraffic with fade 0: frozen, a fade wouldn't run
        cs->cars = 0;
        pts.hit(op, true);
        return dm::OP_OK;
    }
    case dm::HOLD_LABELS: {
        FLabels* lb = cur.labels;
        if (!t.again) {
            r.obj = lb;
            r.gm  = cur.gm;
            r.u32 = lb->hidden;
        } else if (r.obj != lb) return dm::OP_GONE;
        if (lb->hidden == 1) return dm::OP_NOTHING;
        pts.hit(op, false);
        touch(lb);
        lb->hidden = 1;
        pts.hit(op, true);
        return dm::OP_OK;
    }
    case dm::HOLD_LINE: {
        FLine* ln = cur.line;
        if (!t.again) {
            r.obj = ln;
            r.gm  = cur.gm;
            r.u32 = static_cast<uint32_t>(ln->mode);
        } else if (r.obj != ln) return dm::OP_GONE;
        if (ln->mode == 2) return dm::OP_NOTHING;
        pts.hit(op, false);
        touch(ln);
        ln->mode = 2;
        pts.hit(op, true);
        return dm::OP_OK;
    }
    case dm::HOLD_WEATHER: {
        FWeather* wx = cur.wx;
        WxBlob b{};
        if (!t.again) {
            r.obj    = wx;
            r.gm     = cur.gm;
            b.preset = wx->preset;
            b.frozen = wx->frozen;
            b.rain   = wx->rain;
        } else {
            if (r.obj != wx) return dm::OP_GONE;
            std::memcpy(&b, r.blob, sizeof b);
            b.prev_choice = r.choice;
            b.has_prev    = 1;
        }
        std::memcpy(r.blob, &b, sizeof b);
        r.choice = t.choice;
        pts.hit(op, false);
        touch(wx);
        if (t.choice < 0) wx->frozen = true;
        else {
            wx->preset = t.choice;
            wx->rain   = t.choice == 5 ? 1.0f : 0.0f;
        }
        pts.hit(op, true);
        return dm::OP_OK;
    }
    case dm::HOLD_TIME: {
        FTod* tod = cur.tod;
        if (!t.again) {
            r.obj = tod;
            r.gm  = cur.gm;
            TodBlob b{tod->t, tod->stopped ? 1 : 0};
            std::memcpy(r.blob, &b, sizeof b);
            r.before = tod->t;
            r.prev   = t.value;
        } else {
            if (r.obj != tod) return dm::OP_GONE;
            r.prev = r.wrote;
        }
        r.wrote  = t.value;
        r.choice = t.choice;
        pts.hit(op, false);
        touch(tod);
        tod->t       = t.value;
        tod->stopped = t.choice == 1;
        pts.hit(op, true);
        return dm::OP_OK;
    }
    case dm::HOLD_FOCUS: {
        // As the real take (hooks\focus.inc): refused unless the block is as its constructor builds it, the forced
        // enable is the game's own 0 or 1, and nobody uses the override; then the two floats, then the two bytes.
        FRt* o = rt;
        ++focus_asked;
        if (!t.again) {
            static const float kBuilt[6] = {1.0f, 2.0f, 30.0f, 0.1f, 50.0f, 1.0f};
            const bool as_built = std::memcmp(o->built, kBuilt, sizeof kBuilt) == 0 && o->switches[0] == 1 &&
                                  o->switches[1] == 1 && o->tail == 0.04f;
            if (!as_built || o->forced > 1) return dm::OP_REFUSED;
            if (o->override_on != 0 || o->focus != 1.0f || o->aperture != 1.0f) return dm::OP_REFUSED;
            r.obj = o;
            r.gm  = cur.gm;
            const FocusBlob b{o->forced, o->override_on, o->focus, o->aperture};
            std::memcpy(r.blob, &b, sizeof b);
        } else if (r.obj != o) return dm::OP_GONE;
        r.wrote = t.value;
        r.prev  = t.aperture;
        pts.hit(op, false);
        o->focus = t.value;
        dof_log += 'f';
        o->aperture = t.aperture;
        dof_log += 'a';
        o->override_on = 1;
        dof_log += 'o';
        o->forced = 1;
        dof_log += 'e';
        pts.hit(op, true);
        return dm::OP_OK;
    }
    default: return dm::OP_REFUSED;
    }
}

dm::Op FakeGame::give_back(dm::Hold h, dm::Record& r) {
    const int op = F_GIVE + h;
    switch (h) {
    case dm::HOLD_CAMERA: // any thread: the mod's own flags only
        pts.hit(op, false);
        cam_target.store(nullptr);
        release_frames.store(2); // velocity 0 and a cut on the next frames, so nothing smears
        pts.hit(op, true);
        return dm::OP_OK;
    case dm::HOLD_DVR: {
        // The hook reads the ledger, so the rate is off already. While the replay plays the DVR writes its own speed
        // from the next frame; paused or closed, nothing would turn the director's rate forwards, so 1.00 goes back,
        // as the DVR does when a scrub ends (CamProbe tw_rev_put_back).
        FGm* gm = cur.gm;
        if (r.obj && r.obj != gm) return dm::OP_GONE;
        if (gm->speed != r.wrote || (replay && !gm->paused)) return dm::OP_OK;
        pts.hit(op, false);
        touch(gm);
        gm->speed = 1.0f;
        pts.hit(op, true);
        return dm::OP_OK;
    }
    case dm::HOLD_MASK: {
        pts.hit(op, false);
        bool had      = false;
        uint32_t left = 0;
        for (int i = 0; i < 9; ++i) {
            if (!(r.set & (1u << i))) continue;
            had = had || count_ours(i) > 0;
            for (int k = 0; k < 4 && count_ours(i); ++k) pop_owner(i, kOwner);
            if (count_ours(i)) left |= 1u << i;
        }
        r.set = left;
        pts.hit(op, true);
        return left ? dm::OP_PARTIAL : had ? dm::OP_OK : dm::OP_NOTHING;
    }
    case dm::HOLD_SPEED: {
        FGm* gm = cur.gm;
        if (r.obj != gm) return dm::OP_GONE;
        const float s = gm->speed;
        if (s != r.wrote && s != r.prev) return s == r.before ? dm::OP_NOTHING : dm::OP_CHANGED;
        pts.hit(op, false);
        touch(gm);
        gm->speed = r.before >= 0 ? r.before : 1.0f;
        pts.hit(op, true);
        return dm::OP_OK;
    }
    case dm::HOLD_TRAFFIC: {
        FSpawn* cs = cur.spawn;
        if (r.obj != cs) return dm::OP_GONE;
        if (cs->mode != 0) return dm::OP_CHANGED;
        if (r.u32 == 0) return dm::OP_NOTHING;
        pts.hit(op, false);
        touch(cs);
        cs->mode = static_cast<uint8_t>(r.u32);
        cs->cars = r.choice; // InstantSpawnBoth
        pts.hit(op, true);
        return dm::OP_OK;
    }
    case dm::HOLD_LABELS: {
        FLabels* lb = cur.labels;
        if (r.obj != lb) return dm::OP_GONE;
        if (lb->hidden != 1) return dm::OP_CHANGED;
        pts.hit(op, false);
        touch(lb);
        lb->hidden = static_cast<uint8_t>(r.u32);
        pts.hit(op, true);
        return dm::OP_OK;
    }
    case dm::HOLD_LINE: {
        FLine* ln = cur.line;
        if (r.obj != ln) return dm::OP_GONE;
        if (ln->mode != 2) return dm::OP_CHANGED;
        pts.hit(op, false);
        touch(ln);
        ln->mode = static_cast<int>(r.u32);
        pts.hit(op, true);
        return dm::OP_OK;
    }
    case dm::HOLD_WEATHER: {
        FWeather* wx = cur.wx;
        if (r.obj != wx) return dm::OP_GONE;
        WxBlob b{};
        std::memcpy(&b, r.blob, sizeof b);
        const bool now  = r.choice < 0 ? wx->frozen : wx->preset == r.choice;
        const bool prev = b.has_prev && (b.prev_choice < 0 ? wx->frozen : wx->preset == b.prev_choice);
        if (!now && !prev) return dm::OP_CHANGED;
        pts.hit(op, false);
        touch(wx);
        wx->preset = b.preset;
        wx->frozen = b.frozen != 0;
        wx->rain   = b.rain;
        pts.hit(op, true);
        return dm::OP_OK;
    }
    case dm::HOLD_TIME: {
        FTod* tod = cur.tod;
        if (r.obj != tod) return dm::OP_GONE;
        if (tod->t != r.wrote && tod->t != r.prev) return dm::OP_CHANGED;
        TodBlob b{};
        std::memcpy(&b, r.blob, sizeof b);
        pts.hit(op, false);
        touch(tod);
        tod->t       = b.t;
        tod->stopped = b.stopped != 0;
        pts.hit(op, true);
        return dm::OP_OK;
    }
    case dm::HOLD_FOCUS: { // any thread: the four saved values, the two bytes first
        FRt* o = rt;
        if (r.obj != o) return dm::OP_GONE;
        FocusBlob b{};
        std::memcpy(&b, r.blob, sizeof b);
        pts.hit(op, false);
        o->override_on = b.override_on;
        dof_log += 'o';
        o->forced = b.forced;
        dof_log += 'e';
        o->focus = b.focus;
        dof_log += 'f';
        o->aperture = b.aperture;
        dof_log += 'a';
        pts.hit(op, true);
        return dm::OP_OK;
    }
    default: return dm::OP_REFUSED;
    }
}

dm::Op FakeGame::check(dm::Hold h, const dm::Record& r) {
    const int op = F_CHECK + h;
    pts.hit(op, false);
    dm::Op res = dm::OP_OK;
    if (h == dm::HOLD_SPEED) {
        if (r.obj != cur.gm) res = dm::OP_GONE;
        else if (cur.gm->speed != r.wrote && cur.gm->speed != r.prev) res = dm::OP_CHANGED;
    } else if (h == dm::HOLD_MASK) {
        for (int i = 0; i < 9; ++i)
            if ((r.set & (1u << i)) && count_ours(i) != 1) res = dm::OP_CHANGED;
    }
    pts.hit(op, true);
    return res;
}

dm::Op FakeGame::give_back_plain(dm::Hold h, dm::Record& r) {
    const int op = F_PLAIN + h;
    pts.hit(op, false);
    if (h == plain_fails) return dm::OP_FAILED;
    if (h == dm::HOLD_MASK) {
        bool found = false;
        for (int i = 0; i < 9; ++i) {
            if (!(r.set & (1u << i))) continue;
            for (FEntry& e : ctrl[i])
                if (e.owner == kOwner) {
                    e.mask = kBase; // one aligned store in place: the entry now lets everything through
                    found  = true;
                }
        }
        pts.hit(op, true);
        return found ? dm::OP_HARMLESS : dm::OP_NOTHING;
    }
    if (h == dm::HOLD_SPEED) {
        FGm* gm = cur.gm;
        if (r.obj != gm) return dm::OP_GONE;
        if (r.before < 0) return dm::OP_REFUSED; // a sign change needs SetReverse, a game call
        const float s = gm->speed;
        if (s != r.wrote && s != r.prev) return s == r.before ? dm::OP_NOTHING : dm::OP_CHANGED;
        touch(gm);
        gm->speed = r.before;
        pts.hit(op, true);
        return dm::OP_OK;
    }
    return dm::OP_REFUSED;
}

// Keep this scene (SPEC 10.6): the time of day stays and its clock goes back to running as it was; the weather
// stays (nothing written). Anything else: refused (the ledger gives it back).
dm::Op FakeGame::keep(dm::Hold h, dm::Record& r) {
    const int op = F_KEEP + h;
    pts.hit(op, false);
    if (h == dm::HOLD_TIME) {
        FTod* tod = cur.tod;
        if (r.obj != tod) return dm::OP_GONE;
        TodBlob b{};
        std::memcpy(&b, r.blob, sizeof b);
        touch(tod);
        tod->stopped = b.stopped != 0;
        pts.hit(op, true);
        return dm::OP_OK;
    }
    if (h == dm::HOLD_WEATHER) {
        if (r.obj != cur.wx) return dm::OP_GONE;
        pts.hit(op, true);
        return dm::OP_OK;
    }
    return dm::OP_REFUSED;
}

uint64_t FakeGame::heartbeat(dm::HookId k) {
    pts.hit(F_HEARTBEAT, false);
    return hb[k].load();
}
bool FakeGame::hook_working(dm::HookId k) {
    pts.hit(F_WORKING, false);
    return working[k].load();
}

// ---- the detours -------------------------------------------------------------------------------------------------------

void d_readpad(FakeGame& g) {
    if (!dm::ready()) return; // every detour passes straight through until the ready flag
    g.hb[dm::HOOK_PAD].fetch_add(1);
}

void d_postupdate(FakeGame& g) {
    if (!dm::ready()) return;
    g.hb[dm::HOOK_CAMERA].fetch_add(1);
    if (!g.working[dm::HOOK_CAMERA].load()) return;
    if (dm::holding(dm::HOLD_CAMERA) && g.cam_target.load() == g.cur.mc) {
        std::memcpy(g.cache, g.dir, sizeof g.cache);
        ++g.overrides;
        return;
    }
    const int rf = g.release_frames.load();
    if (rf > 0) {
        g.release_frames.store(rf - 1);
        ++g.cuts;
    }
}

float d_dvr(FakeGame& g, float own) {
    if (!dm::ready()) return own;
    g.hb[dm::HOOK_DVR].fetch_add(1);
    if (g.working[dm::HOOK_DVR].load() && dm::holding(dm::HOLD_DVR)) return g.dvr_rate.load();
    return own;
}

} // namespace fake

// restore.cpp writes its per-step sentences with dm::log_own (DirectorMode.log only, in the mod). Here they go to the
// fake platform's log with the rest, so the cases can look for them.
namespace dm {
void log_own(const char* fmt, ...) {
    char line[700];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (fake::g_log_target) fake::g_log_target->log(line);
}
} // namespace dm
