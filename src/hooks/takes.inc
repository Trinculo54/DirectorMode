// Director Mode: 1.0 TAKES, the game side: the recorder's reads and the game's packet builder, the game's file
// check, and the cinematic test scene a take plays on. Owner: takes. Included by ops.cpp, inside its anonymous
// namespace, after tick.inc. No hooks: game calls and reads only, each byte-checked (sites.inc T rows, SV_RECORDER
// and SV_TAKES), each guarded, and a fault turns that part off for the session.
//
// Ported from CamProbe 0.4.0: mod_carrec.inc (carrec_car_problem, carrec_pw, carrec_bounds, carrec_replay,
// carrec_sample, carrec_read_raw, carrec_flags, carrec_exists) and mod_cinematic.inc (cin_find, cin_set_fields,
// cin_call, cin_get_time, cin_unload, cin_start's checks and Load, cin_loading's and cin_playing's polls, cin_ending's
// Stop, cin_sim_back, Unload and cin_fields_back). Every call here ran in CamProbe's Sessions 5 and 6 except
// Cinematic::SetTime (PR4: the game's own Play makes it with 0.0, 0x1404DC044).
// Threads: the game thread (the tick), except ops_takes_checked and ops_cin_busy.

constexpr uintptr_t VA_REC_BUILDER  = 0x14026CEF0; // CMsgCarPosRaw builder(car+0x5370, out[21]) (T1)
constexpr uintptr_t VT_SIM_CINE     = 0x142C5FCC0; // ForzaSimulation's ICinematicSim at +0x10 (T1d)
constexpr uintptr_t VT_PW_A         = 0x142EB46E0; // CPhysicsWorld (T1b)
constexpr uintptr_t VT_PW_B         = 0x142EB5C00;
constexpr uintptr_t VA_REWIND_PTR   = 0x1434D5710; // the rewind manager, may be null (+0x131 its playback flag)
constexpr uintptr_t VA_FILESYS_PTR  = 0x1436614F0; // CFileSys* (T2b)
constexpr uintptr_t VT_CFILESYS     = 0x142E6ED18;
constexpr uintptr_t VT_MULTIVOLUME  = 0x142EABB10;
constexpr uintptr_t VA_FS_EXISTS    = 0x1411F9C80; // CFileSys::Exists(fs, const std::string*) -> al (T2)
constexpr uintptr_t VA_CIN_LOAD     = 0x1404DA4D0; // CutsceneComponent::Load(comp, 0x60000, -, -) (T3)
constexpr uintptr_t VA_CIN_UNLOADED = 0x1404DA4B0; // IsUnloaded -> al
constexpr uintptr_t VA_CIN_CINREADY = 0x1404DA3B0; // IsCinematicReady -> al (the gate before Play)
constexpr uintptr_t VA_CIN_FINISHED = 0x1404DA3E0; // IsFinished -> al (once ready)
constexpr uintptr_t VA_CIN_PLAYING  = 0x1404DA440; // IsPlaying -> al (once ready)
constexpr uintptr_t VA_CIN_PLAY     = 0x1404DBFA0; // Play: Rewind, SetTime 0, SetSpeed 1, Start (once ready)
constexpr uintptr_t VA_CIN_STOP     = 0x1404DF620; // Stop: safe in any state
constexpr uintptr_t VA_CIN_UNLOAD   = 0x1404DF790; // Unload(comp, reason): safe in any state
constexpr uintptr_t VA_CIN_GETCIN   = 0x1404DFBF0; // GetCinematic -> Cinematic* (only once ready)
constexpr uintptr_t VA_CIN_GETTIME  = 0x1404D9100; // GetTime -> xmm0
constexpr uintptr_t VA_CIN_FULLY    = 0x1404D4D30; // the FullyPathed setter (-, comp, u8)
constexpr uintptr_t VA_CIN_INGAME   = 0x1404D4CA0; // the InGame setter (-, comp, u8)
constexpr uintptr_t VA_STR_ASSIGN   = 0x14022C300; // std::string::assign(str, text, count)
constexpr uintptr_t VA_GAME_FREE    = 0x14031C7B0; // the game's free (null-safe)
constexpr uintptr_t VA_FIND_ENTITY  = 0x14071B890; // EntityWorld::FindEntity(world, shared_ptr* out, const string*)
constexpr uintptr_t VA_GET_CUTSCENE = 0x1404EAEA0; // Entity::GetComponent<CutsceneComponent>(ent, shared_ptr* out)
constexpr uintptr_t VA_CIN_SETTIME  = 0x14174DFE0; // Cinematic::SetTime(cin, xmm1 t, r8d mode 0 absolute) (T3q, PR4)
constexpr uintptr_t VT_CUTSCENE     = 0x142C8F538; // CutsceneComponent (T3s: its slot 2)
constexpr std::size_t CIN_OWNER = 0xC0, CIN_FILENAME = 0x130, CIN_FULLY = 0x168, CIN_ROUTE = 0x188, CIN_CARMEDIA = 0x1C0,
                      CIN_GRID = 0x268, CIN_INGAME = 0x290, CIN_RES = 0x300, CIN_STATE = 0x314;
