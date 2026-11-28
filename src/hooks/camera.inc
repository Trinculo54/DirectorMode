// Director Mode: K3, the camera override: CMultiCam::PostUpdate 0x140FE61C0 (hook_function, essential). Owner: spine
// (SPEC.txt sections 7.3 and 13.1). Included by ops.cpp, inside its anonymous namespace.
//
// PostUpdate fills view 0's camera cache (+0x220..+0x2C7) from the active camera every frame (CamProbe camera.md
// 2.3; K3b-K3f check the fields it writes). The detour lets the game fill it first, keeps a copy of the game's own
// pose (ops_game_pose: the picture opening eases from), and while the ledger holds HOLD_CAMERA writes the director's
// view over it: the position (float and double), velocity 0 (a still camera: no motion blur), forward, up, the view
// matrix as the game's LookToLH builds it, and the vertical field of view. A cut sets +0x219, which MultiCamView
// reads through view+0xC0 (K3g) to reset its post effects (camera.md 3.1.7). After the hold ends, two release frames
// write velocity 0 and the cut flag, so nothing smears (CamProbe P2).
//
// It acts only for view 0's camera director, and only on the tick's thread, where the director wrote the pose before
// PostUpdate ran (the same thread: no lock). Off switch: g_on[HOOK_CAMERA] (a caught fault in its work turns it off,
// and the ledger closes: restore.cpp hooks_went_off). Heartbeat: g_hb[HOOK_CAMERA], each overridden frame. Manifest:
// K3. Replaced by: camera ownership with guaranteed release (new; request #2 is read-only).

constexpr uintptr_t VA_POSTUPDATE = 0x140FE61C0;
constexpr std::size_t MC_CUT = 0x219, MC_CACHE = 0x220, kCacheLen = 0xA8; // camera.md 2.3
constexpr std::size_t CB_POS = 0x00, CB_VEL = 0x10, CB_FWD = 0x20, CB_UP = 0x30, CB_VIEW = 0x40, CB_FOV = 0x80,
                      CB_POSD = 0x88;

struct CamPose { // the director's view, written by the director on the tick's thread before PostUpdate
    double e[3];
    float f[3], u[3];
    float fov;
    bool valid;
};
CamPose g_pose;
std::atomic<void*> g_cam_target{nullptr}; // the camera director the override is for (HOLD_CAMERA's take)
std::atomic<void*> g_cam_last{nullptr};   // ... and the one it was last for, which gets the release frames
std::atomic<int> g_cam_release{0};        // frames of "velocity 0 and a cut" after the override ends
std::atomic<bool> g_cam_cut{false};       // a cut on the next overridden frame
std::atomic<void*> g_view0_mc{nullptr};   // view 0's camera director, as the tick's world read last saw it
Pose g_game_pose;                         // the game's own pose, as PostUpdate last built it for view 0 (game thread)
bool g_game_pose_ok;

// 1.0 TAKES (PR5): the camera while a take plays. TCAM_TICK is the director's pose as above; TCAM_POST poses the same
// framing again here, from the car as it is after the game's update (the tick runs before it, so at speed its car is
// a step behind); TCAM_GAME writes nothing (the game's own camera). Game thread only (the tick and PostUpdate).
std::atomic<int> g_take_cam{TCAM_TICK};
struct PostLocal {        // the tick's pose in the car's level frame, and the dynamics it was read from
    bool valid;
    void* dyn;
    V3 eye, fwd, up;
};
PostLocal g_post_local;
PostStats g_post_stats;   // how far the PostUpdate eye was from the tick's