constexpr uint32_t kCinLoadFlags = 0x60000;               // what both of the game's callers pass
constexpr char kCinScene[]       = "global/cinematic_test_scene";

struct CinStr { // an MSVC 2012 std::string (x64) as the game lays it out
    union {
        char buf[16];
        char* ptr;
    };
    uint64_t size, cap;
};
struct CinShared { // a std::shared_ptr out-parameter: the object and its _Ref_count_base
    void* ptr;
    void* rep;
};
using BuildFn     = uint8_t* (*)(void* comp, uint8_t* out);
using ExistsFn    = uint8_t (*)(void* fs, const CinStr* path);
using CompFn      = void (*)(void* comp);
using CompBoolFn  = uint8_t (*)(void* comp);
using LoadFn      = void (*)(void* comp, uint32_t flags, void* r8, void* r9);
using UnloadFn    = void (*)(void* comp, const char* reason);
using GetCinFn    = void* (*)(void* comp);
using GetTimeFn   = float (*)(void* comp);
using SetByteFn   = void (*)(void* unused, void* comp, uint8_t v);
using AssignFn    = void* (*)(void* str, const char* text, uint64_t count);
using FreeFn      = void (*)(void* p);
using FindFn      = void* (*)(void* world, CinShared* out, const CinStr* path);
using GetCompFn   = void* (*)(void* ent, CinShared* out);
using SetTimeFn   = void (*)(void* cin, float t, int mode);
template <class F> F fn_at(uintptr_t va) { return reinterpret_cast<F>(VA<void>(va)); }

std::atomic<bool> g_builder_dead{false}; // the builder faulted once: the recorder encodes on its own
std::atomic<bool> g_exists_dead{false};  // the file check faulted once: no take plays this session
std::atomic<bool> g_cin_busy{false};     // a take's cinematic is loaded
void* g_cin_poison;                      // a component a call faulted in: never called again

// The run's own: the component, the car-control value before (sim+0x30C), the timeline's length.
struct CinRun {
    void* comp;
    void* sim;
    bool sim_check;
    uint32_t sim30c;
    float duration;
};
CinRun g_cr;
// What the test scene had before Director Mode's first load (put back after Unload), kept until it's put back.
struct CinFields {
    bool saved;
    void* comp;
    char name[260];
    uint64_t len;
    uint8_t fully, ingame;
};
CinFields g_cf;

// Releases a shared_ptr the game handed out, as the game does (0x140CCBCC9). Only inside a guarded call.
void cin_release(CinShared& s) {
    if (s.rep) {
        char* rep = static_cast<char*>(s.rep);
        if (InterlockedDecrement(reinterpret_cast<volatile LONG*>(rep + 8)) == 0) {
            void** vt = *reinterpret_cast<void***>(rep);
            reinterpret_cast<void (*)(void*)>(vt[0])(rep); // _Destroy
            if (InterlockedDecrement(reinterpret_cast<volatile LONG*>(rep + 0xC)) == 0)
                reinterpret_cast<void (*)(void*)>(vt[1])(rep); // _Delete_this
        }
    }
    s = CinShared{};
}