// The director's pose posed again from the car now (TCAM_POST); false leaves the tick's pose.
bool post_repose(CamPose& p) {
    const PostLocal& l = g_post_local;
    if (!l.valid || !l.dyn) return false;
    float pos[4] = {}, rows[12] = {};
    if (!read_ok(static_cast<char*>(l.dyn) - 0x390, pos, sizeof pos) ||
        !read_ok(static_cast<char*>(l.dyn) - 0x380, rows, sizeof rows))
        return false;
    CarPose c{};
    c.pos    = V3{pos[0], pos[1], pos[2]};
    c.row[2] = V3{rows[8], rows[9], rows[10]};
    if (!finite3(c.pos) || !finite3(c.row[2])) return false;
    make_level_frame(c);
    const V3 e = car_point(c, l.eye), f = norm(car_dir(c, l.fwd)), u = norm(car_dir(c, l.up));
    if (!finite3(e) || len(f) < 0.5 || len(u) < 0.5) return false;
    const double d = len(e - V3{p.e[0], p.e[1], p.e[2]});
    ++g_post_stats.frames;
    g_post_stats.sum_m += d;
    if (d > g_post_stats.max_m) g_post_stats.max_m = d;
    p.e[0] = e.x;
    p.e[1] = e.y;
    p.e[2] = e.z;
    p.f[0] = float(f.x);
    p.f[1] = float(f.y);
    p.f[2] = float(f.z);
    p.u[0] = float(u.x);
    p.u[1] = float(u.y);
    p.u[2] = float(u.z);
    return true;
}

using PostUpdateFn = void (*)(void* self, float dt, unsigned char flag);
PostUpdateFn o_postupdate;

// The view matrix as the game's LookToLH builds it (CamProbe mod_camera.inc build_view).
void build_view(const float e[3], const float f[3], const float u0[3], float m[16]) {
    const V3 fw = norm(V3{f[0], f[1], f[2]});
    const V3 r  = norm(cross(V3{u0[0], u0[1], u0[2]}, fw));
    const V3 uu = cross(fw, r);
    const V3 ed{e[0], e[1], e[2]};
    const float out[16] = {float(r.x),  float(uu.x), float(fw.x), 0, float(r.y),        float(uu.y),
                           float(fw.y), 0,           float(r.z),  float(uu.z), float(fw.z), 0,
                           float(-dot(r, ed)), float(-dot(uu, ed)), float(-dot(fw, ed)), 1};
    std::memcpy(m, out, sizeof out);
}

struct PostCtx {
    void* self;
    float dt;
};
void post_work(void* c) {
    auto* p = static_cast<PostCtx*>(c);
    if (tick_thread() != GetCurrentThreadId()) return; // only where the director wrote the pose
    unsigned char blk[kCacheLen];
    const bool view0 = p->self == g_view0_mc.load(std::memory_order_acquire);
    void* const tgt  = g_cam_target.load(std::memory_order_acquire);
    if (p->self != tgt && p->self != g_cam_last.load(std::memory_order_acquire) && !view0) return;
    if (!read_ok(static_cast<char*>(p->self) + MC_CACHE, blk, sizeof blk)) return;
    if (view0) { // the game's own picture, before anything of the director's is written over it
        double e[3];
        float f[3], u[3], fov = 0;
        std::memcpy(e, blk + CB_POSD, sizeof e);
        std::memcpy(f, blk + CB_FWD, sizeof f);
        std::memcpy(u, blk + CB_UP, sizeof u);
        std::memcpy(&fov, blk + CB_FOV, sizeof fov);
        const Pose gp{V3{e[0], e[1], e[2]}, norm(V3{f[0], f[1], f[2]}), norm(V3{u[0], u[1], u[2]}), fov};
        if (finite3(gp.eye) && len(gp.fwd) > 0.5 && len(gp.up) > 0.5 && std::isfinite(fov) && fov > 0.01 && fov < 3.0) {
            g_game_pose    = gp;
            g_game_pose_ok = true;
        }
    }
    if (p->self != tgt && p->self != g_cam_last.load(std::memory_order_acquire)) return;
    bool cut = false;
    if (p->self == tgt && holding(HOLD_CAMERA) && g_pose.valid) {
        g_hb[HOOK_CAMERA].fetch_add(1, std::memory_order_relaxed);
        const int style = g_take_cam.load(std::memory_order_relaxed);
        if (style == TCAM_GAME) return; // a take on the game's own camera: its picture stays
        CamPose cp = g_pose;
        if (style == TCAM_POST) post_repose(cp);
        const float ef[3] = {float(cp.e[0]), float(cp.e[1]), float(cp.e[2])};
        float m[16];
        build_view(ef, cp.f, cp.u, m);
        const float zero[3] = {0, 0, 0};
        std::memcpy(blk + CB_POS, ef, sizeof ef);
        std::memcpy(blk + CB_VEL, zero, sizeof zero); // a still camera: no motion blur
        std::memcpy(blk + CB_FWD, cp.f, sizeof cp.f);
        std::memcpy(blk + CB_UP, cp.u, sizeof cp.u);
        std::memcpy(blk + CB_VIEW, m, sizeof m);
        std::memcpy(blk + CB_FOV, &cp.fov, sizeof cp.fov);
        std::memcpy(blk + CB_POSD, cp.e, sizeof cp.e);
        cut = g_cam_cut.exchange(false);
    } else if (p->self == tgt && holding(HOLD_CAMERA)) {
        g_hb[HOOK_CAMERA].fetch_add(1, std::memory_order_relaxed); // held, no pose yet: the game's picture stays
        return;
    } else {
        const int rf = g_cam_release.load(std::memory_order_acquire);
        if (rf <= 0) return; // the game's own camera, untouched
        g_cam_release.store(rf - 1, std::memory_order_release);
        std::memset(blk + CB_VEL, 0, 12);
        cut = true;
    }
    write_ok(static_cast<char*>(p->self) + MC_CACHE, blk, sizeof blk);
    if (cut) wr_at(p->self, MC_CUT, static_cast<uint8_t>(1));
}