bool cin_read_str(const void* s, char* out, std::size_t n) {
    out[0] = 0;
    CinStr h{};
    if (!read_ok(s, &h, sizeof h) || h.size > h.cap || h.cap > (1u << 20)) return false;
    const std::size_t len = h.size < n - 1 ? static_cast<std::size_t>(h.size) : n - 1;
    const void* data      = h.cap >= 16 ? static_cast<const void*>(h.ptr) : s;
    if (len && !read_ok(data, out, len)) {
        out[0] = 0;
        return false;
    }
    out[len] = 0;
    return true;
}

// A guarded call into the test scene: a fault poisons the component for the session (cinematic.md 3.5, R19).
bool cin_guard(const char* what, void (*fn)(void*), void* ctx, void* comp) {
    unsigned long code = 0;
    if (guard(fn, ctx, &code)) return true;
    g_cin_poison = comp;
    log_line("TAKES: the game's code faulted inside %s (exception 0x%08lX, caught); Director Mode won't call into the "
             "test scene again this session.",
             what, code);
    return false;
}
bool cin_call(const char* what, uintptr_t va, void* comp, uint8_t* out) {
    struct A {
        uintptr_t va;
        void* comp;
        bool want;
        uint8_t r;
    } a{va, comp, out != nullptr, 0};
    if (!cin_guard(what, [](void* c) {
            auto* a = static_cast<A*>(c);
            if (a->want) a->r = fn_at<CompBoolFn>(a->va)(a->comp);
            else fn_at<CompFn>(a->va)(a->comp);
        }, &a, comp))
        return false;
    if (out) *out = a.r != 0;
    return true;
}
bool cin_set_fields(void* comp, const char* name, uint64_t len, uint8_t fully, uint8_t ingame) {
    struct A {
        void* comp;
        const char* name;
        uint64_t len;
        uint8_t fully, ingame;
    } a{comp, name, len, fully, ingame};
    return cin_guard("setting the test scene's file name", [](void* c) {
        auto* a = static_cast<A*>(c);
        fn_at<AssignFn>(VA_STR_ASSIGN)(static_cast<char*>(a->comp) + CIN_FILENAME, a->name, a->len);
        fn_at<SetByteFn>(VA_CIN_FULLY)(nullptr, a->comp, a->fully);
        fn_at<SetByteFn>(VA_CIN_INGAME)(nullptr, a->comp, a->ingame);
    }, &a, comp);
}
bool cin_unload(void* comp) {
    struct A {
        void* comp;
    } a{comp};
    return cin_guard("CutsceneComponent::Unload",
                     [](void* c) { fn_at<UnloadFn>(VA_CIN_UNLOAD)(static_cast<A*>(c)->comp, "DirectorMode"); }, &a, comp);
}