void d_postupdate(void* self, float dt, unsigned char flag) {
    o_postupdate(self, dt, flag); // the game fills the cache first, every frame
    if (!ready() || !g_on[HOOK_CAMERA].load(std::memory_order_relaxed)) return;
    PostCtx c{self, dt};
    unsigned long code = 0;
    if (!guard(post_work, &c, &code)) {
        g_on[HOOK_CAMERA].store(false); // the module's switch: the tick then closes
        log_line("Director Mode's camera override failed (exception 0x%08lX, caught), so it switched itself off.", code);
    }
}

// 0.3.6: K4, the near clip (hook_function on the camera directors' forwarder 0x140FE2F60, optional). Every frame the
// view asks its camera director how near the renderer may stop drawing (0x140FDD4E9), and the director passes the
// question to the game's active camera: 0.2 m from the cockpit camera, more from a chase camera. With a chase camera
// underneath (0.3.5), whatever was close to Director Mode's camera in a cabin was cut away: the driver's head, the roof
// lining. While the override shows a camera within kNearCarM of the car's position the answer is kNearM (a cabin
// shot); within kRigCarM it is kRigM (0.3.7: a camera riding on the car, by a wheel or along its side); anywhere else,
// and whenever the override isn't showing, it is the game's own. The detour only answers: nothing is written.
// Off switch: NearClip=0. Manifest: K4.
// shortcut: two distances by how far the camera is from the car, not a near clip that follows what is really in
// front of it; give it a row or an ini value if something close is still cut, or the far distance shimmers.
constexpr uintptr_t VA_NEARCLIP = 0x140FE2F60;
constexpr float kNearM = 0.05f, kNearCarM = 1.6f, kRigM = 0.10f, kRigCarM = 4.0f;
std::atomic<float> g_near{0.0f}; // set with the pose on the tick's thread; 0: the game's own
bool g_near_made;
using NearFn = float (*)(void* director);
NearFn o_near;

float near_for(const V3& eye, const CarPose& c) {
    const double d = c.valid ? len(eye - c.pos) : 1e9;
    return d < kNearCarM ? kNearM : d < kRigCarM ? kRigM : 0.0f;
}

float d_near(void* director) {
    const float game = o_near(director);
    const float want = g_near.load(std::memory_order_relaxed);
    return want > 0 && want < game && director == g_cam_target.load(std::memory_order_acquire) &&
                   holding(HOLD_CAMERA) && g_take_cam.load(std::memory_order_relaxed) != TCAM_GAME
               ? want
               : game;
}

bool make_near_hook() {
    g_near_made = platform_ops()->hook_function("the camera directors' near clip (Director Mode's cabin shots)",
                                                VA_NEARCLIP - kGameBase, reinterpret_cast<void*>(&d_near),
                                                reinterpret_cast<void**>(&o_near)) != nullptr;
    return g_near_made;
}

bool make_camera_hook() {
    g_made[HOOK_CAMERA] = platform_ops()->hook_function("CMultiCam::PostUpdate (Director Mode's camera)",
                                                        VA_POSTUPDATE - kGameBase, reinterpret_cast<void*>(&d_postupdate),
                                                        reinterpret_cast<void**>(&o_postupdate)) != nullptr;
    return g_made[HOOK_CAMERA];
}