// The test scene's CutsceneComponent, looked up afresh, or null with `why`.
CinStr g_scene_name;
bool g_scene_name_ok;
void* cin_find(const char*& why) {
    why = nullptr;
    const Game g = game();
    void* world  = nullptr;
    if (!g.forza || !ptr_at(g.forza, 0x460, world) || !world) {
        why = "there's no entity world (loading?)";
        return nullptr;
    }
    if (!g_scene_name_ok) {
        g_scene_name     = CinStr{};
        g_scene_name.cap = 15;
        struct A {
            CinStr* s;
        } a{&g_scene_name};
        unsigned long code = 0;
        if (!guard([](void* c) { fn_at<AssignFn>(VA_STR_ASSIGN)(static_cast<A*>(c)->s, kCinScene, sizeof kCinScene - 1); },
                   &a, &code)) {
            why = "making the test scene's name faulted (caught)";
            return nullptr;
        }
        g_scene_name_ok = true;
    }
    struct L {
        void* world;
        const CinStr* name;
        void* comp;
    } l{world, &g_scene_name, nullptr};
    unsigned long code = 0;
    if (!guard([](void* c) {
            auto* l = static_cast<L*>(c);
            CinShared ent{}, cc{};
            fn_at<FindFn>(VA_FIND_ENTITY)(l->world, &ent, l->name);
            if (ent.ptr) fn_at<GetCompFn>(VA_GET_CUTSCENE)(ent.ptr, &cc);
            cin_release(ent);
            l->comp = cc.ptr; // the world keeps the component alive
            cin_release(cc);
        }, &l, &code)) {
        why = "looking the test scene up faulted (caught)";
        return nullptr;
    }
    if (!l.comp) {
        why = "the test scene global/cinematic_test_scene isn't in the world";
        return nullptr;
    }
    if (!vtable_is(l.comp, VT_CUTSCENE)) {
        why = "the test scene's cutscene component isn't the expected class";
        return nullptr;
    }
    return l.comp;
}

// View 0's car this tick if it's the player's and finished loading (carrec.md 3.1, 3.2), with its dynamics.
const char* rec_car(const Game& g, void*& car, void*& dyn) {
    car = dyn = nullptr;
    if (!g.gm || !g.sim) return "the game isn't running yet";
    if (!g.view0) return "there's no game view";
    if (!g.car) return "the camera isn't following a car";
    int32_t kind = -1;
    if (!rd_at(g.car, 0x4D08, kind)) return "the car can't be read";
    if (kind != 0) return "the car the camera follows isn't the player's";
    void* owner = nullptr;
    if (!ptr_at(g.car, 0x5370, owner) || owner != g.car) return "the car hasn't finished loading";
    void* d = nullptr;
    if (!ptr_at(g.car, 0x4C08, d) || (!vtable_is(d, VT_DYN_A) && !vtable_is(d, VT_DYN_B))) return "the car's physics isn't there";
    car = g.car;
    dyn = d;
    return nullptr;
}

// The physics world, the way the builder reaches it: CGameManager+0x98, its ICinematicSim at +0x10, the world at +0x328.
void* rec_pw(void* gm) {
    void* sim = nullptr;
    void* pw  = nullptr;
    if (!gm || !ptr_at(gm, 0x98, sim) || !vtable_is(sim, VT_SIM) ||
        !vtable_is(static_cast<char*>(sim) + 0x10, VT_SIM_CINE) || !ptr_at(sim, 0x328, pw) ||
        (!vtable_is(pw, VT_PW_A) && !vtable_is(pw, VT_PW_B)))
        return nullptr;
    return pw;
}

bool rec_replay() { // the game's own test (0x140729FB6); a failed read counts as yes
    void* watch = nullptr;
    void* rw    = nullptr;
    if (!rd(VA<void>(VA_WATCH_PTR), watch) || !rd(VA<void>(VA_REWIND_PTR), rw)) return true;
    uint32_t stream   = 0;
    uint8_t rewinding = 0;
    if (watch && !rd_at(watch, 0x40, stream)) return true;
    if (rw && !rd_at(rw, 0x131, rewinding)) return true;
    return stream != 0 || rewinding != 0;
}

} // namespace

// ---- public ------------------------------------------------------------------------------------------------------------

bool ops_takes_checked(bool& recorder, bool& takes) {
    recorder = g_sv[SV_RECORDER];
    takes    = g_sv[SV_TAKES] && g_sv[SV_RECORDER];
    return recorder;
}

bool ops_rec_tick(RecTick& out) {
    out          = RecTick{};
    const Game g = game();
    void* car    = nullptr;
    void* dyn    = nullptr;
    if (!g_base || rec_car(g, car, dyn)) return false;
    double clock = 0;
    uint8_t paused = 0;
    float pos[4] = {}, vel[4] = {};
    if (!rd_at(g.gm, 0x40, clock) || !rd_at(g.gm, 0x28, paused) ||
        !read_ok(static_cast<char*>(dyn) - 0x390, pos, sizeof pos) ||
        !read_ok(static_cast<char*>(dyn) - 0x350, vel, sizeof vel))
        return false;
    out.ok        = true;
    out.clock     = clock;
    out.gm        = g.gm;
    out.sim       = g.sim;
    out.car       = car;
    out.dyn       = dyn;
    out.pw        = rec_pw(g.gm);
    out.paused    = paused != 0;
    out.replay    = rec_replay();
    out.pos[0]    = pos[0];
    out.pos[1]    = pos[1];
    out.pos[2]    = pos[2];
    out.speed_mps = std::sqrt(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
    return true;
}

bool ops_rec_bounds(void* pw, RecBounds& b) {
    b             = RecBounds{};
    uint8_t flag  = 0;
    void* section = nullptr;
    if (!pw || !rd_at(pw, 0x205E8, flag) || !rd_at(pw, 0x20080, section)) return false;
    if (flag) {
        b.kind = rd_at(pw, 0x205C0, b.min) && rd_at(pw, 0x205D0, b.max) ? RB_CACHED : RB_UNREADABLE;
        return b.kind == RB_CACHED;
    }
    for (int i = 0; i < 3; ++i) b.min[i] = -16000.0f, b.max[i] = 16000.0f;
    b.kind = section ? RB_UNKNOWN : RB_DEFAULTS;
    return true;
}

bool ops_rec_sample(RecSample& s, const char** why) {
    s       = RecSample{};
    *why    = nullptr;
    const Game g = game();
    void* car = nullptr;
    void* dyn = nullptr;
    if (const char* w = rec_car(g, car, dyn)) {
        *why = w;
        return false;
    }
    void* pw = rec_pw(g.gm);
    if (!pw) {
        *why = "the physics world isn't there";
        return false;
    }
    double clock = 0;
    if (!rd_at(g.gm, 0x40, clock)) {
        *why = "the game clock can't be read";
        return false;
    }
    s.t = clock;
    // 1. The game's builder, on view 0's car of this same tick, every link it reads checked this tick (carrec.md 3.3).
    if (g_sv[SV_RECORDER] && !g_builder_dead.load(std::memory_order_relaxed)) {
        alignas(16) uint8_t buf[32] = {};
        struct A {
            void* comp;
            uint8_t* out;
        } a{static_cast<char*>(car) + 0x5370, buf};
        unsigned long code = 0;
        if (guard([](void* p) {
                auto* a = static_cast<A*>(p);
                fn_at<BuildFn>(VA_REC_BUILDER)(a->comp, a->out);
            }, &a, &code)) {
            std::memcpy(s.game, buf, 21);
            s.game_ok = true;
        } else {
            g_builder_dead.store(true);
            log_line("The recorder: the game's packet builder faulted (exception 0x%08lX, caught); for the rest of the "
                     "session the samples use Director Mode's own encoder.",
                     code);
        }
    }
    // 2. The same state the builder's getters read, read directly.
    char* d = static_cast<char*>(dyn);
    uint8_t in[0x18];
    if (!read_ok(d - 0x390, s.pos, sizeof s.pos) || !read_ok(d - 0x380, s.rows, sizeof s.rows) ||
        !read_ok(d - 0x350, s.vel, sizeof s.vel) || !read_ok(d + 0xDF8, in, sizeof in) || !rd_at(d, 0xAA1, s.gear) ||
        !rd_at(d, 0x148, s.engine) || !rd_at(d, 0x1CC, s.redline)) {
        *why = "the car's state can't be read";
        return false;
    }
    std::memcpy(s.in, in, sizeof s.in);
    s.in17 = in[0x17];
    // 3. The bounds now (after the builder, which may have just worked them out).
    ops_rec_bounds(pw, s.b);
    return true;
}

int ops_game_sees(const char* path) {
    if (!g_sv[SV_TAKES] || g_exists_dead.load()) return -1;
    void* fs   = nullptr;
    void* vt   = nullptr;
    void* slot = nullptr;
    if (!rd(VA<void>(VA_FILESYS_PTR), fs) || !fs || (!vtable_is(fs, VT_CFILESYS) && !vtable_is(fs, VT_MULTIVOLUME)) ||
        !rd(fs, vt) || !rd_at(vt, 0xE8, slot) || slot != VA<void>(VA_FS_EXISTS))
        return -1;
    struct A {
        void* fs;
        const char* path;
        uint64_t n;
        uint8_t yes;
    } a{fs, path, std::strlen(path), 0};
    unsigned long code = 0;
    if (!guard([](void* c) {
            auto* a = static_cast<A*>(c);
            CinStr s{};
            s.cap = 15;
            fn_at<AssignFn>(VA_STR_ASSIGN)(&s, a->path, a->n);
            a->yes = fn_at<ExistsFn>(VA_FS_EXISTS)(a->fs, &s);
            if (s.cap >= 16) fn_at<FreeFn>(VA_GAME_FREE)(s.ptr);
        }, &a, &code)) {
        g_exists_dead.store(true);
        log_line("TAKES: the game's file check faulted (exception 0x%08lX, caught); no take plays this session.", code);
        return -1;
    }
    return a.yes ? 1 : 0;
}

bool ops_cin_load(const char* file, char* why, std::size_t n) {
    why[0] = 0;
    if (!g_sv[SV_TAKES]) {
        std::snprintf(why, n, "the test scene's checks failed at start-up");
        return false;
    }
    if (g_cin_busy.load()) {
        std::snprintf(why, n, "a take's cinematic is still loaded");
        return false;
    }
    const char* w = nullptr;
    void* comp    = cin_find(w);
    if (!comp) {
        std::snprintf(why, n, "%s", w);
        return false;
    }
    if (comp == g_cin_poison) {
        std::snprintf(why, n, "the test scene faulted earlier this session");
        return false;
    }
    uint32_t st   = 0;
    uint8_t fully = 0, ingame = 0, grid = 0;
    uint64_t route = 0, carmedia = 0;
    uint32_t uses  = 0;
    void* owner    = nullptr;
    char name[260];
    rd_at(comp, CIN_STATE, st);
    cin_read_str(static_cast<char*>(comp) + CIN_FILENAME, name, sizeof name);
    rd_at(comp, CIN_FULLY, fully);
    rd_at(comp, CIN_INGAME, ingame);
    rd_at(comp, CIN_GRID, grid);
    rd_at(comp, CIN_ROUTE + 0x10, route);
    rd_at(comp, CIN_CARMEDIA + 0x10, carmedia);
    if (!ptr_at(comp, CIN_OWNER, owner) || !rd_at(owner, 8, uses) || !uses) {
        std::snprintf(why, n, "the test scene isn't part of the world (its owner is gone)");
        return false;
    }
    if (grid || route || carmedia) {
        std::snprintf(why, n, "the test scene has a grid index, a route or a car (%u, %llu, %llu); expected none", grid,
                      static_cast<unsigned long long>(route), static_cast<unsigned long long>(carmedia));
        return false;
    }
    uint8_t un = 0;
    if (!cin_call("CutsceneComponent::IsUnloaded", VA_CIN_UNLOADED, comp, &un)) {
        std::snprintf(why, n, "checking the test scene faulted (caught)");
        return false;
    }
    if (!un) {
        log_line("TAKES: the test scene had a cinematic loaded (state %u, \"%s\"); unloading it first.", st, name);
        if (!cin_unload(comp) || !cin_call("CutsceneComponent::IsUnloaded", VA_CIN_UNLOADED, comp, &un) || !un) {
            std::snprintf(why, n, "the test scene's old cinematic didn't unload");
            return false;
        }
    }
    g_cr      = CinRun{};
    g_cr.comp = comp;
    if (g_cf.saved && g_cf.comp != comp) g_cf.saved = false; // another world's test scene
    if (!g_cf.saved) {
        std::snprintf(g_cf.name, sizeof g_cf.name, "%s", name);
        g_cf.len    = std::strlen(g_cf.name);
        g_cf.fully  = fully;
        g_cf.ingame = ingame;
        g_cf.comp   = comp;
        g_cf.saved  = true;
    }
    const Game g  = game();
    g_cr.sim       = g.sim;
    g_cr.sim_check = g.sim && rd_at(g.sim, 0x30C, g_cr.sim30c);
    g_cin_busy.store(true);
    if (!cin_set_fields(comp, file, std::strlen(file), 0, 1)) {
        std::snprintf(why, n, "setting the test scene's file name faulted (caught)");
        g_cin_busy.store(false);
        return false;
    }
    struct A {
        void* comp;
    } a{comp};
    if (!cin_guard("CutsceneComponent::Load",
                   [](void* c) { fn_at<LoadFn>(VA_CIN_LOAD)(static_cast<A*>(c)->comp, kCinLoadFlags, nullptr, nullptr); },
                   &a, comp)) {
        std::snprintf(why, n, "Load faulted (caught)");
        return false; // ops_cin_end puts the rest back
    }
    st = 0;
    rd_at(comp, CIN_STATE, st);
    if (st == 0) {
        std::snprintf(why, n, "Load did nothing (the test scene isn't part of the world)");
        return false;
    }
    return true;
}

bool ops_cin_poll(CinPoll& p) {
    p          = CinPoll{};
    void* comp = g_cr.comp;
    if (!comp || comp == g_cin_poison || !g_cin_busy.load()) return false;
    void* res   = nullptr;
    uint8_t b34 = 0;
    rd_at(comp, CIN_STATE, p.state);
    if (ptr_at(comp, CIN_RES, res) && res) rd_at(res, 0x34, b34);
    p.failed = p.state == 3 && res && b34 == 6;
    uint8_t ready = 0;
    if (!cin_call("CutsceneComponent::IsCinematicReady", VA_CIN_CINREADY, comp, &ready)) return false;
    p.ok    = true;
    p.ready = ready != 0;
    if (!p.ready) return true;
    if (!(g_cr.duration > 0)) {
        struct A {
            void* comp;
            void* cin;
        } a{comp, nullptr};
        if (!cin_guard("CutsceneComponent::GetCinematic",
                       [](void* c) {
                           auto* a = static_cast<A*>(c);
                           a->cin  = fn_at<GetCinFn>(VA_CIN_GETCIN)(a->comp);
                       },
                       &a, comp))
            return p.ok = false;
        void* tl  = nullptr;
        float dur = 0;
        if (a.cin && ptr_at(a.cin, 0x68, tl) && rd_at(tl, 0x48, dur)) g_cr.duration = dur;
    }
    p.duration    = g_cr.duration;
    uint8_t fin = 0, play = 0;
    struct T {
        void* comp;
        float t;
    } t{comp, 0};
    if (!cin_call("CutsceneComponent::IsFinished", VA_CIN_FINISHED, comp, &fin) ||
        !cin_call("CutsceneComponent::IsPlaying", VA_CIN_PLAYING, comp, &play) ||
        !cin_guard("CutsceneComponent::GetTime",
                   [](void* c) {
                       auto* t = static_cast<T*>(c);
                       t->t    = fn_at<GetTimeFn>(VA_CIN_GETTIME)(t->comp);
                   },
                   &t, comp))
        return p.ok = false;
    p.finished = fin != 0;
    p.playing  = play != 0;
    p.t        = t.t;
    return true;
}

bool ops_cin_play() {
    void* comp = g_cr.comp;
    return comp && comp != g_cin_poison && g_cin_busy.load() &&
           cin_call("CutsceneComponent::Play", VA_CIN_PLAY, comp, nullptr);
}

bool ops_cin_set_time(float t) {
    void* comp = g_cr.comp;
    if (!comp || comp == g_cin_poison || !g_cin_busy.load() || !g_sv[SV_TAKES]) return false;
    struct A {
        void* comp;
        float t;
    } a{comp, t};
    return cin_guard("Cinematic::SetTime", [](void* c) {
        auto* a   = static_cast<A*>(c);
        void* cin = fn_at<GetCinFn>(VA_CIN_GETCIN)(a->comp);
        if (cin) fn_at<SetTimeFn>(VA_CIN_SETTIME)(cin, a->t, 0);
    }, &a, comp);
}

void ops_cin_end(char* note, std::size_t n) {
    note[0]    = 0;
    void* comp = g_cr.comp;
    if (!comp || !g_cin_busy.load()) return;
    const char* w = nullptr;
    if (cin_find(w) != comp) {
        std::snprintf(note, n, "the test scene went with its world; nothing to unload");
        g_cin_busy.store(false);
        g_cf.saved = false;
        return;
    }
    if (comp == g_cin_poison) {
        std::snprintf(note, n, "the test scene faulted, so it's left loaded");
        g_cin_busy.store(false);
        return;
    }
    cin_call("CutsceneComponent::Stop", VA_CIN_STOP, comp, nullptr);
    // The car-control value CamProbe's P8 put back after a shot (cin_sim_back), if the cinematic changed it.
    const Game g  = game();
    uint32_t v30c = 0;
    char sim[120] = "the car-control value couldn't be compared";
    if (g_cr.sim_check && g.sim == g_cr.sim && rd_at(g.sim, 0x30C, v30c)) {
        if (v30c != g_cr.sim30c) {
            uint32_t now30c = v30c;
            const bool put  = wr_at(g.sim, 0x30C, g_cr.sim30c) && rd_at(g.sim, 0x30C, now30c) && now30c == g_cr.sim30c;
            std::snprintf(sim, sizeof sim, "the car-control value was %u after the take and %u before: %s", v30c,
                          g_cr.sim30c, put ? "put back" : "couldn't put it back");
        } else std::snprintf(sim, sizeof sim, "the car-control value is unchanged (%u)", v30c);
    }
    uint32_t st = 0xFF;
    if (cin_unload(comp)) rd_at(comp, CIN_STATE, st);
    bool fields = false;
    if (st == 0 && g_cf.saved && g_cf.comp == comp && cin_set_fields(comp, g_cf.name, g_cf.len, g_cf.fully, g_cf.ingame)) {
        g_cf.saved = false;
        fields     = true;
    }
    std::snprintf(note, n, "%s; %s (load state %u)%s", sim, st == 0 ? "unloaded" : "Unload left it loaded", st,
                  fields ? "; the test scene's own file name is back" : "");
    g_cin_busy.store(false);
}

bool ops_cin_busy() { return g_cin_busy.load(std::memory_order_acquire); }

// 0.3.0: the test scene has one owner at a time. Before the TAKES tab plays a take it asks whether a cinematic that
// isn't Director Mode's is on it (another mod's, or the game's own use of it): ops_cin_load would unload that one
// first, so the tab refuses instead. The lookup and IsUnloaded are the calls ops_cin_load itself makes first.
int ops_cin_other() {
    if (g_cin_busy.load()) return 0; // Director Mode's own take is the one loaded
    if (!g_sv[SV_TAKES]) return -1;
    const char* w = nullptr;
    void* comp    = cin_find(w);
    if (!comp || comp == g_cin_poison) return -1;
    uint8_t un = 0;
    if (!cin_call("CutsceneComponent::IsUnloaded", VA_CIN_UNLOADED, comp, &un)) return -1;
    return un ? 0 : 1;
}

bool ops_car_flags(uint8_t out[4]) {
    const Game g = game();
    return g.car && rd_at(g.car, 0x50F5, out[0]) && rd_at(g.car, 0x59BA, out[1]) && rd_at(g.car, 0x59C9, out[2]) &&
           rd_at(g.car, 0x59C8, out[3]);
}

namespace { // back into ops.cpp's anonymous namespace
