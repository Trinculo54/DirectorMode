// Director Mode: the evaluator (no overshoot, timing), the shot's edits, undo and the recipes.
// Owner: camera (SPEC.txt section 17). What it does: SPEC.txt section 15 (c).
//
// Links camera.cpp, shot.cpp, recipes.cpp and lens.cpp (its key rows) with shot_stubs.cpp (settings, the feel, tips,
// tour events, logs and the HUD's sounds, recorded; what Vista is told, recorded). Every case prints one line; the
// last line is "N cases, M failed", and the exit code is 1 on any failure. -v echoes the modules' log lines.
#include "director.hpp"
#include "vista_shots.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace dm;

namespace dm {
namespace stub { // shot_stubs.cpp
void reset();
Settings& settings_rw();
void set_feel(int feel);
void set_echo(bool on);
int tip_count(int id);
int tip_last_a(int id);
int tips_total();
int tour_count(int e);
int sound_count(uint32_t s);
int pulse_count();
int log_count(const char* needle);
int vista_finds();
int vista_count();
bool vista_call(int i, uint32_t& id, bool& named, std::string& name, float& at, float& length, uint32_t& flags);
} // namespace stub
} // namespace dm

// =====================================================================================================================
// The cases' scaffolding
// =====================================================================================================================

namespace {

int g_cases = 0, g_failed = 0;
bool g_ok = true;
std::string g_name, g_why;

void begin(const char* name) {
    g_name = name;
    g_ok   = true;
    g_why.clear();
    stub::reset();
}
void end() {
    ++g_cases;
    if (!g_ok) ++g_failed;
    std::printf("%s  %s%s%s\n", g_ok ? "ok  " : "FAIL", g_name.c_str(), g_ok ? "" : ": ", g_ok ? "" : g_why.c_str());
}
void fail(int line, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void fail(int line, const char* fmt, ...) {
    if (!g_ok) return; // the first failure of a case says why
    g_ok = false;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    g_why = "line " + std::to_string(line) + ": " + buf;
}
#define CHECK(cond, ...)                                                                                               \
    do {                                                                                                               \
        if (!(cond)) fail(__LINE__, __VA_ARGS__);                                                                      \
    } while (0)

double wrap180(double a) {
    a = std::fmod(a + 180.0, 360.0);
    if (a < 0) a += 360.0;
    return a - 180.0;
}
double unwrap_near(double a, double ref) { return ref + wrap180(a - ref); }

// UTF-8 to UTF-16 units (the HUD layer's limits count those).
int u16_len(const char* s) {
    int n = 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p;) {
        if (*p < 0x80) p += 1, n += 1;
        else if ((*p >> 5) == 6) p += 2, n += 1;
        else if ((*p >> 4) == 14) p += 3, n += 1;
        else p += 4, n += 2;
    }
    return n;
}

CarPose make_car(V3 pos, double heading_deg) {
    CarPose c{};
    c.valid     = true;
    c.pos       = pos;
    const double h = rad(heading_deg);
    c.row[2]    = V3{std::sin(h), 0, std::cos(h)};
    c.row[1]    = kUp;
    c.row[0]    = cross(kUp, c.row[2]);
    c.vel       = V3{0, 0, 0};
    c.speed_mps = 0;
    make_level_frame(c);
    return c;
}

const CarPose kCarA = make_car(V3{1017.3, 136.4, -1799.9}, 30.0);
const CarPose kCarB = make_car(V3{-2410.0, 20.5, 3301.25}, -135.0);

// Game time doesn't exist here: a clock in ms and a frame counter, as the session's Frame has them.
struct Sim {
    uint64_t now = 5000000;
    uint64_t n   = 0;
    CarPose car  = kCarA;
    Frame frame(double step_ms, const InputFrame* in = nullptr) {
        now += static_cast<uint64_t>(std::llround(step_ms));
        ++n;
        Frame f{};
        f.n      = n;
        f.now_ms = now;
        f.dt     = std::min(std::max(step_ms / 1000.0, 0.0), kDtMax);
        f.car    = car;
        if (in) f.in = *in;
        else f.in.hold_btn = -1;
        f.in.tab_jump = -1;
        return f;
    }
};

InputFrame no_input() {
    InputFrame in{};
    in.hold_btn = -1;
    in.tab_jump = -1;
    return in;
}
InputFrame press(Btn b) {
    InputFrame in   = no_input();
    in.b.pressed    = bit(b);
    in.b.down       = bit(b);
    return in;
}
InputFrame tap(Btn b) {
    InputFrame in = no_input();
    in.b.tapped   = bit(b);
    return in;
}
InputFrame held(Btn b) {
    InputFrame in = no_input();
    in.b.held     = bit(b);
    in.b.down     = bit(b);
    return in;
}

// One tick of SHOT: its frame, then the camera's end of frame (as the session runs them, SPEC 4.1).
TabOut shot_tick(Sim& s, double step_ms, const InputFrame& in) {
    const Frame f = s.frame(step_ms, &in);
    TabOut out{};
    shot_frame(f, out);
    cam_frame_end(f);
    return out;
}
TabOut shot_idle(Sim& s, int ticks, double step_ms = 1000.0 / 60) {
    TabOut out{};
    const InputFrame in = no_input();
    for (int i = 0; i < ticks; ++i) out = shot_tick(s, step_ms, in);
    return out;
}
TabOut recipes_tick(Sim& s, double step_ms, const InputFrame& in) {
    const Frame f = s.frame(step_ms, &in);
    TabOut out{};
    recipes_frame(f, out);
    cam_frame_end(f);
    return out;
}

// The camera opened from a game camera behind the car at `mm`.
void open_camera(Sim& s, double mm = 35.0) {
    const Pose game = look_at(car_point(s.car, V3{0, 2.0, -7.0}), target_point(s.car), fov_from_mm(mm));
    cam_open(game, s.car);
    const Frame f = s.frame(1000.0 / 60);
    cam_frame_end(f);
}

// A fresh SHOT: the camera open, the shot empty, nothing to undo.
void fresh_shot(Sim& s) {
    open_camera(s);
    shot_load(Shot{});
    undo_clear();
    Frame f = s.frame(1000.0 / 60);
    shot_enter(f);
}

Key follow_key(float t, float az, float r, float h, float fy, float fp, float mm) {
    Key k{};
    k.t           = t;
    k.kind        = KEY_FOLLOW;
    k.azimuth     = az;
    k.radius      = r;
    k.height      = h;
    k.frame_yaw   = fy;
    k.frame_pitch = fp;
    k.mm          = mm;
    key_fill(k);
    return k;
}
Key free_key(float t, float x, float y, float z, float yaw, float pitch, float mm) {
    Key k{};
    k.t     = t;
    k.kind  = KEY_FREE;
    k.ex    = x;
    k.ey    = y;
    k.ez    = z;
    k.yaw   = yaw;
    k.pitch = pitch;
    k.mm    = mm;
    key_fill(k);
    return k;
}

Shot shot_of(std::initializer_list<Key> keys) {
    Shot s{};
    for (const Key& k : keys) s.keys[s.count++] = k;
    return s;
}

// Glide until the camera rests (at most 3 s of 60 fps).
void settle(Sim& s) {
    for (int i = 0; i < 180 && cam().gliding; ++i) shot_idle(s, 1);
    shot_idle(s, 1);
}

double angle_deg(V3 a, V3 b) {
    const double c = std::max(-1.0, std::min(1.0, dot(norm(a), norm(b))));
    return deg(std::acos(c));
}
bool pose_near(const Pose& a, const Pose& b, double eye_m, double look_deg) {
    return len(a.eye - b.eye) <= eye_m && angle_deg(a.fwd, b.fwd) <= look_deg && std::fabs(a.fov - b.fov) <= 1e-6;
}

// A pose read back as a segment's six channels (the test's own maths, independent of the evaluator): Follow car
// (azimuth, ln radius, height, frame yaw, frame pitch, ln mm) or free (x, y, z, yaw, pitch, ln mm), the angle
// unwrapped near `ref`.
void channels_of(const Pose& p, const CarPose& car, bool follow, double ref, double out[6]) {
    const double th = settings().target_height;
    const V3 e      = car_local(car, p.eye);
    const V3 d      = norm(car_local_dir(car, p.fwd));
    const double yl = deg(std::atan2(d.x, d.z)), pl = deg(std::asin(std::max(-1.0, std::min(1.0, d.y))));
    if (follow) {
        const double r  = std::hypot(e.x, e.z);
        const double az = unwrap_near(deg(std::atan2(e.x, e.z)), ref);
        const double h  = e.y - th;
        out[0] = az;
        out[1] = std::log(r);
        out[2] = h;
        out[3] = wrap180(yl - (az + 180.0));
        out[4] = pl - deg(std::atan2(-h, r));
    } else {
        out[0] = e.x;
        out[1] = e.y;
        out[2] = e.z;
        out[3] = unwrap_near(yl, ref);
        out[4] = pl;
    }
    out[5] = std::log(mm_from_fov(p.fov));
}

// Random shots of 2-16 keys, mixed kinds. Follow keys keep r >= 3 m and -1 <= h <= 10 m, so no mix of the channels
// can turn the look past the orbit's +/-89 degree clamp (which would hide the frame pitch from the read-back).
Shot random_shot(std::mt19937& rng, double max_gap = 2.0) {
    std::uniform_real_distribution<double> u(0.0, 1.0);
    auto rnd   = [&](double a, double b) { return a + (b - a) * u(rng); };
    Shot s{};
    s.count    = 2 + static_cast<uint32_t>(rng() % 15);
    double t   = 0;
    for (uint32_t i = 0; i < s.count; ++i) {
        if (i) t += rnd(0.2, max_gap);
        const float mm = static_cast<float>(std::exp(rnd(std::log(14.0), std::log(200.0))));
        if (u(rng) < 0.5) {
            const double r = std::exp(rnd(std::log(3.0), std::log(60.0)));
            const double h = rnd(-1.0, 10.0);
            s.keys[i] = follow_key(static_cast<float>(t), static_cast<float>(rnd(-400, 400)), static_cast<float>(r),
                                   static_cast<float>(h), static_cast<float>(rnd(-40, 40)),
                                   static_cast<float>(rnd(-15, 15)), mm);
        } else {
            s.keys[i] = free_key(static_cast<float>(t), static_cast<float>(rnd(-40, 40)), static_cast<float>(rnd(-1, 15)),
                                 static_cast<float>(rnd(-40, 40)), static_cast<float>(rnd(-180, 180)),
                                 static_cast<float>(rnd(-60, 60)), mm);
        }
        s.keys[i].t = static_cast<float>(t);
    }
    return s;
}

// =====================================================================================================================
// The evaluator (SPEC 7.5)
// =====================================================================================================================

void case_no_overshoot() {
    begin("evaluator: no overshoot, 2000 random shots of 2-16 mixed keys sampled every 1 ms");
    std::mt19937 rng(20261104);
    const CarPose cars[2] = {kCarA, kCarB};
    long long samples = 0;
    int worst_shot = -1;
    double worst = 0;
    for (int n = 0; n < 2000 && g_ok; ++n) {
        const Shot s       = random_shot(rng);
        const CarPose& car = cars[n & 1];
        for (uint32_t i = 0; i + 1 < s.count && g_ok; ++i) {
            const Key& k0 = s.keys[i];
            const Key& k1 = s.keys[i + 1];
            const bool follow = k0.kind == KEY_FOLLOW && k1.kind == KEY_FOLLOW;
            const int ai      = follow ? 0 : 3;
            double a[6], b[6];
            channels_of(key_pose(k0, car), car, follow, follow ? k0.azimuth : 0.0, a);
            channels_of(key_pose(k1, car), car, follow, follow ? k1.azimuth : a[ai], b);
            double prev[6];
            std::memcpy(prev, a, sizeof prev);
            const int ms0 = static_cast<int>(std::ceil(k0.t * 1000.0)), ms1 = static_cast<int>(std::floor(k1.t * 1000.0));
            for (int ms = ms0; ms <= ms1 && g_ok; ++ms) {
                double c[6];
                channels_of(shot_eval(s, car, ms / 1000.0), car, follow, prev[ai], c);
                ++samples;
                for (int ch = 0; ch < 6; ++ch) {
                    const double lo = std::min(a[ch], b[ch]), hi = std::max(a[ch], b[ch]);
                    const double tol = (ch == 1 || ch == 5) && follow ? 1e-5 : (follow ? (ch == 2 ? 1e-4 : 2e-3)
                                                                                      : (ch < 3 ? 1e-4 : (ch == 5 ? 1e-5 : 2e-3)));
                    const double out_by = std::max(lo - c[ch], c[ch] - hi);
                    if (out_by > worst) {
                        worst      = out_by;
                        worst_shot = n;
                    }
                    CHECK(out_by <= tol,
                          "shot %d segment %u (%s) channel %d at %.3f s: %.6f is outside %.6f..%.6f", n, i,
                          follow ? "follow" : "free", ch, ms / 1000.0, c[ch], lo, hi);
                }
                std::memcpy(prev, c, sizeof prev);
            }
        }
    }
    std::printf("      %lld samples; the furthest any channel strayed outside its keys was %.2g (shot %d), "
                "within rounding\n", samples, worst, worst_shot);
    end();
}

void case_keys_on_time() {
    begin("evaluator: every key passed at its own time, ends easing in and out");
    std::mt19937 rng(77);
    for (int n = 0; n < 400 && g_ok; ++n) {
        const Shot s       = random_shot(rng);
        const CarPose& car = n & 1 ? kCarB : kCarA;
        for (uint32_t i = 0; i < s.count && g_ok; ++i) {
            const Pose want = key_pose(s.keys[i], car);
            const Pose got  = shot_eval(s, car, s.keys[i].t);
            CHECK(pose_near(got, want, 1e-4, 1e-3), "shot %d key %u at %.3f s is %.6f m and %.6f deg off", n, i + 1,
                  s.keys[i].t, len(got.eye - want.eye), angle_deg(got.fwd, want.fwd));
            // A microsecond either side stays close: no jump at a key, whichever segment's form is used.
            for (double dt : {-1e-6, 1e-6}) {
                const double t = s.keys[i].t + dt;
                if (t < 0 || t > shot_length(s)) continue;
                const Pose q = shot_eval(s, car, t);
                CHECK(len(q.eye - want.eye) < 0.01 && angle_deg(q.fwd, want.fwd) < 0.5,
                      "shot %d jumps at key %u (%.4f m, %.4f deg in 1 us)", n, i + 1, len(q.eye - want.eye),
                      angle_deg(q.fwd, want.fwd));
            }
        }
        // The ends: velocity 0 (every channel's rate over the first and last millisecond is a sliver of the
        // segment's average rate).
        const uint32_t last = s.count - 1;
        struct End {
            double t, tn;
            uint32_t a, b;
        } ends[2] = {{0.0, 0.001, 0, 1}, {s.keys[last].t, s.keys[last].t - 0.001, last - 1, last}};
        for (const End& e : ends) {
            const Key& k0     = s.keys[e.a];
            const Key& k1     = s.keys[e.b];
            const bool follow = k0.kind == KEY_FOLLOW && k1.kind == KEY_FOLLOW;
            const int ai      = follow ? 0 : 3;
            double a[6], b[6], c0[6], c1[6];
            channels_of(key_pose(k0, car), car, follow, follow ? k0.azimuth : 0.0, a);
            channels_of(key_pose(k1, car), car, follow, follow ? k1.azimuth : a[ai], b);
            channels_of(shot_eval(s, car, e.t), car, follow, e.t == 0.0 ? a[ai] : b[ai], c0);
            channels_of(shot_eval(s, car, e.tn), car, follow, c0[ai], c1);
            const double h = k1.t - k0.t;
            for (int ch = 0; ch < 6; ++ch) {
                const double avg  = std::fabs(b[ch] - a[ch]) / h;
                const double rate = std::fabs(c1[ch] - c0[ch]) / 0.001;
                CHECK(rate <= 0.05 * avg + 1e-3, "shot %d doesn't ease at %.3f s: channel %d moves %.4f/s against "
                      "%.4f/s on average", n, e.t, ch, rate, avg);
            }
        }
    }
    // One key, none, and times outside the shot.
    const Shot one = shot_of({follow_key(0, 35, 5.5f, -0.15f, 0, 2, 28)});
    CHECK(pose_near(shot_eval(one, kCarA, 3.0), key_pose(one.keys[0], kCarA), 1e-9, 1e-9), "one key isn't that key");
    const Shot two = shot_of({follow_key(0, 0, 6, 0, 0, 0, 35), follow_key(4, 90, 6, 0, 0, 0, 35)});
    CHECK(pose_near(shot_eval(two, kCarA, -2.0), key_pose(two.keys[0], kCarA), 1e-9, 1e-9), "t < 0 isn't key 1");
    CHECK(pose_near(shot_eval(two, kCarA, 99.0), key_pose(two.keys[1], kCarA), 1e-9, 1e-9), "t > length isn't the last");
    const Pose none = shot_eval(Shot{}, kCarA, 1.0);
    CHECK(finite3(none.eye) && finite3(none.fwd) && len(none.fwd) > 0.99, "an empty shot gives a broken pose");
    end();
}

// =====================================================================================================================
// Playing (SPEC 7.5, 7.8)
// =====================================================================================================================

Shot test_shot3() {
    return shot_of({follow_key(0, 20, 7, 0.5f, 0, 0, 35), follow_key(4, 110, 6, 1.0f, 5, -2, 50),
                    free_key(8, -4.0f, 1.2f, -6.0f, 30, -5, 28)});
}

void case_real_time_hitches() {
    begin("playing: the pose each tick is the evaluator at the clock's time, through 50-170 ms hitches");
    Sim s;
    fresh_shot(s);
    const Shot shot = shot_of({follow_key(0, 20, 7, 0.5f, 0, 0, 35), follow_key(3, 110, 6, 1.0f, 5, -2, 50),
                               free_key(5.5f, -4.0f, 1.2f, -6.0f, 30, -5, 28), follow_key(9, 300, 9, 2.0f, 0, 0, 24)});
    shot_load(shot);
    std::mt19937 rng(5);
    Frame f = s.frame(16.667);
    shot_play(f);
    cam_frame_end(f);
    const uint64_t start = s.now;
    CHECK(shot_play_state() == PLAY_PLAYING, "not playing after shot_play");
    CHECK(cam().cut, "starting to play isn't a cut");
    int ticks = 0, hitches = 0;
    while (shot_play_state() != PLAY_NONE && ticks < 5000 && g_ok) {
        double step = 1000.0 / 60;
        if (rng() % 9 == 0) {
            step = 50 + static_cast<double>(rng() % 121);
            ++hitches;
        }
        shot_tick(s, step, no_input());
        ++ticks;
        if (shot_play_state() == PLAY_NONE) break;
        const double t = std::min(static_cast<double>(s.now - start) / 1000.0, static_cast<double>(shot_length(shot)));
        CHECK(std::fabs(shot_play_t() - t) < 1e-9, "the playhead reads %.6f s, the clock %.6f s", shot_play_t(), t);
        CHECK(pose_near(cam().pose, shot_eval(shot, s.car, t), 1e-9, 1e-9), "tick %d at %.3f s isn't the evaluator's pose",
              ticks, t);
    }
    CHECK(hitches > 10, "too few hitches to mean anything (%d)", hitches);
    CHECK(shot_play_state() == PLAY_NONE && shot_current() == 3, "the playback didn't stop on the last key");
    end();
}

void case_timing_fps() {
    begin("playing: the end, the 1 s hold and the stop land within a frame at 30, 60, 144 and 240 fps");
    for (double fps : {30.0, 60.0, 144.0, 240.0}) {
        Sim s;
        fresh_shot(s);
        const Shot shot = test_shot3();
        shot_load(shot);
        const double L = shot_length(shot);
        Frame f        = s.frame(1000.0 / fps);
        shot_play(f);
        cam_frame_end(f);
        const uint64_t start = s.now;
        // Integer ms clock: steps of floor/ceil so the average is the frame rate.
        double acc = 0;
        uint64_t prev = start;
        bool saw_hold = false, done = false;
        for (int i = 0; i < 20000 && !done && g_ok; ++i) {
            acc += 1000.0 / fps;
            const double step = std::floor(acc);
            acc -= step;
            const int before = shot_play_state();
            const TabOut out = shot_tick(s, step, no_input());
            const double el  = static_cast<double>(s.now - start) / 1000.0;
            const double pel = static_cast<double>(prev - start) / 1000.0;
            const int st     = shot_play_state();
            if (before == PLAY_PLAYING && st == PLAY_END_HOLD) {
                saw_hold = true;
                CHECK(el >= L && pel < L, "%.0f fps: the end came at %.4f s (the tick before %.4f), not at %.1f s", fps, el,
                      pel, L);
                CHECK(pose_near(cam().pose, key_pose(shot.keys[2], s.car), 1e-6, 1e-4), "%.0f fps: not on the last key",
                      fps);
            }
            if (st == PLAY_NONE) {
                done = true;
                CHECK(saw_hold, "%.0f fps: no hold on the last key", fps);
                CHECK(el >= L + 1.0 && pel < L + 1.0, "%.0f fps: stopped at %.4f s, not after the 1 s hold", fps, el);
                CHECK(out.play_done, "%.0f fps: the stop didn't report play_done", fps);
                CHECK(shot_current() == 2, "%.0f fps: the current key isn't the last", fps);
            } else {
                CHECK(out.busy && out.hold_mask == 0, "%.0f fps: SHOT isn't busy (no holds) while playing", fps);
            }
            prev = s.now;
        }
        CHECK(done, "%.0f fps: the playback never stopped", fps);
    }
    end();
}

void case_pause_and_stop() {
    begin("playing: A pauses and carries on, Y stops on the nearest key, B stops");
    Sim s;
    fresh_shot(s);
    shot_load(test_shot3());
    Frame f = s.frame(16);
    shot_play(f);
    cam_frame_end(f);
    shot_idle(s, 60, 25.0); // 1.5 s
    const double t1 = shot_play_t();
    shot_tick(s, 16, press(BTN_A));
    CHECK(shot_play_state() == PLAY_PAUSED, "A didn't pause");
    const Pose held_pose = cam().pose;
    shot_idle(s, 120, 25.0); // 3 s paused
    CHECK(std::fabs(shot_play_t() - t1) < 0.02, "the playhead moved while paused (%.3f -> %.3f)", t1, shot_play_t());
    CHECK(pose_near(cam().pose, held_pose, 1e-9, 1e-9), "the camera moved while paused");
    shot_tick(s, 16, press(BTN_A));
    CHECK(shot_play_state() == PLAY_PLAYING, "A didn't carry on");
    shot_idle(s, 140, 25.0); // to about 5.0 s
    const double t2 = shot_play_t();
    CHECK(t2 > 4.5 && t2 < 5.6, "the playhead is at %.2f s, expected about 5", t2);
    const TabOut out = shot_tick(s, 16, press(BTN_Y));
    CHECK(shot_play_state() == PLAY_NONE && out.play_done, "Y didn't stop");
    CHECK(shot_current() == 1, "stopped at %.2f s, the current key should be key 2 (4 s), it's %d", t2,
          shot_current() + 1);
    CHECK(cam().gliding, "no glide to the nearest key");
    settle(s);
    CHECK(cam_at_key(shot_get().keys[1], s.car), "the glide didn't land on key 2");
    // B stops too.
    f = s.frame(16);
    shot_play(f);
    cam_frame_end(f);
    shot_idle(s, 10);
    const TabOut ob = shot_tick(s, 16, press(BTN_B));
    CHECK(shot_play_state() == PLAY_NONE && ob.play_done && !ob.leave, "B didn't stop the playback (or left)");
    // shot_stop from outside (a pause of the game, a tab change).
    f = s.frame(16);
    shot_play(f);
    cam_frame_end(f);
    shot_idle(s, 10);
    shot_stop();
    CHECK(shot_play_state() == PLAY_NONE && shot_current() == 0, "shot_stop didn't stop on key 1");
    end();
}

// 0.2.3: what Vista was told (vista_shots.h's shot()), newest last: told(-1) is the last call.
struct Told {
    uint32_t id = 0;
    bool named  = false;
    std::string name;
    float at = 0, length = 0;
    uint32_t flags = 0;
};
Told told(int i) {
    Told t;
    stub::vista_call(i, t.id, t.named, t.name, t.at, t.length, t.flags);
    return t;
}
// One tick as the session runs it: SHOT's frame, then what Vista is told (the mode open).
TabOut told_tick(Sim& s, double step_ms, const InputFrame& in, int slot = 0, const char* name = nullptr,
                 bool clean = false) {
    const TabOut out = shot_tick(s, step_ms, in);
    shot_tell(true, slot, name, clean);
    return out;
}
void told_play(Sim& s, int slot = 0, const char* name = nullptr, bool clean = false) {
    const Frame f = s.frame(16);
    shot_play(f);
    cam_frame_end(f);
    shot_tell(true, slot, name, clean);
}

void case_tell_vista() {
    begin("Vista is told the playing shot each tick (paused, the hold, Action's take), and once that it stopped");
    Sim s;
    fresh_shot(s);
    const Shot shot = test_shot3();
    shot_load(shot);
    const float L = shot_length(shot);

    // Nothing plays: nothing is told, and Vista isn't looked for.
    for (int i = 0; i < 5; ++i) told_tick(s, 16, no_input());
    CHECK(stub::vista_count() == 0 && stub::vista_finds() == 0,
          "with nothing playing Vista was told %d times and looked for %d times", stub::vista_count(),
          stub::vista_finds());

    // The player's own shot with the bar up: no number, no name, playing from 0 s, once a tick.
    told_play(s);
    Told t = told(-1);
    CHECK(stub::vista_finds() == 1 && stub::vista_count() == 1,
          "the play start looked for Vista %d times and told it %d times", stub::vista_finds(), stub::vista_count());
    CHECK(t.id == 0 && !t.named && t.at == 0.0f && t.length == L && t.flags == VISTA_SHOT_PLAYING,
          "the first call: id %u, name %d, %.3f of %.3f s, flags 0x%X", t.id, t.named, t.at, t.length, t.flags);
    float prev = 0;
    for (int i = 0; i < 60 && g_ok; ++i) { // 1.5 s
        told_tick(s, 25, no_input());
        t = told(-1);
        CHECK(stub::vista_count() == i + 2, "not one call a tick (%d after %d ticks)", stub::vista_count(), i + 1);
        CHECK(t.flags == VISTA_SHOT_PLAYING && t.at > prev && std::fabs(t.at - shot_play_t()) < 1e-6 && t.length == L,
              "playing: flags 0x%X, %.4f s after %.4f s (the playhead %.4f s) of %.3f s", t.flags, t.at, prev,
              shot_play_t(), t.length);
        prev = t.at;
    }
    CHECK(stub::vista_finds() == 1, "Vista was looked for %d times during one playback", stub::vista_finds());

    // Paused: held where it is. Carried on: playing again.
    told_tick(s, 16, press(BTN_A));
    const float at_pause = told(-1).at;
    CHECK(told(-1).flags == VISTA_SHOT_PAUSED, "A paused it, and Vista was told flags 0x%X", told(-1).flags);
    for (int i = 0; i < 40 && g_ok; ++i) {
        told_tick(s, 25, no_input());
        t = told(-1);
        CHECK(t.flags == VISTA_SHOT_PAUSED && t.at == at_pause, "paused: flags 0x%X at %.4f s (it paused at %.4f s)",
              t.flags, t.at, at_pause);
    }
    told_tick(s, 16, press(BTN_A));
    CHECK(told(-1).flags == VISTA_SHOT_PLAYING, "A carried on, and Vista was told flags 0x%X", told(-1).flags);

    // To the end: the 1 s hold on the last key is still playing, at the length itself; then one call with no flags.
    int hold_ticks = 0;
    bool done      = false;
    for (int i = 0; i < 2000 && !done && g_ok; ++i) {
        const int before = stub::vista_count();
        const TabOut out = told_tick(s, 25, no_input());
        t                = told(-1);
        CHECK(stub::vista_count() == before + 1, "%d calls in one tick", stub::vista_count() - before);
        if (shot_play_state() == PLAY_END_HOLD) {
            ++hold_ticks;
            CHECK(t.flags == VISTA_SHOT_PLAYING && t.at == L && t.length == L, "the hold: flags 0x%X at %.4f of %.3f s",
                  t.flags, t.at, t.length);
        } else if (shot_play_state() == PLAY_NONE) {
            done = true;
            CHECK(out.play_done, "the playback stopped without play_done");
            CHECK(t.id == 0 && !t.named && t.flags == 0 && t.at == L && t.length == L,
                  "the end: id %u, name %d, flags 0x%X at %.4f of %.3f s", t.id, t.named, t.flags, t.at, t.length);
        } else {
            CHECK(t.flags == VISTA_SHOT_PLAYING && t.at < L, "before the end: flags 0x%X at %.4f s", t.flags, t.at);
        }
    }
    CHECK(done && hold_ticks >= 38, "the playback didn't end after its hold (%d ticks of hold)", hold_ticks);
    int n = stub::vista_count();
    for (int i = 0; i < 10; ++i) told_tick(s, 16, no_input());
    CHECK(stub::vista_count() == n, "Vista was told %d more times after the shot stopped", stub::vista_count() - n);

    // A saved slot as an Action take: its number and name, and CLEAN beside PLAYING and PAUSED. Vista is looked for
    // again at this play start (the stand-in never finds it). Y stops it: by then the session has the player's own
    // shot back, and the one call still names the slot.
    told_play(s, 3, "Golden hour", true);
    t = told(-1);
    CHECK(stub::vista_finds() == 2, "Vista was looked for %d times by the second play start", stub::vista_finds());
    CHECK(t.id == 3 && t.named && t.name == "Golden hour" && t.at == 0.0f &&
              t.flags == (VISTA_SHOT_PLAYING | VISTA_SHOT_CLEAN),
          "the take's first call: id %u, name '%s', %.3f s, flags 0x%X", t.id, t.name.c_str(), t.at, t.flags);
    for (int i = 0; i < 20; ++i) told_tick(s, 25, no_input(), 3, "Golden hour", true);
    told_tick(s, 16, press(BTN_A), 3, "Golden hour", true);
    t = told(-1);
    CHECK(t.id == 3 && t.flags == (VISTA_SHOT_PAUSED | VISTA_SHOT_CLEAN), "the take paused: id %u, flags 0x%X", t.id,
          t.flags);
    const float at_stop = t.at;
    n                   = stub::vista_count();
    const TabOut oy     = shot_tick(s, 16, press(BTN_Y));
    shot_tell(true, 0, nullptr, false);
    shot_tell(true, 0, nullptr, false);
    t = told(-1);
    CHECK(oy.play_done && stub::vista_count() == n + 1, "Y stopped the take, and Vista was told %d times",
          stub::vista_count() - n);
    CHECK(t.id == 3 && !t.named && t.flags == 0 && t.at == at_stop && t.length == L,
          "the take's stop: id %u, name %d, flags 0x%X at %.4f s (it was at %.4f s)", t.id, t.named, t.flags, t.at,
          at_stop);

    // Longer while playing: the length told follows. Then the mode is no longer open while the shot still plays (a
    // leave, a put-back): for Vista it stopped, once.
    told_play(s);
    for (int i = 0; i < 10; ++i) told_tick(s, 25, no_input());
    told_tick(s, 16, press(BTN_RIGHT));
    CHECK(told(-1).length == L + 1.0f && told(-1).flags == VISTA_SHOT_PLAYING, "a second longer: Vista was told %.3f s",
          told(-1).length);
    n = stub::vista_count();
    shot_tell(false, 0, nullptr, false);
    shot_tell(false, 0, nullptr, false);
    t = told(-1);
    CHECK(stub::vista_count() == n + 1 && t.flags == 0 && t.id == 0 && t.length == L + 1.0f,
          "the mode closed: Vista was told %d times, last flags 0x%X", stub::vista_count() - n, t.flags);
    shot_stop();
    shot_tell(false, 0, nullptr, false);
    CHECK(stub::vista_count() == n + 1, "Vista was told again after the stop it had heard");

    // shot_stop from outside (a pause of the game, a tab change): once. And if another shot plays by the very next
    // tick, the first is said to have stopped before the second is told.
    told_play(s, 2, "Dusk", false);
    for (int i = 0; i < 5; ++i) told_tick(s, 25, no_input(), 2, "Dusk", false);
    n = stub::vista_count();
    shot_stop();
    shot_tell(true, 0, nullptr, false);
    CHECK(stub::vista_count() == n + 1 && told(-1).id == 2 && told(-1).flags == 0,
          "shot_stop: %d calls, id %u, flags 0x%X", stub::vista_count() - n, told(-1).id, told(-1).flags);
    told_play(s, 2, "Dusk", false);
    told_tick(s, 25, no_input(), 2, "Dusk", false);
    n                = stub::vista_count();
    const int finds  = stub::vista_finds();
    told_tick(s, 25, no_input(), 5, "Night", true);
    const Told first = told(-2);
    t                = told(-1);
    CHECK(stub::vista_count() == n + 2 && stub::vista_finds() == finds + 1 && first.id == 2 && !first.named &&
              first.flags == 0 && t.id == 5 && t.name == "Night" && t.flags == (VISTA_SHOT_PLAYING | VISTA_SHOT_CLEAN),
          "another shot at once: %d calls, then id %u flags 0x%X, then id %u flags 0x%X", stub::vista_count() - n,
          first.id, first.flags, t.id, t.flags);
    shot_stop();
    shot_tell(true, 0, nullptr, false);
    end();
}

void case_shorter_longer() {
    begin("playing: shorter and longer scale the keys and the playhead, within limits, one undo entry a playback");
    Sim s;
    fresh_shot(s);
    const Shot before = test_shot3(); // 0, 4, 8 s
    shot_load(before);
    Frame f = s.frame(16);
    shot_play(f);
    cam_frame_end(f);
    shot_idle(s, 80, 25.0); // 2 s
    const double t_before = shot_play_t();
    const int depth0      = undo_depth();
    InputFrame right      = press(BTN_RIGHT);
    shot_tick(s, 0.0, right);
    CHECK(std::fabs(shot_length(shot_get()) - 9.0) < 1e-5, "longer: %.3f s, expected 9", shot_length(shot_get()));
    CHECK(std::fabs(shot_get().keys[1].t - 4.5) < 1e-5, "key 2 should scale to 4.5 s, it's %.4f", shot_get().keys[1].t);
    CHECK(std::fabs(shot_play_t() - t_before * 9.0 / 8.0) < 1e-6, "the playhead didn't keep its place (%.4f, %.4f)",
          shot_play_t(), t_before * 9.0 / 8.0);
    CHECK(undo_depth() == depth0 + 1, "the first change didn't push one undo entry");
    InputFrame rep = no_input();
    rep.b.repeat   = bit(BTN_RIGHT);
    shot_tick(s, 0.0, rep);
    CHECK(std::fabs(shot_length(shot_get()) - 10.0) < 1e-5, "a held right (repeat) didn't make it longer");
    CHECK(undo_depth() == depth0 + 1, "the second change pushed another undo entry");
    for (int i = 0; i < 30; ++i) shot_tick(s, 0.0, press(BTN_LEFT));
    CHECK(std::fabs(shot_length(shot_get()) - 1.0) < 1e-5, "shorter stops at max(1, 0.5 * 2) = 1 s, it's %.3f",
          shot_length(shot_get()));
    CHECK(stub::sound_count(FH2_SOUND_ERROR) > 0, "no ERROR sound at the limit");
    for (int i = 0; i < 130; ++i) shot_tick(s, 0.0, press(BTN_RIGHT));
    CHECK(std::fabs(shot_length(shot_get()) - 120.0) < 1e-4, "longer stops at 2:00, it's %.3f", shot_length(shot_get()));
    CHECK(undo_depth() == depth0 + 1, "one playback's changes made %d undo entries", undo_depth() - depth0);
    for (uint32_t i = 1; i < shot_get().count; ++i)
        CHECK(shot_get().keys[i].t > shot_get().keys[i - 1].t, "times stopped increasing");
    shot_tick(s, 16, press(BTN_Y));
    UndoEntry e{};
    CHECK(undo_pop(e) && e.kind == UNDO_SHOT && e.what == UNDO_LENGTH, "the entry isn't UNDO_LENGTH");
    CHECK(std::fabs(shot_length(e.shot) - 8.0) < 1e-6, "the undo entry doesn't hold the 8 s shot");
    shot_restore(e.shot);
    CHECK(std::fabs(shot_length(shot_get()) - 8.0) < 1e-6 && std::fabs(shot_get().keys[1].t - 4.0) < 1e-6,
          "undo didn't bring the 8 s shot back");
    // A second playback pushes its own entry; a 16-key shot's shortest is 7.5 s.
    Shot many{};
    for (int i = 0; i < 16; ++i) many.keys[many.count++] = follow_key(i * 2.0f, i * 20.0f, 6, 0.5f, 0, 0, 35);
    shot_load(many);
    f = s.frame(16);
    shot_play(f);
    cam_frame_end(f);
    const int depth1 = undo_depth();
    for (int i = 0; i < 40; ++i) shot_tick(s, 0.0, press(BTN_LEFT));
    CHECK(std::fabs(shot_length(shot_get()) - 7.5) < 1e-4, "16 keys: shorter stops at 7.5 s, it's %.3f",
          shot_length(shot_get()));
    CHECK(undo_depth() == depth1 + 1, "a new playback didn't push its own entry");
    end();
}

// =====================================================================================================================
// Editing (SPEC 7.8)
// =====================================================================================================================

void case_add() {
    begin("SHOT: add (key 1, +4 s, halfway, the 1 s push, 2:00), pulse and shutter, undo entries");
    Sim s;
    fresh_shot(s);
    TabOut out = shot_tick(s, 16, press(BTN_A));
    CHECK(shot_get().count == 1 && shot_get().keys[0].t == 0.0f && shot_current() == 0, "A on an empty shot isn't key 1");
    CHECK(out.hold_mask == (bit(BTN_A) | bit(BTN_X) | bit(BTN_R3)), "on a key the holds are A, X and R3");
    CHECK(stub::pulse_count() == 1 && stub::sound_count(FH2_SOUND_SHUTTER) == 1, "no pulse and shutter on add");
    CHECK(cam_at_key(shot_get().keys[0], s.car), "the camera isn't on the key it just added");
    CHECK(!shot_moved(), "MOVED straight after adding");
    UndoEntry e{};
    CHECK(undo_depth() == 1, "no undo entry for the add");
    shot_tick(s, 16, tap(BTN_A));
    shot_tick(s, 16, tap(BTN_A));
    CHECK(shot_get().count == 3 && std::fabs(shot_get().keys[1].t - 4) < 1e-6 && std::fabs(shot_get().keys[2].t - 8) < 1e-6,
          "new last keys aren't 4 s apart");
    CHECK(shot_current() == 2, "the current key isn't the new one");
    shot_tick(s, 16, press(BTN_LEFT));
    settle(s);
    shot_tick(s, 16, press(BTN_LEFT));
    settle(s);
    CHECK(shot_current() == 0, "left twice didn't reach key 1");
    shot_tick(s, 16, tap(BTN_A));
    CHECK(shot_get().count == 4 && std::fabs(shot_get().keys[1].t - 2) < 1e-6 && shot_current() == 1,
          "between 0 and 4 s the key goes at 2 s (got %.3f)", shot_get().keys[1].t);
    CHECK(undo_pop(e) && e.what == UNDO_KEY_ADDED && e.a == 2 && e.shot.count == 3, "the add's undo entry is wrong");
    // The 1 s push.
    shot_load(shot_of({follow_key(0, 0, 6, 0, 0, 0, 35), follow_key(0.5f, 30, 6, 0, 0, 0, 35),
                       follow_key(4, 90, 6, 0, 0, 0, 35)}));
    shot_enter(s.frame(16));
    settle(s);
    shot_tick(s, 16, press(BTN_LEFT));
    settle(s);
    shot_tick(s, 16, press(BTN_LEFT));
    settle(s);
    CHECK(shot_current() == 0, "not on key 1");
    shot_tick(s, 16, tap(BTN_A));
    const Shot& p = shot_get();
    CHECK(p.count == 4 && std::fabs(p.keys[1].t - 1.25) < 1e-6 && std::fabs(p.keys[2].t - 2.5) < 1e-6 &&
              std::fabs(p.keys[3].t - 6.0) < 1e-6,
          "the push: expected 0, 1.25, 2.5, 6; got %.3f, %.3f, %.3f, %.3f", p.keys[0].t, p.keys[1].t, p.keys[2].t,
          p.keys[3].t);
    // 2:00.
    shot_load(shot_of({follow_key(0, 0, 6, 0, 0, 0, 35), follow_key(118, 90, 6, 0, 0, 0, 35)}));
    shot_tick(s, 16, tap(BTN_A));
    CHECK(shot_get().count == 3 && std::fabs(shot_get().keys[2].t - 120) < 1e-6, "after 1:58 the key goes at 2:00");
    const int err0 = stub::sound_count(FH2_SOUND_ERROR);
    shot_tick(s, 16, tap(BTN_A));
    CHECK(shot_get().count == 3 && stub::sound_count(FH2_SOUND_ERROR) == err0 + 1, "a key after 2:00 wasn't refused");
    CHECK(stub::tip_count(TIP_LENGTH_LIMIT) == 1, "a key after 2:00 was refused with the sound alone");
    // A push that would pass 2:00 is refused too.
    shot_load(shot_of({follow_key(0, 0, 6, 0, 0, 0, 35), follow_key(0.5f, 30, 6, 0, 0, 0, 35),
                       follow_key(119, 90, 6, 0, 0, 0, 35)}));
    shot_enter(s.frame(16));
    settle(s);
    shot_tick(s, 16, press(BTN_LEFT));
    settle(s);
    shot_tick(s, 16, press(BTN_LEFT));
    settle(s);
    shot_tick(s, 16, tap(BTN_A));
    CHECK(shot_get().count == 3 && stub::sound_count(FH2_SOUND_ERROR) == err0 + 2, "a push past 2:00 wasn't refused");
    CHECK(stub::tip_count(TIP_LENGTH_LIMIT) == 2, "a push past 2:00 was refused with the sound alone");
    // A key added halfway through a glide is where the camera was, and the camera stays on it.
    shot_load(shot_of({follow_key(0, 0, 6, 0.5f, 0, 0, 35), follow_key(4, 120, 9, 2.0f, 0, 0, 70)}));
    shot_enter(s.frame(16));
    shot_idle(s, 10);
    CHECK(cam().gliding, "not gliding to key 2");
    shot_tick(s, 16, tap(BTN_A));
    CHECK(shot_get().count == 3 && shot_current() == 2 && !cam().gliding, "an add mid-glide didn't stop the glide");
    shot_idle(s, 5);
    CHECK(!shot_moved() && cam_at_key(shot_get().keys[2], s.car), "after an add mid-glide the camera left the new key");
    end();
}

void case_key_limit() {
    begin("SHOT: the 16-key limit, with TIP_KEY_LIMIT and the ERROR sound");
    Sim s;
    fresh_shot(s);
    Shot full{};
    for (int i = 0; i < 16; ++i) full.keys[full.count++] = follow_key(i * 3.0f, i * 10.0f, 6, 0.5f, 0, 0, 35);
    shot_load(full);
    const int depth = undo_depth();
    shot_tick(s, 16, tap(BTN_A));
    CHECK(shot_get().count == 16, "a 17th key went in");
    CHECK(stub::tip_count(TIP_KEY_LIMIT) == 1 && stub::sound_count(FH2_SOUND_ERROR) == 1, "no TIP_KEY_LIMIT and ERROR");
    CHECK(undo_depth() == depth && stub::pulse_count() == 0, "a refused add pushed undo or blinked");
    // The decided text (ui.cpp's, SPEC 11.3) fits the tip card's 48.
    const char* text = "A shot holds up to 16 keys";
    CHECK(u16_len(text) <= 48, "the refusal text is %d long", u16_len(text));
    // Adding one after deleting one works again.
    shot_tick(s, 16, held(BTN_X));
    CHECK(shot_get().count == 15, "delete at 16 keys failed");
    shot_tick(s, 16, tap(BTN_A));
    CHECK(shot_get().count == 16, "add after the delete failed");
    end();
}

void case_replace_delete() {
    begin("SHOT: replace (A held) and delete (X held; key 1 shifts the times), tips and undo");
    Sim s;
    fresh_shot(s);
    shot_load(shot_of({follow_key(0, 0, 6, 0.5f, 0, 0, 35), follow_key(3, 60, 6, 0.5f, 0, 0, 35),
                       follow_key(7, 120, 8, 1.0f, 0, 0, 50)}));
    shot_enter(s.frame(16));
    settle(s);
    shot_tick(s, 16, press(BTN_LEFT));
    settle(s);
    CHECK(shot_current() == 1 && cam_at_key(shot_get().keys[1], s.car), "not on key 2");
    // Fly off it, then hold A.
    InputFrame fly = no_input();
    fly.s.lx       = 1.0;
    for (int i = 0; i < 30; ++i) shot_tick(s, 16.667, fly);
    shot_idle(s, 30);
    CHECK(shot_moved(), "flying off key 2 isn't MOVED");
    const Pose here = cam().pose;
    shot_tick(s, 16, held(BTN_A));
    CHECK(shot_get().count == 3 && std::fabs(shot_get().keys[1].t - 3) < 1e-6, "replace changed the count or the time");
    CHECK(pose_near(key_pose(shot_get().keys[1], s.car), here, 1e-4, 1e-3), "the replaced key isn't the camera");
    CHECK(stub::tip_count(TIP_REPLACED) == 1 && stub::tip_last_a(TIP_REPLACED) == 2, "no TIP_REPLACED for key 2");
    CHECK(stub::pulse_count() == 1 && stub::sound_count(FH2_SOUND_SHUTTER) == 1, "no pulse and shutter on replace");
    shot_idle(s, 2);
    CHECK(!shot_moved(), "MOVED after replacing");
    UndoEntry e{};
    CHECK(undo_pop(e) && e.what == UNDO_KEY_REPLACED && e.a == 2, "the replace's undo entry is wrong");
    CHECK(std::fabs(e.shot.keys[1].azimuth - 60) < 1e-4, "the undo entry doesn't hold the old key 2");
    // Delete key 1: the rest move up to start at 0:00.
    shot_tick(s, 16, press(BTN_LEFT)); // MOVED? no: on key 2, so left goes to key 1
    settle(s);
    CHECK(shot_current() == 0, "not on key 1");
    shot_tick(s, 16, held(BTN_X));
    CHECK(shot_get().count == 2 && shot_get().keys[0].t == 0.0f && std::fabs(shot_get().keys[1].t - 4) < 1e-6,
          "deleting key 1 should leave 0 and 4 s, got %.3f and %.3f", shot_get().keys[0].t, shot_get().keys[1].t);
    CHECK(shot_current() == 0, "after deleting key 1 the current key should be the next (now key 1)");
    CHECK(stub::tip_count(TIP_DELETED) == 1 && stub::tip_last_a(TIP_DELETED) == 1, "no TIP_DELETED for key 1");
    CHECK(undo_pop(e) && e.what == UNDO_KEY_DELETED && e.a == 1 && e.shot.count == 3, "the delete's undo entry is wrong");
    // Delete the last: the new last is current. Delete everything: none.
    shot_tick(s, 16, press(BTN_RIGHT));
    settle(s);
    shot_tick(s, 16, held(BTN_X));
    CHECK(shot_get().count == 1 && shot_current() == 0, "deleting the last key");
    const TabOut out = shot_tick(s, 16, held(BTN_X));
    CHECK(shot_get().count == 0 && shot_current() == -1, "deleting the only key");
    CHECK(out.hold_mask == bit(BTN_R3), "an empty shot's only hold is R3");
    end();
}

void case_moved_and_keys() {
    begin("SHOT: MOVED, TIP_STICKS once, left back to the key first, next/previous with ERROR at the ends");
    Sim s;
    fresh_shot(s);
    shot_load(shot_of({follow_key(0, 0, 6, 0.5f, 0, 0, 35), follow_key(4, 90, 6, 0.5f, 0, 0, 35),
                       follow_key(8, 180, 6, 0.5f, 0, 0, 35)}));
    shot_enter(s.frame(16));
    CHECK(cam().gliding && !shot_moved(), "entering SHOT doesn't glide to the current key");
    settle(s);
    CHECK(shot_current() == 2 && !shot_moved(), "on key 3 it reads MOVED");
    InputFrame fly = no_input();
    fly.s.rx       = 1.0;
    for (int i = 0; i < 20; ++i) shot_tick(s, 16.667, fly);
    shot_idle(s, 20);
    CHECK(shot_moved(), "turning off key 3 isn't MOVED");
    CHECK(stub::tip_count(TIP_STICKS) == 1 && stub::tip_last_a(TIP_STICKS) == 3, "no TIP_STICKS for key 3");
    shot_tick(s, 16, press(BTN_LEFT));
    CHECK(shot_current() == 2 && cam().gliding, "MOVED and left should glide back to key 3 first");
    settle(s);
    CHECK(!shot_moved() && cam_at_key(shot_get().keys[2], s.car), "not back on key 3");
    for (int i = 0; i < 20; ++i) shot_tick(s, 16.667, fly);
    shot_idle(s, 20);
    CHECK(stub::tip_count(TIP_STICKS) == 1, "TIP_STICKS came twice");
    shot_tick(s, 16, press(BTN_LEFT));
    settle(s);
    shot_tick(s, 16, press(BTN_LEFT));
    settle(s);
    CHECK(shot_current() == 1, "left from key 3 isn't key 2");
    shot_tick(s, 16, press(BTN_LEFT));
    settle(s);
    const int err = stub::sound_count(FH2_SOUND_ERROR);
    shot_tick(s, 16, press(BTN_LEFT));
    CHECK(shot_current() == 0 && stub::sound_count(FH2_SOUND_ERROR) == err + 1, "left at key 1 didn't sound ERROR");
    shot_tick(s, 16, press(BTN_RIGHT));
    settle(s);
    shot_tick(s, 16, press(BTN_RIGHT));
    settle(s);
    CHECK(shot_current() == 2, "right twice from key 1 isn't key 3");
    shot_tick(s, 16, press(BTN_RIGHT));
    CHECK(shot_current() == 2 && stub::sound_count(FH2_SOUND_ERROR) == err + 2, "right at the last key didn't sound ERROR");
    // A glide to a key takes its zoom and Follow setting.
    shot_load(shot_of({free_key(0, 3, 1, -5, 20, -3, 70), follow_key(4, 90, 6, 0.5f, 0, 0, 24)}));
    shot_enter(s.frame(16));
    settle(s);
    CHECK(cam().follow && std::fabs(cam().mm - 24) < 1e-6, "on a Follow key at 24 mm: follow %d, %.2f mm", cam().follow,
          cam().mm);
    shot_tick(s, 16, press(BTN_LEFT));
    settle(s);
    CHECK(!cam().follow && std::fabs(cam().mm - 70) < 1e-6, "on a free key at 70 mm: follow %d, %.2f mm", cam().follow,
          cam().mm);
    end();
}

void case_play_refusals() {
    begin("SHOT: Y with no keys (ERROR) and one key (TIP_ONE_MORE_KEY and ERROR); SCENE's play hears play_done");
    Sim s;
    fresh_shot(s);
    TabOut out = shot_tick(s, 16, press(BTN_Y));
    CHECK(shot_play_state() == PLAY_NONE && stub::sound_count(FH2_SOUND_ERROR) == 1 &&
              stub::tip_count(TIP_ONE_MORE_KEY) == 0,
          "Y on an empty shot");
    CHECK(out.hold_mask == bit(BTN_R3) && !out.busy, "an empty shot's TabOut");
    shot_tick(s, 16, press(BTN_A));
    shot_tick(s, 16, press(BTN_Y));
    CHECK(shot_play_state() == PLAY_NONE && stub::sound_count(FH2_SOUND_ERROR) == 2 &&
              stub::tip_count(TIP_ONE_MORE_KEY) == 1,
          "Y on one key");
    const int err1 = stub::sound_count(FH2_SOUND_ERROR);
    shot_play(s.frame(16));
    CHECK(stub::tip_count(TIP_PLAY_REFUSED) == 1 && stub::tip_last_a(TIP_PLAY_REFUSED) == 1 &&
              stub::sound_count(FH2_SOUND_ERROR) == err1 + 1,
          "SCENE's Y on one key: no refusal that always shows (with its count), or no ERROR");
    out = shot_tick(s, 16, no_input());
    CHECK(out.play_done, "a refused shot_play (SCENE's Y) didn't report play_done");
    out = shot_tick(s, 16, press(BTN_B));
    CHECK(out.leave, "B at the top of SHOT doesn't leave");
    // A refusal nobody heard (the session keeps SCENE when shot_play refuses), then an undo on SCENE brings back a
    // two-key shot and SCENE's Y plays it: the old refusal must not end that playback at once.
    shot_play(s.frame(16));
    Shot two{};
    two.count   = 2;
    two.keys[0] = follow_key(0, 0, 6, 1, 0, 0, 35);
    two.keys[1] = follow_key(4, 90, 6, 1, 0, 0, 35);
    shot_restore(two);
    shot_play(s.frame(16));
    out = shot_tick(s, 16, no_input());
    CHECK(shot_play_state() == PLAY_PLAYING && !out.play_done, "an old refusal ended the playback at once");
    shot_stop();
    end();
}

void case_undo() {
    begin("undo: 25 pushes keep 20, newest first, shot and scene entries interleaved, nothing past empty");
    undo_clear();
    for (int i = 0; i < 25; ++i) {
        if (i % 2 == 0) {
            Shot sh{};
            sh.count = 1;
            sh.keys[0] = follow_key(0, static_cast<float>(i), 6, 0, 0, 0, 35);
            shot_load(sh);
            undo_push_shot(UNDO_KEY_ADDED, i);
        } else {
            SceneValues v{};
            v.look = i;
            undo_push_scene(v, UNDO_LOOK);
        }
    }
    CHECK(undo_depth() == 20, "depth %d after 25 pushes", undo_depth());
    for (int i = 24; i >= 5; --i) {
        UndoEntry e{};
        CHECK(undo_pop(e), "pop %d failed", i);
        if (i % 2 == 0)
            CHECK(e.kind == UNDO_SHOT && e.a == i && std::fabs(e.shot.keys[0].azimuth - i) < 1e-6, "entry %d isn't the shot",
                  i);
        else
            CHECK(e.kind == UNDO_SCENE && e.what == UNDO_LOOK && e.scene.look == i, "entry %d isn't the scene", i);
    }
    UndoEntry e{};
    CHECK(!undo_pop(e) && undo_depth() == 0, "a pop past empty");
    CHECK(!undo_pop(e), "a second pop past empty");
    undo_push_scene(SceneValues{}, UNDO_TRAFFIC);
    CHECK(undo_depth() == 1 && undo_pop(e) && e.what == UNDO_TRAFFIC, "the ring doesn't work after emptying");
    // Undo an add with shot_restore: the camera stays, so it reads MOVED on the new last key.
    Sim s;
    fresh_shot(s);
    shot_tick(s, 16, press(BTN_A));
    InputFrame fly = no_input();
    fly.s.lx       = 1.0;
    for (int i = 0; i < 40; ++i) shot_tick(s, 16.667, fly);
    shot_idle(s, 30);
    shot_tick(s, 16, tap(BTN_A));
    CHECK(shot_get().count == 2 && shot_current() == 1, "two keys");
    CHECK(undo_pop(e) && e.what == UNDO_KEY_ADDED && e.a == 2, "the second add's entry");
    InputFrame look = no_input();
    look.s.rx       = 1.0;
    for (int i = 0; i < 20; ++i) shot_tick(s, 16.667, look);
    shot_idle(s, 20);
    shot_restore(e.shot);
    shot_idle(s, 1);
    CHECK(shot_get().count == 1 && shot_current() == 0 && shot_moved(), "undo of key 2 added: 1 key, current 1, MOVED");
    end();
}

// =====================================================================================================================
// The recipes (SPEC 7.6)
// =====================================================================================================================

// 1.0: redo. The session (main.cpp) pushes the state an undo replaced onto the redo stack, and a redo pushes the
// state it replaces back onto the undo ring; the stacks themselves are shot.cpp's.
void case_redo() {
    begin("redo: the stack beside the undo ring, a new change clears it, 20 deep, undo_clear empties both");
    Sim s;
    fresh_shot(s);
    shot_tick(s, 16, press(BTN_A));
    shot_tick(s, 16, tap(BTN_A));
    CHECK(shot_get().count == 2 && undo_depth() == 2 && redo_depth() == 0, "two adds: 2 undo entries, no redo");
    UndoEntry e{};
    CHECK(undo_pop(e) && e.what == UNDO_KEY_ADDED && e.shot.count == 1, "the second add's undo entry");
    UndoEntry r = e;
    r.shot      = shot_get();
    redo_push(r);
    shot_restore(e.shot);
    CHECK(shot_get().count == 1 && undo_depth() == 1 && redo_depth() == 1, "undo: 1 key, 1 undo entry, 1 redo entry");
    UndoEntry back{};
    CHECK(redo_pop(back) && back.what == UNDO_KEY_ADDED && back.shot.count == 2, "the redo entry doesn't hold 2 keys");
    UndoEntry u = back;
    u.shot      = shot_get();
    undo_push_entry(u);
    shot_restore(back.shot);
    CHECK(shot_get().count == 2 && undo_depth() == 2 && redo_depth() == 0, "redo: key 2 and its undo entry back");
    CHECK(undo_pop(e), "a second undo");
    r      = e;
    r.shot = shot_get();
    redo_push(r);
    shot_restore(e.shot);
    CHECK(redo_depth() == 1, "the second undo left no redo entry");
    shot_tick(s, 16, tap(BTN_A));
    CHECK(shot_get().count == 2 && redo_depth() == 0, "a new change didn't clear the redo stack");
    for (int i = 0; i < kUndoSteps + 3; ++i) {
        r.a = i;
        redo_push(r);
    }
    CHECK(redo_depth() == kUndoSteps, "the redo stack isn't capped at %d (%d)", kUndoSteps, redo_depth());
    CHECK(redo_pop(back) && back.a == kUndoSteps + 2, "the newest redo entry isn't on top");
    undo_clear();
    CHECK(redo_depth() == 0 && undo_depth() == 0, "undo_clear left an entry");
    end();
}

// 1.0: roll. The angle of a pose's up against the level pose with the same look (the test's own copy of camera.cpp's
// roll_of: positive, the picture's top to the right).
double pose_roll(const Pose& p) {
    const Pose l   = look_at(p.eye, p.eye + p.fwd, p.fov);
    const V3 right = norm(cross(l.up, l.fwd));
    return deg(std::atan2(dot(p.up, right), dot(p.up, l.up)));
}

void case_roll() {
    begin("roll: kept in a key, played between keys with no overshoot, MOVED when it differs, level by default");
    Sim s;
    fresh_shot(s);
    CHECK(std::fabs(pose_roll(cam().pose)) < 1e-6 && cam().roll == 0.0, "the camera doesn't start level");
    cam_set_roll(10.0);
    shot_idle(s, 2);
    CHECK(std::fabs(pose_roll(cam().pose) - 10.0) < 1e-3, "cam_set_roll(10) shows %.3f", pose_roll(cam().pose));
    shot_tick(s, 16, press(BTN_A));
    CHECK(shot_get().count == 1 && std::fabs(shot_get().keys[0].roll - 10.0f) < 1e-3, "key 1 doesn't keep roll 10");
    cam_roll_by(-30.0);
    shot_idle(s, 2);
    CHECK(std::fabs(cam().roll + 20.0) < 1e-9, "roll by -30 from 10 isn't -20 (%.3f)", cam().roll);
    CHECK(shot_moved(), "a different roll isn't MOVED");
    shot_tick(s, 16, tap(BTN_A));
    CHECK(shot_get().count == 2 && std::fabs(shot_get().keys[1].roll + 20.0f) < 1e-3, "key 2 doesn't keep roll -20");
    // The evaluator: the ends are the keys' rolls, and between them it stays between them (no overshoot).
    const Shot sh = shot_get();
    CHECK(std::fabs(pose_roll(shot_eval(sh, s.car, 0.0)) - 10.0) < 1e-3, "t = 0 isn't key 1's roll");
    CHECK(std::fabs(pose_roll(shot_eval(sh, s.car, sh.keys[1].t)) + 20.0) < 1e-3, "the end isn't key 2's roll");
    double last = 10.0;
    bool between = true, monotone = true;
    for (int i = 1; i < 100; ++i) {
        const double r = pose_roll(shot_eval(sh, s.car, sh.keys[1].t * i / 100.0));
        between        = between && r <= 10.0 + 1e-6 && r >= -20.0 - 1e-6;
        monotone       = monotone && r <= last + 1e-6;
        last           = r;
    }
    CHECK(between && monotone, "the roll between the keys overshoots or turns back");
    // Limits, and back to the car levels it.
    cam_set_roll(200.0);
    CHECK(cam().roll == 90.0, "roll isn't held within 90 (%.1f)", cam().roll);
    cam_back_to_car(s.car);
    shot_idle(s, 2);
    CHECK(cam().roll == 0.0 && std::fabs(pose_roll(cam().pose)) < 1e-6, "back to the car isn't level");
    end();
}

void case_recipe_table() {
    begin("recipes: 6 stills and 6 moves, their keys, times, names and line 2 within limits");
    const int counts[2][6] = {{1, 1, 1, 1, 1, 1}, {3, 2, 2, 2, 2, 2}};
    const float lengths[6] = {8, 6, 8, 6, 8, 6};
    const char* names[2][6] = {{"HERO", "REAR QUARTER", "PROFILE", "HEAD ON", "OVERHEAD", "LOW REAR"},
                               {"ORBIT", "PUSH IN", "PULL BACK", "CRANE UP", "SLIDE BY", "REVEAL"}};
    for (int g = 0; g < GROUP_COUNT; ++g)
        for (int i = 0; i < kRecipesPerGroup; ++i) {
            const Recipe& r = recipe(g, i);
            CHECK(r.group == g && r.key_count == counts[g][i], "%s: group %d, %d keys", r.name, r.group, r.key_count);
            CHECK(std::strcmp(r.name, names[g][i]) == 0, "recipe %d/%d is %s, expected %s", g, i, r.name, names[g][i]);
            CHECK(u16_len(r.name) <= 40 && u16_len(r.line2) <= 64, "%s: name %d, line 2 %d long", r.name,
                  u16_len(r.name), u16_len(r.line2));
            for (const char* c = r.name; *c; ++c) CHECK(!(*c >= 'a' && *c <= 'z'), "%s isn't in capitals", r.name);
            CHECK(r.keys[0].t == 0.0f, "%s doesn't start at 0", r.name);
            for (int k = 1; k < r.key_count; ++k) CHECK(r.keys[k].t > r.keys[k - 1].t, "%s's times", r.name);
            if (g == GROUP_MOVES)
                CHECK(r.keys[r.key_count - 1].t == lengths[i], "%s is %.1f s long", r.name, r.keys[r.key_count - 1].t);
            for (int k = 0; k < r.key_count; ++k) {
                // Both forms of every key are the same camera.
                Key other = r.keys[k];
                other.kind = other.kind == KEY_FOLLOW ? KEY_FREE : KEY_FOLLOW;
                CHECK(pose_near(key_pose(r.keys[k], kCarA), key_pose(other, kCarA), 1e-4, 1e-3),
                      "%s key %d: its two forms differ", r.name, k + 1);
                CHECK(r.keys[k].mm >= 14 && r.keys[k].mm <= 200, "%s key %d's focal length", r.name, k + 1);
            }
        }
    CHECK(recipe(GROUP_MOVES, 4).keys[0].kind == KEY_FREE, "SLIDE BY isn't free keys");
    CHECK(std::strcmp(recipe(GROUP_STILLS, 0).line2, "Front corner, low \xC2\xB7 a still") == 0, "HERO's line 2");
    CHECK(std::strcmp(recipe(GROUP_MOVES, 0).line2, "Half circle, clockwise \xC2\xB7 8 s \xC2\xB7 makes 3 keys") == 0,
          "ORBIT's line 2");
    end();
}

void case_recipe_poses() {
    begin("recipes: every pose finite; ORBIT on a 6.5 m circle, clockwise; stills 2.5 m out and above T - 1 m");
    const CarPose cars[3] = {kCarA, kCarB, make_car(V3{12.0, -3.0, 4.0}, 179.0)};
    for (const CarPose& car : cars) {
        const V3 T = target_point(car);
        for (int g = 0; g < GROUP_COUNT; ++g)
            for (int i = 0; i < kRecipesPerGroup; ++i) {
                const Recipe& r = recipe(g, i);
                Shot s{};
                recipe_keys(r, RecipeAdjust{0, 1, 0, 0, 0}, s);
                const double L = shot_length(s);
                double prev_az = -1e9;
                for (int ms = 0; ms <= static_cast<int>(L * 1000); ms += 10) {
                    const Pose p = shot_eval(s, car, ms / 1000.0);
                    CHECK(finite3(p.eye) && finite3(p.fwd) && finite3(p.up) && std::isfinite(p.fov),
                          "%s at %.2f s isn't finite", r.name, ms / 1000.0);
                    CHECK(std::fabs(len(p.fwd) - 1) < 1e-9 && std::fabs(dot(p.fwd, p.up)) < 1e-9 && p.up.y > 0,
                          "%s at %.2f s isn't a level camera", r.name, ms / 1000.0);
                    if (g == GROUP_MOVES && i == 0) {
                        const V3 e      = car_local(car, p.eye);
                        const double rh = std::hypot(e.x, e.z);
                        CHECK(std::fabs(rh - 6.5) <= 0.01, "ORBIT at %.2f s is %.4f m from the car", ms / 1000.0, rh);
                        const double az = prev_az < -1e8 ? deg(std::atan2(e.x, e.z))
                                                         : unwrap_near(deg(std::atan2(e.x, e.z)), prev_az);
                        if (prev_az > -1e8) CHECK(az >= prev_az - 1e-6, "ORBIT turns back at %.2f s", ms / 1000.0);
                        prev_az = az;
                    }
                }
                if (g == GROUP_MOVES && i == 0)
                    CHECK(std::fabs(prev_az - 180.0) < 0.01, "ORBIT ends at %.3f degrees, not behind the car", prev_az);
                if (g == GROUP_STILLS) {
                    const Pose p = shot_eval(s, car, 0);
                    CHECK(len(p.eye - T) >= 2.5 && p.eye.y > T.y - 1.0, "%s's eye is %.2f m from T, %.2f m above it",
                          r.name, len(p.eye - T), p.eye.y - T.y);
                    // A still looks at the car: T within 10 degrees of the look (the frame angles are small).
                    CHECK(angle_deg(p.fwd, T - p.eye) < 10.0, "%s doesn't look at the car", r.name);
                }
            }
    }
    // HERO's numbers: az 35 (the right front corner), 5.5 m, 0.15 m under T, 28 mm.
    const Pose hero = key_pose(recipe(GROUP_STILLS, 0).keys[0], kCarA);
    const V3 e      = car_local(kCarA, hero.eye);
    CHECK(e.x > 0 && e.z > 0 && std::fabs(std::hypot(e.x, e.z) - 5.5) < 1e-4 && std::fabs(e.y - 0.45) < 1e-4,
          "HERO isn't at the front right corner, 5.5 m out, 0.45 m above the car's position");
    CHECK(std::fabs(mm_from_fov(hero.fov) - 28) < 1e-4, "HERO isn't 28 mm");
    // REVEAL starts looking 60 degrees right of the car.
    const Pose rev = key_pose(recipe(GROUP_MOVES, 5).keys[0], kCarA);
    const V3 to_t  = norm(target_point(kCarA) - rev.eye);
    const double turn = deg(std::atan2(dot(cross(to_t, rev.fwd), kUp), dot(to_t, rev.fwd)));
    CHECK(std::fabs(std::fabs(turn) - 60) < 0.5 && turn > 0, "REVEAL starts %.1f degrees from the car", turn);
    end();
}

void case_recipe_adjust() {
    begin("recipes: the sticks' adjustments (azimuth wraps the recipe, radius scales, height adds, frame angles)");
    const Recipe& orbit = recipe(GROUP_MOVES, 0);
    Shot s{};
    recipe_keys(orbit, RecipeAdjust{30, 2.0, 1.5, 10, -5}, s);
    CHECK(s.count == 3, "ORBIT makes 3 keys");
    for (int k = 0; k < 3; ++k) {
        CHECK(std::fabs(s.keys[k].azimuth - (orbit.keys[k].azimuth + 30)) < 1e-4, "key %d's azimuth", k + 1);
        CHECK(std::fabs(s.keys[k].radius - 13.0) < 1e-4, "key %d's radius", k + 1);
        CHECK(std::fabs(s.keys[k].height - 2.1) < 1e-4, "key %d's height", k + 1);
        CHECK(std::fabs(s.keys[k].frame_yaw - 10) < 1e-4 && std::fabs(s.keys[k].frame_pitch + 5) < 1e-4,
              "key %d's frame angles", k + 1);
    }
    // A free key turns round the vertical through T, scales and rises.
    const Recipe& slide = recipe(GROUP_MOVES, 4);
    recipe_keys(slide, RecipeAdjust{90, 0.5, 1.0, 0, 0}, s);
    // (3.8, 0.9, 4.5) turned 90 degrees clockwise is (4.5, 0.9, -3.8); halved and raised 1 m: (2.25, 1.9, -1.9).
    CHECK(std::fabs(s.keys[0].ex - 2.25) < 1e-4 && std::fabs(s.keys[0].ey - 1.9) < 1e-4 &&
              std::fabs(s.keys[0].ez + 1.9) < 1e-4 && std::fabs(s.keys[0].yaw - 0) < 1e-4,
          "SLIDE BY's key 1 adjusted is (%.3f, %.3f, %.3f) yaw %.2f", s.keys[0].ex, s.keys[0].ey, s.keys[0].ez,
          s.keys[0].yaw);
    end();
}

void case_recipes_frame() {
    begin("RECIPES: HERO eased in, d-pad wraps and switches group, moves loop with a cut, Y pauses, A keeps");
    Sim s;
    open_camera(s, 20.0);
    shot_load(Shot{});
    undo_clear();
    Frame f = s.frame(16.667);
    recipes_open(f);
    cam_frame_end(f);
    CHECK(recipes_group() == GROUP_STILLS && recipes_index() == 0 && cam().gliding && cam().follow,
          "opening isn't HERO, gliding, with Follow car");
    int ticks = 1;
    while (cam().gliding && ticks < 200) {
        recipes_tick(s, 16.667, no_input());
        ++ticks;
    }
    CHECK(ticks >= 47 && ticks <= 50, "the open ease took %d ticks of 60 fps, not 0.8 s", ticks);
    recipes_tick(s, 16.667, no_input());
    CHECK(pose_near(cam().pose, key_pose(recipe(GROUP_STILLS, 0).keys[0], s.car), 1e-6, 1e-4), "not on HERO");
    CHECK(!recipes_playing() && recipes_length() == 0, "a still plays");
    recipes_tick(s, 16.667, press(BTN_Y));
    CHECK(stub::tip_count(TIP_STILLS) == 1, "Y on a still didn't post TIP_STILLS");
    recipes_tick(s, 16.667, press(BTN_RIGHT));
    CHECK(recipes_index() == 1 && cam().gliding && stub::tour_count(TOUR_RECIPE_CHANGED) == 1, "right isn't REAR QUARTER");
    recipes_tick(s, 16.667, press(BTN_LEFT));
    recipes_tick(s, 16.667, press(BTN_LEFT));
    CHECK(recipes_index() == 5, "left twice from REAR QUARTER should wrap to LOW REAR, it's %d", recipes_index());
    recipes_tick(s, 16.667, press(BTN_DOWN));
    CHECK(recipes_group() == GROUP_MOVES && recipes_index() == 0 && stub::tour_count(TOUR_MOVES) == 1,
          "down isn't Moves 1");
    CHECK(cam().cut && !cam().gliding && recipes_playing(), "a move doesn't start with a cut and play");
    CHECK(std::fabs(recipes_length() - 8) < 1e-9, "ORBIT isn't 8 s");
    // Play through: the loop holds 0.5 s then cuts to the start (on the clock: within a frame of 8.5 s).
    const uint64_t t_move = s.now;
    int cuts = 0;
    for (int i = 0; i < 60 * 9; ++i) {
        recipes_tick(s, 16.667, no_input());
        if (cam().cut) {
            ++cuts;
            const double el = static_cast<double>(s.now - t_move) / 1000.0;
            CHECK(el >= 8.5 && el < 8.5 + 0.018, "the loop cut at %.3f s, not 8.5", el);
            CHECK(recipes_t() < 0.018, "after the cut the move is at %.3f s", recipes_t());
        }
    }
    CHECK(cuts == 1, "%d cuts in 9 s of ORBIT", cuts);
    recipes_tick(s, 16.667, press(BTN_Y));
    const double tp = recipes_t();
    for (int i = 0; i < 60; ++i) recipes_tick(s, 16.667, no_input());
    CHECK(!recipes_playing() && std::fabs(recipes_t() - tp) < 1e-9, "Y didn't pause the move");
    recipes_tick(s, 16.667, press(BTN_Y));
    for (int i = 0; i < 30; ++i) recipes_tick(s, 16.667, no_input());
    CHECK(recipes_playing() && recipes_t() > tp + 0.4, "Y didn't carry on");
    // Shape it: LS right for 1 s at Normal speed (Snappy feel) turns the whole recipe about 60 degrees.
    InputFrame ls = no_input();
    ls.s.lx       = 1.0;
    for (int i = 0; i < 60; ++i) recipes_tick(s, 16.667, ls);
    CHECK(stub::tour_count(TOUR_STICKS) == 1, "half a second of LS didn't finish the tour's step 2");
    for (int i = 0; i < 20; ++i) recipes_tick(s, 16.667, no_input());
    const int depth = undo_depth();
    const TabOut out = recipes_tick(s, 16.667, press(BTN_A));
    CHECK(out.to_shot && shot_get().count == 3 && shot_current() == 2, "A didn't keep ORBIT as a 3-key shot");
    CHECK(stub::tip_count(TIP_KEPT) == 1 && stub::tip_last_a(TIP_KEPT) == 3 && stub::tour_count(TOUR_KEPT) == 1,
          "no TIP_KEPT (3 keys) and TOUR_KEPT");
    CHECK(stub::pulse_count() == 1 && stub::sound_count(FH2_SOUND_SHUTTER) == 1, "no pulse and shutter on keep");
    CHECK(undo_depth() == depth + 1, "no UNDO_RECIPE_KEPT entry");
    const double turned = shot_get().keys[0].azimuth;
    CHECK(turned > 55 && turned < 61, "LS right for 1 s turned the recipe %.2f degrees, expected about 60", turned);
    UndoEntry e{};
    CHECK(undo_pop(e) && e.what == UNDO_RECIPE_KEPT && e.shot.count == 0, "the keep's undo entry");
    // Up goes back to the still it was on; B leaves; nothing holds.
    const TabOut up = recipes_tick(s, 16.667, press(BTN_UP));
    CHECK(recipes_group() == GROUP_STILLS && recipes_index() == 5, "up didn't go back to LOW REAR");
    CHECK(up.hold_mask == 0 && !up.busy, "RECIPES has holds or is busy");
    const TabOut b = recipes_tick(s, 16.667, press(BTN_B));
    CHECK(b.leave, "B on RECIPES doesn't leave");
    // Entering again: the recipe from its start, a 0.4 s glide.
    recipes_enter(s.frame(16.667));
    CHECK(cam().gliding, "entering RECIPES doesn't glide");
    end();
}

// =====================================================================================================================
// The camera (SPEC 7.3, 7.4)
// =====================================================================================================================

void case_round_trips() {
    begin("keys: key_pose and cam_key round trips, Follow car and free");
    std::mt19937 rng(11);
    std::uniform_real_distribution<double> u(0.0, 1.0);
    auto rnd = [&](double a, double b) { return a + (b - a) * u(rng); };
    Sim s;
    open_camera(s);
    for (int n = 0; n < 500 && g_ok; ++n) {
        s.car = n & 1 ? kCarB : kCarA;
        // Follow: a key, the camera cut to it, the camera back as a key.
        const Key fk = follow_key(1.5f, static_cast<float>(rnd(-500, 500)), static_cast<float>(rnd(1.5, 80)),
                                  static_cast<float>(rnd(-1, 12)), static_cast<float>(rnd(-25, 25)),
                                  static_cast<float>(rnd(-20, 20)), static_cast<float>(rnd(14, 200)));
        cam_glide_key(fk, s.car, 0.0);
        cam_frame_end(s.frame(16));
        const Key fb = cam_key(s.car, 1.5f);
        CHECK(fb.kind == KEY_FOLLOW && fb.t == 1.5f, "follow: kind or time");
        const double fd[6] = {fb.azimuth - fk.azimuth, fb.radius - fk.radius, fb.height - fk.height,
                              fb.frame_yaw - fk.frame_yaw, fb.frame_pitch - fk.frame_pitch, fb.mm - fk.mm};
        for (int i = 0; i < 6; ++i) CHECK(std::fabs(fd[i]) <= 1e-6 * std::max(1.0, std::fabs(i == 0 ? fk.azimuth : 1.0) * 1.0) + 1e-5,
                                          "follow round trip: field %d off by %.3g", i, fd[i]);
        CHECK(pose_near(key_pose(fb, s.car), cam().pose, 1e-5, 1e-4), "follow: the key isn't what the camera shows");
        CHECK(cam_at_key(fk, s.car), "follow: cam_at_key is false on the key");
        // Free: the same.
        const Key ek = free_key(2.0f, static_cast<float>(rnd(-60, 60)), static_cast<float>(rnd(-1, 20)),
                                static_cast<float>(rnd(-60, 60)), static_cast<float>(rnd(-180, 180)),
                                static_cast<float>(rnd(-80, 80)), static_cast<float>(rnd(14, 200)));
        cam_glide_key(ek, s.car, 0.0);
        cam_frame_end(s.frame(16));
        CHECK(!cam().follow, "a free key left Follow car on");
        const Key eb = cam_key(s.car, 2.0f);
        CHECK(eb.kind == KEY_FREE, "free: kind");
        const double ed[6] = {eb.ex - ek.ex, eb.ey - ek.ey, eb.ez - ek.ez, wrap180(eb.yaw - ek.yaw), eb.pitch - ek.pitch,
                              eb.mm - ek.mm};
        for (int i = 0; i < 6; ++i) CHECK(std::fabs(ed[i]) <= 2e-5, "free round trip: field %d off by %.3g", i, ed[i]);
        CHECK(pose_near(key_pose(eb, s.car), cam().pose, 1e-5, 1e-4), "free: the key isn't what the camera shows");
        // Both forms of a key made from the camera are the same camera.
        Key other = eb;
        other.kind = KEY_FOLLOW;
        CHECK(pose_near(key_pose(other, s.car), key_pose(eb, s.car), 1e-4, 1e-3), "free: its follow form differs");
    }
    end();
}

void case_zoom() {
    begin("zoom: the stops in mm, from between stops, at the ends, presses adding up, the opening's rounding");
    Sim s;
    open_camera(s, 35.0);
    auto zoom_to = [&](int steps) {
        cam_zoom(steps, 0.15);
        for (int i = 0; i < 12; ++i) cam_frame_end(s.frame(16.667));
        return cam().mm;
    };
    CHECK(std::fabs(cam().mm - 35) < 1e-6, "opened at %.3f mm, not 35", cam().mm);
    CHECK(std::fabs(zoom_to(+1) - 50) < 1e-9, "35 + 1 stop isn't 50");
    CHECK(std::fabs(zoom_to(+1) - 70) < 1e-9, "50 + 1 stop isn't 70");
    CHECK(std::fabs(zoom_to(-3) - 28) < 1e-9, "70 - 3 stops isn't 28");
    CHECK(std::fabs(zoom_to(-5) - 14) < 1e-9, "28 - 5 stops should stop at 14");
    CHECK(std::fabs(zoom_to(-1) - 14) < 1e-9, "below 14");
    CHECK(std::fabs(zoom_to(+20) - 200) < 1e-9, "past 200");
    // Two presses before the first finishes: 35 -> 70.
    open_camera(s, 35.0);
    cam_zoom(+1, 0.15);
    cam_frame_end(s.frame(16.667));
    cam_zoom(+1, 0.15);
    for (int i = 0; i < 12; ++i) cam_frame_end(s.frame(16.667));
    CHECK(std::fabs(cam().mm - 70) < 1e-9, "two quick presses from 35 gave %.2f, not 70", cam().mm);
    // From between stops: 37.4 mm opens, rounds to 37, then +1 is 50 and -1 is 35.
    open_camera(s, 37.4);
    for (int i = 0; i < 12; ++i) cam_frame_end(s.frame(16.667));
    CHECK(std::fabs(cam().mm - 37) < 1e-9, "37.4 mm should round to 37, it's %.3f", cam().mm);
    CHECK(std::fabs(zoom_to(+1) - 50) < 1e-9, "37 + 1 stop isn't 50");
    open_camera(s, 37.4);
    for (int i = 0; i < 12; ++i) cam_frame_end(s.frame(16.667));
    CHECK(std::fabs(zoom_to(-1) - 35) < 1e-9, "37 - 1 stop isn't 35");
    // The opening's first frame is the game's own picture.
    const Pose game = look_at(car_point(s.car, V3{0, 2.0, -7.0}), target_point(s.car), fov_from_mm(37.4));
    cam_open(game, s.car);
    CHECK(pose_near(cam().pose, game, 1e-9, 1e-9), "cam_open's pose isn't the game's");
    // Changing zoom on a key reads MOVED.
    fresh_shot(s);
    shot_tick(s, 16, press(BTN_A));
    shot_tick(s, 16, press(BTN_UP));
    shot_idle(s, 15);
    CHECK(std::fabs(cam().mm - 50) < 1e-9 && shot_moved(), "zooming on a key isn't MOVED (%.1f mm)", cam().mm);
    end();
}

void case_follow_conversion() {
    begin("Follow car: on without a jump, the 0.3 s glide when the frame angles were beyond 25 degrees, off keeps");
    Sim s;
    open_camera(s);
    // A free camera looking at T from the side: frame angles about 0.
    cam_set_follow(false, s.car);
    const Pose a = look_at(car_point(s.car, V3{6, 1.5, 2}), target_point(s.car), fov_from_mm(50));
    cam_put(a);
    cam_frame_end(s.frame(16.667));
    cam_set_follow(true, s.car);
    cam_frame_end(s.frame(16.667));
    CHECK(cam().follow && !cam().gliding && pose_near(cam().pose, a, 1e-9, 1e-7), "Follow on moved the camera");
    cam_frame_end(s.frame(16.667));
    CHECK(pose_near(cam().pose, a, 1e-9, 1e-7), "Follow's rebuilt pose isn't the same camera");
    // Looking 40 degrees right of T: the clamp glides to 25 over 0.3 s, without a jump.
    cam_set_follow(false, s.car);
    const V3 e    = car_point(s.car, V3{6, 1.5, 2});
    const V3 to_t = norm(target_point(s.car) - e);
    const double c = std::cos(rad(40)), sn = std::sin(rad(40));
    const V3 turned = norm(V3{to_t.x * c + to_t.z * sn, to_t.y, to_t.z * c - to_t.x * sn}); // 40 degrees right
    const Pose b    = look_at(e, e + turned, fov_from_mm(50));
    cam_put(b);
    cam_frame_end(s.frame(16.667));
    cam_set_follow(true, s.car);
    cam_frame_end(s.frame(16.667));
    CHECK(cam().gliding, "no clamp glide");
    CHECK(angle_deg(cam().pose.fwd, b.fwd) < 0.1, "the first frame jumped %.3f degrees", angle_deg(cam().pose.fwd, b.fwd));
    for (int i = 0; i < 25; ++i) cam_frame_end(s.frame(16.667));
    CHECK(!cam().gliding && std::fabs(cam().frame_yaw - 25) < 1e-9, "after 0.3 s the frame yaw is %.3f, not 25",
          cam().frame_yaw);
    CHECK(len(cam().pose.eye - e) < 1e-6, "the clamp moved the eye");
    // Off keeps the pose.
    const Pose here = cam().pose;
    cam_set_follow(false, s.car);
    cam_frame_end(s.frame(16.667));
    CHECK(!cam().follow && pose_near(cam().pose, here, 1e-9, 1e-7), "Follow off moved the camera");
    // R3 on SHOT: tap toggles, hold goes back to the car.
    fresh_shot(s);
    const bool was = cam().follow;
    shot_tick(s, 16, tap(BTN_R3));
    CHECK(cam().follow != was, "R3 tap didn't toggle Follow car");
    shot_tick(s, 16, held(BTN_R3));
    CHECK(cam().follow && cam().cut && std::fabs(cam().radius - 6.5) < 1e-9 && std::fabs(cam().height - 1.0) < 1e-9 &&
              std::fabs(wrap180(cam().azimuth - 180)) < 1e-9 && std::fabs(cam().mm - 35) < 1e-9,
          "R3 held isn't back at the car (follow %d, cut %d, az %.1f, r %.2f, h %.2f, %.1f mm)", cam().follow, cam().cut,
          cam().azimuth, cam().radius, cam().height, cam().mm);
    CHECK(stub::tip_count(TIP_BACK_AT_CAR) == 1, "no TIP_BACK_AT_CAR");
    shot_idle(s, 1);
    CHECK(!cam().cut, "the cut lasted more than one frame");
    end();
}

void case_fly() {
    begin("flying: free speeds by L3 and zoom, keyboard Shift and Ctrl, RS turns, Follow car's rates");
    Sim s;
    open_camera(s, 35.0);
    cam_set_follow(false, s.car);
    InputFrame fwd = no_input();
    fwd.s.ly       = 1.0;
    // The sticks for `ticks`, then 30 ticks let go (the feel's ease-out), with `rest`'s keyboard modifiers.
    auto fly_for = [&](const InputFrame& in, int ticks, const InputFrame* rest = nullptr) {
        for (int i = 0; i < ticks; ++i) {
            const Frame f = s.frame(1000.0 / 60, &in);
            cam_fly(f);
            cam_frame_end(f);
        }
        for (int i = 0; i < 30; ++i) {
            const Frame f = s.frame(1000.0 / 60, rest);
            cam_fly(f);
            cam_frame_end(f);
        }
    };
    V3 p0 = cam().pose.eye;
    fly_for(fwd, 60);
    double d = len(cam().pose.eye - p0);
    CHECK(d > 4.97 && d < 5.03, "Normal at 35 mm went %.3f m in 1 s, expected 5", d);
    cam_cycle_speed(+1);
    CHECK(cam().speed == SPEED_FAST, "L3 from Normal isn't Fast");
    p0 = cam().pose.eye;
    fly_for(fwd, 60);
    d = len(cam().pose.eye - p0);
    CHECK(d > 14.9 && d < 15.1, "Fast went %.3f m in 1 s, expected 15", d);
    cam_cycle_speed(+1);
    CHECK(cam().speed == SPEED_SLOW, "L3 from Fast doesn't wrap to Slow");
    cam_cycle_speed(-1);
    CHECK(cam().speed == SPEED_SLOW, "- below Slow");
    cam_cycle_speed(+2);
    cam_cycle_speed(+2);
    cam_cycle_speed(+2);
    CHECK(cam().speed == SPEED_FAST, "= stepping up doesn't stop at Fast");
    cam_cycle_speed(-1);
    // At 70 mm: sqrt(35/70) of 5 m.
    cam_zoom(+2, 0.0);
    CHECK(std::fabs(cam().mm - 70) < 1e-9, "not at 70 mm");
    p0 = cam().pose.eye;
    fly_for(fwd, 60);
    d = len(cam().pose.eye - p0);
    CHECK(std::fabs(d - 5 * std::sqrt(0.5)) < 0.1, "Normal at 70 mm went %.3f m, expected %.3f", d, 5 * std::sqrt(0.5));
    cam_zoom(-2, 0.0);
    InputFrame shift = fwd;
    shift.fast       = true;
    InputFrame shift_rest = no_input();
    shift_rest.fast       = true; // Shift still held while the stick eases out
    p0               = cam().pose.eye;
    fly_for(shift, 60, &shift_rest);
    d = len(cam().pose.eye - p0);
    CHECK(d > 14.9 && d < 15.1, "Shift went %.3f m, expected 15", d);
    InputFrame ctrl = fwd;
    ctrl.precise    = true;
    InputFrame ctrl_rest = no_input();
    ctrl_rest.precise    = true;
    p0               = cam().pose.eye;
    fly_for(ctrl, 60, &ctrl_rest);
    d = len(cam().pose.eye - p0);
    CHECK(d > 1.47 && d < 1.53, "Ctrl went %.3f m, expected 1.5", d);
    // RS right for 1 s: 90 degrees at Normal, look speed 1, 35 mm.
    double yaw0 = deg(std::atan2(cam().pose.fwd.x, cam().pose.fwd.z));
    InputFrame turn = no_input();
    turn.s.rx       = 1.0;
    fly_for(turn, 60);
    double yaw1 = deg(std::atan2(cam().pose.fwd.x, cam().pose.fwd.z));
    CHECK(std::fabs(wrap180(yaw1 - yaw0) - 90) < 2.0, "RS turned %.2f degrees in 1 s, expected 90", wrap180(yaw1 - yaw0));
    // The mouse: degrees as given, times min(1, 35 / mm).
    InputFrame mouse   = no_input();
    mouse.s.mouse_yaw  = 10.0;
    yaw0               = yaw1;
    {
        const Frame f = s.frame(16.667, &mouse);
        cam_fly(f);
        cam_frame_end(f);
    }
    yaw1 = deg(std::atan2(cam().pose.fwd.x, cam().pose.fwd.z));
    CHECK(std::fabs(wrap180(yaw1 - yaw0) - 10) < 1e-6, "the mouse turned %.4f degrees, expected 10", wrap180(yaw1 - yaw0));
    // Pitch holds at 85.
    InputFrame up = no_input();
    up.s.ry       = 1.0;
    fly_for(up, 300);
    const double pitch = deg(std::asin(cam().pose.fwd.y));
    CHECK(pitch <= 85.0 + 1e-9 && pitch > 84.0, "pitch went to %.3f", pitch);
    // Follow car: LS right for 1 s circles 60 degrees clockwise; LS up comes closer by exp(-0.8).
    cam_back_to_car(s.car);
    cam_frame_end(s.frame(16.667));
    const double az0 = cam().azimuth, r0 = cam().radius;
    InputFrame right = no_input();
    right.s.lx       = 1.0;
    fly_for(right, 60);
    CHECK(std::fabs(cam().azimuth - az0 - 60) < 1.0, "Follow: LS right turned %.2f degrees, expected 60",
          cam().azimuth - az0);
    InputFrame closer = no_input();
    closer.s.ly       = 1.0;
    fly_for(closer, 60);
    CHECK(std::fabs(cam().radius / r0 - std::exp(-0.8)) < 0.02, "Follow: LS up scaled the radius by %.3f, expected %.3f",
          cam().radius / r0, std::exp(-0.8));
    fly_for(closer, 600);
    CHECK(std::fabs(cam().radius - 1.5) < 1e-9, "Follow comes closer than 1.5 m (%.3f)", cam().radius);
    InputFrame rs = no_input();
    rs.s.rx       = 1.0;
    fly_for(rs, 120);
    CHECK(std::fabs(cam().frame_yaw - 25) < 1e-9, "Follow's frame yaw went past 25 (%.3f)", cam().frame_yaw);
    // Gliding ignores the sticks.
    cam_glide(look_at(car_point(s.car, V3{0, 3, 10}), target_point(s.car), fov_from_mm(35)), 0.5);
    const Frame f = s.frame(16.667, &right);
    cam_fly(f);
    cam_frame_end(f);
    CHECK(cam().gliding, "the glide ended early");
    end();
}

void case_far() {
    begin("far: the warning after 2 s over 500 m, TIP_FAR once, cleared under 90 %; the 3 km limit");
    Sim s;
    open_camera(s);
    cam_set_follow(false, s.car);
    const V3 T     = target_point(s.car);
    const V3 out_d = norm(V3{1, 0.1, 0.4});
    auto put_at    = [&](double m) { cam_put(look_at(T + out_d * m, T, fov_from_mm(35))); };
    put_at(600);
    const uint64_t t0 = s.now;
    bool was_far = false;
    for (int i = 0; i < 200; ++i) {
        put_at(600);
        cam_frame_end(s.frame(16.667));
        const double el = static_cast<double>(s.now - t0) / 1000.0;
        if (cam().far_warn && !was_far) CHECK(el >= 2.0 && el < 2.0 + 0.034, "the warning came at %.3f s", el);
        if (el < 1.98) CHECK(!cam().far_warn, "far before 2 s (%.3f)", el);
        was_far = cam().far_warn;
    }
    CHECK(cam().far_warn && std::fabs(cam().dist_m - 600) < 1e-6, "not far at 600 m after 3.3 s");
    CHECK(stub::tip_count(TIP_FAR) == 1, "TIP_FAR posted %d times", stub::tip_count(TIP_FAR));
    put_at(460);
    cam_frame_end(s.frame(16.667));
    CHECK(cam().far_warn, "460 m (92 %%) cleared the warning");
    put_at(440);
    cam_frame_end(s.frame(16.667));
    CHECK(!cam().far_warn, "440 m (88 %%) didn't clear it");
    // 1.9 s out and back: never.
    for (int i = 0; i < 114; ++i) {
        put_at(700);
        cam_frame_end(s.frame(16.667));
    }
    put_at(480);
    for (int i = 0; i < 200; ++i) cam_frame_end(s.frame(16.667));
    CHECK(!cam().far_warn && stub::tip_count(TIP_FAR) == 1, "a 1.9 s visit turned the warning on");
    // The 3 km limit: a put at 5 km is pulled back to 3 km, looking the same way.
    put_at(5000);
    const V3 look = cam().pose.fwd;
    cam_frame_end(s.frame(16.667));
    CHECK(std::fabs(cam().dist_m - 3000) < 1e-6 && angle_deg(cam().pose.fwd, look) < 1e-9, "5 km came back to %.3f m",
          cam().dist_m);
    cam_frame_end(s.frame(16.667));
    CHECK(std::fabs(cam().dist_m - 3000) < 1e-6, "the free camera didn't stay at 3 km");
    // Flying out in Follow car can't pass it either.
    cam_back_to_car(s.car);
    cam_frame_end(s.frame(16.667));
    cam_cycle_speed(+1); // Fast
    InputFrame back = no_input();
    back.s.ly       = -1.0;
    back.s.rt       = 1.0;
    double most     = 0;
    for (int i = 0; i < 60 * 20; ++i) {
        const Frame f = s.frame(16.667, &back);
        cam_fly(f);
        cam_frame_end(f);
        most = std::max(most, cam().dist_m);
    }
    CHECK(most <= 3000 + 1e-6 && most > 2990, "Follow car flew to %.3f m", most);
    end();
}

void case_cut_flag() {
    begin("cuts: a glide of 0 s, back to the car and the opening are cuts, for one frame only");
    Sim s;
    open_camera(s);
    CHECK(cam().cut, "opening isn't a cut");
    cam_frame_end(s.frame(16.667));
    CHECK(!cam().cut, "the opening's cut lasted two frames");
    cam_glide(look_at(car_point(s.car, V3{0, 3, 10}), target_point(s.car), fov_from_mm(35)), 0.0);
    cam_frame_end(s.frame(16.667));
    CHECK(cam().cut && !cam().gliding, "a 0 s glide isn't a cut");
    cam_glide(look_at(car_point(s.car, V3{5, 3, 10}), target_point(s.car), fov_from_mm(50)), 0.4);
    cam_frame_end(s.frame(16.667));
    CHECK(!cam().cut && cam().gliding, "a glide is a cut");
    // A glide lands exactly on its target, with its focal length.
    const Pose target = look_at(car_point(s.car, V3{-4, 2, -8}), target_point(s.car), fov_from_mm(85));
    cam_glide(target, 0.5);
    for (int i = 0; i < 40; ++i) cam_frame_end(s.frame(16.667));
    CHECK(!cam().gliding && pose_near(cam().pose, target, 1e-6, 1e-5) && std::fabs(cam().mm - 85) < 1e-6,
          "the glide didn't land on its target");
    end();
}

// =====================================================================================================================
// 0.2.4 (SPEC 25): the motions, a key's settings, a key at the playhead
// =====================================================================================================================

// The evaluator as it was up to 0.2.3, its code unchanged (the monotone cubic of SPEC 7.5 on every segment), so a
// shot made before 0.2.4 can be shown to play bit for bit as it did.
namespace ref023 {
double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }
double wrap180(double a) {
    if (!std::isfinite(a)) return 0;
    a = std::fmod(a + 180.0, 360.0);
    if (a < 0) a += 360.0;
    return a - 180.0;
}
double unwrap_near(double a, double ref) { return ref + wrap180(a - ref); }
double clamp_mm(double mm) { return std::isfinite(mm) ? clampd(mm, kMinMm, kMaxMm) : kNormalMm; }
struct Ch {
    double v[6];
};
Ch channels(const Key& k, bool follow, bool unwrap, double ref) {
    Key f = k;
    if (k.kind != (follow ? KEY_FOLLOW : KEY_FREE)) {
        key_fill(f);
        unwrap = true;
    }
    Ch c{};
    if (follow) {
        c.v[0] = unwrap ? unwrap_near(f.azimuth, ref) : f.azimuth;
        c.v[1] = std::log(std::max(static_cast<double>(f.radius), 1e-3));
        c.v[2] = f.height;
        c.v[3] = f.frame_yaw;
        c.v[4] = f.frame_pitch;
    } else {
        c.v[0] = f.ex;
        c.v[1] = f.ey;
        c.v[2] = f.ez;
        c.v[3] = unwrap ? unwrap_near(f.yaw, ref) : f.yaw;
        c.v[4] = f.pitch;
    }
    c.v[5] = std::log(clamp_mm(f.mm));
    return c;
}
double tangent(double h0, double h1, double d0, double d1) {
    if (!(h0 > 0) || !(h1 > 0)) return 0;
    if (std::fabs(d0) < 1e-12 || std::fabs(d1) < 1e-12 || (d0 > 0) != (d1 > 0)) return 0;
    return 3.0 * (h0 + h1) / ((2.0 * h1 + h0) / d0 + (h1 + 2.0 * h0) / d1);
}
Pose eval(const Shot& s, const CarPose& car, double t) { // never asked for an empty shot here
    const uint32_t n = std::min(s.count, static_cast<uint32_t>(kMaxKeys));
    if (!std::isfinite(t) || t <= s.keys[0].t || n == 1) return key_pose(s.keys[0], car);
    if (t >= s.keys[n - 1].t) return key_pose(s.keys[n - 1], car);
    uint32_t i = 0;
    while (i + 2 < n && t >= s.keys[i + 1].t) ++i;
    const Key& k0  = s.keys[i];
    const Key& k1  = s.keys[i + 1];
    const double t0 = k0.t, t1 = k1.t, h = t1 - t0;
    if (!(h > 1e-9)) return key_pose(k1, car);
    const bool follow = k0.kind == KEY_FOLLOW && k1.kind == KEY_FOLLOW;
    const Ch c0 = channels(k0, follow, false, 0.0);
    const Ch c1 = channels(k1, follow, !follow, c0.v[follow ? 0 : 3]);
    const int ai = follow ? 0 : 3;
    const bool has_prev = i > 0, has_next = i + 2 < n;
    Ch cp{}, cn{};
    double hp = 0, hn = 0;
    if (has_prev) {
        cp = channels(s.keys[i - 1], follow, !follow, c0.v[ai]);
        hp = t0 - s.keys[i - 1].t;
    }
    if (has_next) {
        cn = channels(s.keys[i + 2], follow, !follow, c1.v[ai]);
        hn = s.keys[i + 2].t - t1;
    }
    const double u   = (t - t0) / h;
    const double u2  = u * u, u3 = u2 * u;
    const double h00 = 2 * u3 - 3 * u2 + 1, h10 = u3 - 2 * u2 + u, h01 = -2 * u3 + 3 * u2, h11 = u3 - u2;
    double v[6];
    for (int c = 0; c < 6; ++c) {
        const double d  = (c1.v[c] - c0.v[c]) / h;
        const double m0 = has_prev ? tangent(hp, h, (c0.v[c] - cp.v[c]) / hp, d) : 0.0;
        const double m1 = has_next ? tangent(h, hn, d, (cn.v[c] - c1.v[c]) / hn) : 0.0;
        v[c]            = h00 * c0.v[c] + h10 * h * m0 + h01 * c1.v[c] + h11 * h * m1;
    }
    Key r{};
    r.t  = static_cast<float>(t);
    r.mm = static_cast<float>(std::exp(v[5]));
    {
        const double q0 = k0.roll, q1 = k1.roll;
        const double d  = (q1 - q0) / h;
        const double m0 = has_prev ? tangent(hp, h, (q0 - s.keys[i - 1].roll) / hp, d) : 0.0;
        const double m1 = has_next ? tangent(h, hn, d, (s.keys[i + 2].roll - q1) / hn) : 0.0;
        r.roll          = static_cast<float>(h00 * q0 + h10 * h * m0 + h01 * q1 + h11 * h * m1);
    }
    if (follow) {
        r.kind        = KEY_FOLLOW;
        r.azimuth     = static_cast<float>(v[0]);
        r.radius      = static_cast<float>(std::exp(v[1]));
        r.height      = static_cast<float>(v[2]);
        r.frame_yaw   = static_cast<float>(v[3]);
        r.frame_pitch = static_cast<float>(v[4]);
    } else {
        r.kind  = KEY_FREE;
        r.ex    = static_cast<float>(v[0]);
        r.ey    = static_cast<float>(v[1]);
        r.ez    = static_cast<float>(v[2]);
        r.yaw   = static_cast<float>(v[3]);
        r.pitch = static_cast<float>(v[4]);
    }
    return key_pose(r, car);
}
} // namespace ref023

Shot test_shot4() { // four Follow car keys 4 s apart, the last current once SHOT is entered
    return shot_of({follow_key(0, 0, 6, 0.5f, 0, 0, 35), follow_key(4, 60, 6, 0.5f, 0, 0, 35),
                    follow_key(8, 120, 8, 1.0f, 0, 0, 50), follow_key(12, 170, 7, 1.5f, 0, 0, 35)});
}

void random_motions(std::mt19937& rng, Shot& s) {
    for (uint32_t i = 1; i < s.count; ++i) s.keys[i].motion = static_cast<uint8_t>(rng() % MOTION_COUNT);
}

void case_old_shots_unchanged() {
    begin("motions: a shot from before 0.2.4 (every key Smooth) plays bit for bit as 0.2.3 played it");
    std::vector<Shot> shots = {test_shot3(), test_shot4(),
                               shot_of({follow_key(0, 20, 7, 0.5f, 0, 0, 35), follow_key(3, 110, 6, 1.0f, 5, -2, 50),
                                        free_key(5.5f, -4.0f, 1.2f, -6.0f, 30, -5, 28), follow_key(9, 300, 9, 2.0f, 0, 0, 24)})};
    shots[1].keys[1].roll = 12.5f; // the roll's channel too
    shots[1].keys[2].roll = -30.0f;
    for (int i = 0; i < kRecipesPerGroup; ++i) { // the moves, as RECIPES keeps them
        Shot r{};
        RecipeAdjust a{};
        a.radius_scale = 1.0;
        recipe_keys(recipe(GROUP_MOVES, i), a, r);
        shots.push_back(r);
    }
    std::mt19937 rng(240);
    for (int n = 0; n < 300; ++n) shots.push_back(random_shot(rng));
    long long samples = 0;
    auto same = [&](const Shot& now, const Shot& then, const CarPose& car, double t, int id) {
        const Pose a = shot_eval(now, car, t), b = ref023::eval(then, car, t);
        ++samples;
        CHECK(std::memcmp(&a, &b, sizeof a) == 0, "shot %d at %.6f s differs from 0.2.3's (eye %.9g m apart)", id, t,
              len(a.eye - b.eye));
    };
    for (size_t n = 0; n < shots.size() && g_ok; ++n) {
        const Shot& s      = shots[n];
        const CarPose& car = n & 1 ? kCarB : kCarA;
        const int end_ms   = static_cast<int>(shot_length(s) * 1000.0f) + 50;
        for (int ms = -50; ms <= end_ms && g_ok; ms += 7) same(s, s, car, ms / 1000.0, static_cast<int>(n));
        for (uint32_t i = 0; i < s.count && g_ok; ++i) { // on each key, and the nearest times either side of it
            const double t = s.keys[i].t;
            for (double at : {std::nextafter(t, -1.0), t, std::nextafter(t, 1e9)}) same(s, s, car, at, static_cast<int>(n));
        }
    }
    // Key 1's motion is never read, and a motion number this build doesn't know plays as Smooth.
    Shot odd = test_shot3();
    odd.keys[0].motion = MOTION_CUT;
    odd.keys[1].motion = 200;
    odd.keys[2].motion = MOTION_COUNT;
    for (int ms = 0; ms <= 8000 && g_ok; ms += 3) same(odd, test_shot3(), kCarA, ms / 1000.0, -1);
    std::printf("      %lld poses compared with 0.2.3's evaluator, every bit the same\n", samples);
    end();
}

// Every channel of every segment of `s` inside its two keys' values, sampled every `step_ms` (as case_no_overshoot).
void check_inside(const Shot& s, const CarPose& car, int id, int step_ms, long long& samples, double& worst) {
    for (uint32_t i = 0; i + 1 < s.count && g_ok; ++i) {
        const Key& k0 = s.keys[i];
        const Key& k1 = s.keys[i + 1];
        const bool follow = k0.kind == KEY_FOLLOW && k1.kind == KEY_FOLLOW;
        const int ai      = follow ? 0 : 3;
        double a[6], b[6], prev[6];
        channels_of(key_pose(k0, car), car, follow, follow ? k0.azimuth : 0.0, a);
        channels_of(key_pose(k1, car), car, follow, follow ? k1.azimuth : a[ai], b);
        std::memcpy(prev, a, sizeof prev);
        const int ms0 = static_cast<int>(std::ceil(k0.t * 1000.0)), ms1 = static_cast<int>(std::floor(k1.t * 1000.0));
        for (int ms = ms0; ms <= ms1 && g_ok; ms += step_ms) {
            double c[6];
            channels_of(shot_eval(s, car, ms / 1000.0), car, follow, prev[ai], c);
            ++samples;
            for (int ch = 0; ch < 6; ++ch) {
                const double lo = std::min(a[ch], b[ch]), hi = std::max(a[ch], b[ch]);
                const double tol = (ch == 1 || ch == 5) && follow ? 1e-5 : (follow ? (ch == 2 ? 1e-4 : 2e-3)
                                                                                  : (ch < 3 ? 1e-4 : (ch == 5 ? 1e-5 : 2e-3)));
                const double out_by = std::max(lo - c[ch], c[ch] - hi);
                worst               = std::max(worst, out_by);
                CHECK(out_by <= tol, "shot %d segment %u (%s, motion %d) channel %d at %.3f s: %.6f is outside %.6f..%.6f",
                      id, i, follow ? "follow" : "free", k1.motion, ch, ms / 1000.0, c[ch], lo, hi);
            }
            std::memcpy(prev, c, sizeof prev);
        }
    }
}

// Every key passed at its own time; no jump just after it, and none just before it unless the key is a Cut.
void check_on_time(const Shot& s, const CarPose& car, int id) {
    for (uint32_t i = 0; i < s.count && g_ok; ++i) {
        const Pose want = key_pose(s.keys[i], car);
        const Pose got  = shot_eval(s, car, s.keys[i].t);
        CHECK(pose_near(got, want, 1e-4, 1e-3), "shot %d key %u (motion %d) at %.3f s is %.6f m and %.6f deg off", id, i + 1,
              s.keys[i].motion, s.keys[i].t, len(got.eye - want.eye), angle_deg(got.fwd, want.fwd));
        for (double dt : {-1e-6, 1e-6}) {
            const double t = s.keys[i].t + dt;
            if (t < 0 || t > shot_length(s)) continue;
            if (dt < 0 && key_motion(s.keys[i]) == MOTION_CUT) continue; // it's still on the key before, as asked
            const Pose q = shot_eval(s, car, t);
            CHECK(len(q.eye - want.eye) < 0.01 && angle_deg(q.fwd, want.fwd) < 0.5,
                  "shot %d jumps at key %u, motion %d (%.4f m, %.4f deg in 1 us)", id, i + 1, s.keys[i].motion,
                  len(q.eye - want.eye), angle_deg(q.fwd, want.fwd));
        }
    }
}

void case_motion_sweep() {
    begin("motions: every key at its time and no channel outside its keys, for every mix of the six motions");
    long long samples = 0;
    double worst      = 0;
    int shots         = 0;
    // Every combination of three motions in a row (keys 2, 3 and 4 of 4), each over random keys of mixed kinds ...
    std::mt19937 rng(20261109);
    for (int combo = 0; combo < MOTION_COUNT * MOTION_COUNT * MOTION_COUNT && g_ok; ++combo)
        for (int rep = 0; rep < 8 && g_ok; ++rep) {
            Shot s{};
            do s = random_shot(rng);
            while (s.count < 4);
            s.count          = 4;
            s.keys[1].motion = static_cast<uint8_t>(combo % MOTION_COUNT);
            s.keys[2].motion = static_cast<uint8_t>(combo / MOTION_COUNT % MOTION_COUNT);
            s.keys[3].motion = static_cast<uint8_t>(combo / (MOTION_COUNT * MOTION_COUNT));
            const CarPose& car = rep & 1 ? kCarB : kCarA;
            check_on_time(s, car, combo);
            check_inside(s, car, combo, 1, samples, worst);
            ++shots;
        }
    // ... and random shots of 2 to 16 keys with random motions.
    for (int n = 0; n < 600 && g_ok; ++n) {
        Shot s = random_shot(rng);
        random_motions(rng, s);
        const CarPose& car = n & 1 ? kCarB : kCarA;
        check_on_time(s, car, 1000 + n);
        check_inside(s, car, 1000 + n, 1, samples, worst);
        ++shots;
    }
    std::printf("      %d shots, %lld samples; the furthest any channel strayed outside its keys was %.2g, within "
                "rounding\n", shots, samples, worst);
    end();
}

// The height of a Follow car pose above the target point: one channel on its own (the test shots below change
// nothing else), read back with the test's own maths.
double height_of(const Pose& p, const CarPose& car) {
    double c[6];
    channels_of(p, car, true, 0.0, c);
    return c[2];
}

void case_motion_curves() {
    begin("motions: each curve, and a Smooth segment's speed where it meets another kind (matched, limited, or at rest)");
    // Four Follow car keys at 0, 2, 5 and 7 s; only their heights differ, so one channel shows the curve. The
    // segment under test is the middle one, 3 s long, between a 2 s neighbour either side.
    const double hp = 2, h = 3, hn = 2;
    auto make = [](const double v[4], int m2, int m3, int m4) {
        Shot s = shot_of({follow_key(0, 40, 8, static_cast<float>(v[0]), 0, 0, 35),
                          follow_key(2, 40, 8, static_cast<float>(v[1]), 0, 0, 35),
                          follow_key(5, 40, 8, static_cast<float>(v[2]), 0, 0, 35),
                          follow_key(7, 40, 8, static_cast<float>(v[3]), 0, 0, 35)});
        s.keys[1].motion = static_cast<uint8_t>(m2);
        s.keys[2].motion = static_cast<uint8_t>(m3);
        s.keys[3].motion = static_cast<uint8_t>(m4);
        return s;
    };
    const double sets[][4] = {{0, 2, 5, 6},        // every secant the same way, nothing to limit
                              {0, 8, 9.5, 20},     // steep neighbours: a matched speed is limited to 3 secants
                              {3, 1, 4, 2},        // the neighbours go the other way: 0
                              {0, 2, 2, 5},        // a flat segment stays flat
                              {6, 4, 1, 0.5}};     // downwards
    // The middle segment by each motion that isn't Smooth: straight from key 2 to key 3 with u' = e(u).
    for (const auto& v : sets)
        for (int m = MOTION_LINEAR; m <= MOTION_EASE_IN_OUT && g_ok; ++m) {
            const Shot s = make(v, MOTION_SMOOTH, m, MOTION_SMOOTH);
            for (int k = 0; k <= 30; ++k) {
                const double u = k / 30.0;
                const double e = m == MOTION_LINEAR ? u : m == MOTION_EASE_IN ? u * u : m == MOTION_EASE_OUT ? 1 - (1 - u) * (1 - u)
                                                                                                         : 3 * u * u - 2 * u * u * u;
                const double want = v[1] + (v[2] - v[1]) * e;
                const double got  = height_of(shot_eval(s, kCarA, 2.0 + h * u), kCarA);
                CHECK(std::fabs(got - want) < 2e-4, "motion %d at u = %.3f: %.5f, not %.5f", m, u, got, want);
            }
        }
    // The middle segment Smooth: its tangent at each end by what the neighbour does there.
    //   arriving at key 2 by:  Smooth: Fritsch-Butland's;  Linear: its slope;  Ease in: twice it;  Ease out, Ease in
    //                          and out, Cut: 0 (at rest)
    //   leaving key 3 by:      Smooth: Fritsch-Butland's;  Linear: its slope;  Ease out: twice it;  Ease in, Ease in
    //                          and out, Cut: 0
    // each limited: 0 against the segment's own secant, and at most 3 times it.
    const double arrive[MOTION_COUNT] = {-1, 1, 2, 0, 0, 0}, leave[MOTION_COUNT] = {-1, 1, 0, 2, 0, 0};
    auto fb = [](double h0, double h1, double d0, double d1) {
        return d0 * d1 <= 0 ? 0.0 : 3 * (h0 + h1) / ((2 * h1 + h0) / d0 + (h1 + 2 * h0) / d1);
    };
    auto lim = [](double want, double d) {
        if (want * d <= 0) return 0.0;
        return std::fabs(want) > 3 * std::fabs(d) ? 3 * d : want;
    };
    int limited = 0, at_rest = 0, matched = 0;
    for (const auto& v : sets)
        for (int mb = 0; mb < MOTION_COUNT; ++mb)
            for (int md = 0; md < MOTION_COUNT && g_ok; ++md) {
                const Shot s    = make(v, mb, MOTION_SMOOTH, md);
                const double dp = (v[1] - v[0]) / hp, d = (v[2] - v[1]) / h, dn = (v[3] - v[2]) / hn;
                const double m0 = mb == MOTION_SMOOTH ? fb(hp, h, dp, d) : lim(arrive[mb] * dp, d);
                const double m1 = md == MOTION_SMOOTH ? fb(h, hn, d, dn) : lim(leave[md] * dn, d);
                for (int k = 0; k <= 30; ++k) {
                    const double u = k / 30.0, u2 = u * u, u3 = u2 * u;
                    const double want = (2 * u3 - 3 * u2 + 1) * v[1] + (u3 - 2 * u2 + u) * h * m0 + (-2 * u3 + 3 * u2) * v[2] +
                                        (u3 - u2) * h * m1;
                    const double got = height_of(shot_eval(s, kCarA, 2.0 + h * u), kCarA);
                    CHECK(std::fabs(got - want) < 2e-4, "heights %g %g %g %g, arriving by %d, leaving by %d, at u = %.3f: "
                          "%.5f, not %.5f (tangents %.3f, %.3f)", v[0], v[1], v[2], v[3], mb, md, u, got, want, m0, m1);
                }
                // The speeds themselves, a millisecond either side of each key.
                const double dt   = 1e-3;
                auto rate = [&](double t0, double t1) {
                    return (height_of(shot_eval(s, kCarA, t1), kCarA) - height_of(shot_eval(s, kCarA, t0), kCarA)) / (t1 - t0);
                };
                const double in2 = rate(2 - dt, 2), out2 = rate(2, 2 + dt), in3 = rate(5 - dt, 5), out3 = rate(5, 5 + dt);
                const double tol = 0.02 * (std::fabs(d) + std::fabs(dp) + std::fabs(dn)) + 5e-3;
                if (mb == MOTION_EASE_OUT || mb == MOTION_EASE_IN_OUT || mb == MOTION_CUT) { // it arrives at rest
                    CHECK(std::fabs(out2) < tol, "arriving by %d the Smooth segment starts at %.4f m/s, not at rest", mb, out2);
                    ++at_rest;
                }
                if (md == MOTION_EASE_IN || md == MOTION_EASE_IN_OUT || md == MOTION_CUT) { // it leaves from rest
                    CHECK(std::fabs(in3) < tol, "leaving by %d the Smooth segment ends at %.4f m/s, not at rest", md, in3);
                    ++at_rest;
                }
                if (mb == MOTION_LINEAR) { // its own slope, unless that had to be limited
                    const bool whole = dp * d > 0 && std::fabs(dp) <= 3 * std::fabs(d);
                    CHECK(std::fabs(in2 - dp) < tol, "the Linear segment arrives at %.4f m/s, not %.4f", in2, dp);
                    if (whole) CHECK(std::fabs(out2 - in2) < tol, "Linear into Smooth: the speed jumps from %.4f to %.4f m/s", in2, out2);
                    else CHECK(std::fabs(out2 - lim(dp, d)) < tol, "Linear into Smooth, limited: %.4f m/s, not %.4f", out2, lim(dp, d));
                    ++(whole ? matched : limited);
                }
                if (md == MOTION_LINEAR) {
                    const bool whole = dn * d > 0 && std::fabs(dn) <= 3 * std::fabs(d);
                    CHECK(std::fabs(out3 - dn) < tol, "the Linear segment leaves at %.4f m/s, not %.4f", out3, dn);
                    if (whole) CHECK(std::fabs(in3 - out3) < tol, "Smooth into Linear: the speed jumps from %.4f to %.4f m/s", in3, out3);
                    else CHECK(std::fabs(in3 - lim(dn, d)) < tol, "Smooth into Linear, limited: %.4f m/s, not %.4f", in3, lim(dn, d));
                    ++(whole ? matched : limited);
                }
            }
    CHECK(matched > 10 && limited > 10 && at_rest > 100, "too few cases to mean anything (%d matched, %d limited, %d at rest)",
          matched, limited, at_rest);
    // The roll is one more channel of the same kind.
    Shot r = test_shot4();
    r.keys[1].roll   = 10.0f;
    r.keys[2].roll   = 40.0f;
    r.keys[2].motion = MOTION_LINEAR;
    for (int k = 0; k <= 20 && g_ok; ++k) {
        const double u = k / 20.0;
        CHECK(std::fabs(pose_roll(shot_eval(r, kCarA, 4.0 + 4.0 * u)) - (10.0 + 30.0 * u)) < 2e-2,
              "a Linear roll at u = %.2f is %.3f, not %.3f", u, pose_roll(shot_eval(r, kCarA, 4.0 + 4.0 * u)), 10.0 + 30.0 * u);
    }
    end();
}

void case_cut() {
    begin("motions: a Cut stays on the key before and jumps exactly at its own time; playing marks that frame a cut");
    Shot shot = test_shot3(); // keys at 0, 4 and 8 s
    shot.keys[1].motion = MOTION_CUT;
    const Pose k1 = key_pose(shot.keys[0], kCarA), k2 = key_pose(shot.keys[1], kCarA);
    for (double t : {0.0, 0.001, 2.0, 3.999, std::nextafter(4.0, 0.0)})
        CHECK(pose_near(shot_eval(shot, kCarA, t), k1, 1e-9, 1e-5), "at %.6f s the camera isn't on key 1 still", t);
    // (the segment after it is played in the free form, so key 2 is its Follow car pose converted: within rounding)
    CHECK(pose_near(shot_eval(shot, kCarA, 4.0), k2, 1e-4, 1e-3), "at 4 s the camera isn't on key 2");
    CHECK(len(k1.eye - k2.eye) > 1.0, "the test's keys are too close to show a jump");
    // After the jump the Smooth segment to key 3 starts from rest.
    const Pose soon = shot_eval(shot, kCarA, 4.001);
    CHECK(len(soon.eye - k2.eye) < 1e-4, "after the Cut the camera leaves key 2 at speed (%.6f m in 1 ms)", len(soon.eye - k2.eye));
    // The last key a Cut: on the key before until the very end.
    Shot last = test_shot3();
    last.keys[2].motion = MOTION_CUT;
    CHECK(pose_near(shot_eval(last, kCarA, 7.999), key_pose(last.keys[1], kCarA), 1e-9, 1e-5), "a Cut last key came early");
    CHECK(pose_near(shot_eval(last, kCarA, 8.0), key_pose(last.keys[2], kCarA), 1e-9, 1e-5), "a Cut last key didn't come");
    // Playing: the frame that passes the Cut's time is a cut (the motion blur is reset), and only that one.
    Sim s;
    fresh_shot(s);
    shot_load(shot);
    Frame f = s.frame(16);
    shot_play(f);
    cam_frame_end(f);
    int cuts      = 0;
    double cut_at = -1, before = 0;
    for (int i = 0; i < 700 && shot_play_state() == PLAY_PLAYING; ++i) {
        const double was = shot_play_t();
        shot_tick(s, 10, no_input());
        if (cam().cut) {
            ++cuts;
            cut_at = shot_play_t();
            before = was;
        }
    }
    CHECK(cuts == 1 && before < 4.0 && cut_at >= 4.0 && cut_at < 4.011, "%d cut frames, the last from %.3f to %.3f s", cuts,
          before, cut_at);
    shot_stop();
    end();
}

InputFrame repeat(Btn b) { // a d-pad direction still held: one of its repeats
    InputFrame in = no_input();
    in.b.repeat   = bit(b);
    in.b.down     = bit(b);
    return in;
}

// One tick of LENS: its frame, then the camera's end of frame (as the session runs them).
TabOut lens_tick(Sim& s, double step_ms, const InputFrame& in) {
    const Frame f = s.frame(step_ms, &in);
    TabOut out{};
    lens_frame(f, out);
    cam_frame_end(f);
    return out;
}
void lens_settle(Sim& s) { // glide until the camera rests, on LENS
    for (int i = 0; i < 180 && cam().gliding; ++i) lens_tick(s, 1000.0 / 60, no_input());
    lens_tick(s, 1000.0 / 60, no_input());
}

// LENS on `row`, with key `cur` (0-based) of `shot` the current one and the camera on it; nothing to undo.
void open_lens(Sim& s, const Shot& shot, int cur, int row) {
    shot_load(shot);
    undo_clear();
    shot_enter(s.frame(16));
    settle(s);
    while (shot_current() > cur) {
        shot_tick(s, 16, press(BTN_LEFT));
        settle(s);
    }
    lens_enter(s.frame(16));
    for (int i = 0; i < LENS_ROW_COUNT; ++i) lens_tick(s, 16, press(BTN_UP));
    for (int i = 0; i < row; ++i) lens_tick(s, 16, press(BTN_DOWN));
}

void case_key_rows() {
    begin("SHOT leaves X's tap to the session's undo; LENS: the rows, KEY as SHOT's d-pad (MOVED too), no key yet");
    Sim s;
    fresh_shot(s);
    shot_load(test_shot4());
    shot_enter(s.frame(16));
    settle(s);
    // SHOT with keys: X's tap is the session's undo on every tab, so SHOT's frame does nothing with it (0.2.4 opened
    // a panel here). Its holds are as they were: A, X (delete), R3, and Y with two keys.
    const Shot before = shot_get();
    const Pose pose0  = cam().pose;
    TabOut out        = shot_tick(s, 16, tap(BTN_X));
    CHECK(std::memcmp(&shot_get(), &before, sizeof before) == 0 && undo_depth() == 0 && shot_current() == 3 && !out.busy &&
              !out.leave && pose_near(cam().pose, pose0, 1e-9, 1e-9),
          "X's tap did something on SHOT");
    CHECK(out.hold_mask == (bit(BTN_A) | bit(BTN_X) | bit(BTN_R3) | bit(BTN_Y)), "SHOT's holds on a key are 0x%X", out.hold_mask);
    // Up and down zoom, left and right are the keys, B leaves at once: nothing stands between SHOT and its buttons.
    const double mm0 = cam().mm;
    shot_tick(s, 16, press(BTN_UP));
    shot_idle(s, 20);
    CHECK(cam().mm > mm0 + 1, "up doesn't zoom on SHOT (%.1f mm from %.1f)", cam().mm, mm0);
    out = shot_tick(s, 16, press(BTN_B));
    CHECK(out.leave, "B doesn't leave from SHOT at once");
    out = shot_tick(s, 16, held(BTN_X));
    CHECK(shot_get().count == 3 && stub::tip_count(TIP_DELETED) == 1, "X held didn't delete the key");

    // LENS: up and down choose among its seven rows, stopping at the ends; the hold is R3's alone.
    open_lens(s, test_shot4(), 3, LENS_ZOOM);
    CHECK(lens_selected() == LENS_ZOOM && shot_current() == 3, "open_lens: row %d, key %d", lens_selected(), shot_current() + 1);
    const int order[] = {LENS_ROLL, LENS_FOCUS, LENS_APERTURE, LENS_KEY, LENS_TIME, LENS_MOTION, LENS_MOTION};
    for (int want : order) {
        out = lens_tick(s, 16, press(BTN_DOWN));
        CHECK(lens_selected() == want, "down reached row %d, not %d", lens_selected(), want);
    }
    CHECK(out.hold_mask == bit(BTN_R3) && !out.busy && !out.leave, "LENS's holds on a key row are 0x%X", out.hold_mask);
    lens_tick(s, 16, press(BTN_UP));
    lens_tick(s, 16, press(BTN_UP));
    CHECK(lens_selected() == LENS_KEY, "up twice from MOTION isn't KEY");
    // KEY: left and right as SHOT's d-pad: the 0.5 s glide, the ERROR sound at an end, no running on while held.
    const int err0 = stub::sound_count(FH2_SOUND_ERROR);
    lens_tick(s, 16, press(BTN_RIGHT));
    CHECK(shot_current() == 3 && stub::sound_count(FH2_SOUND_ERROR) == err0 + 1, "right on the last key: no ERROR sound");
    lens_tick(s, 16, press(BTN_LEFT));
    CHECK(shot_current() == 2 && cam().gliding, "KEY's left didn't glide to key 3");
    lens_settle(s);
    CHECK(cam_at_key(shot_get().keys[2], s.car), "the glide didn't land on key 3");
    // The glide gave the camera the key's own lens, which the camera's rows above then show (key 4 was at 35 mm).
    CHECK(std::fabs(cam().mm - 50.0) < 0.01, "on key 3 the camera has %.1f mm, the key 50", cam().mm);
    lens_tick(s, 16, repeat(BTN_LEFT));
    CHECK(shot_current() == 2 && !cam().gliding, "KEY ran on while the d-pad was held");
    // A is no button of these rows, and nothing of the shot changed so far.
    lens_tick(s, 16, press(BTN_A));
    CHECK(shot_get().count == 4 && undo_depth() == 0, "A or KEY changed the shot");
    // The sticks fly the camera off the key (SHOT's MOVED). The rows still act on that key: TIME moves key 3 and
    // leaves the camera where it is.
    InputFrame fly = no_input();
    fly.s.lx       = 1.0;
    for (int i = 0; i < 30; ++i) lens_tick(s, 16.667, fly);
    for (int i = 0; i < 30; ++i) lens_tick(s, 16.667, no_input());
    CHECK(!cam_at_key(shot_get().keys[2], s.car) && !cam().gliding, "the sticks didn't fly the camera off key 3");
    const Pose away = cam().pose;
    lens_tick(s, 16, press(BTN_DOWN));
    lens_tick(s, 16, press(BTN_RIGHT));
    CHECK(std::fabs(shot_get().keys[2].t - 8.1f) < 1e-4f && std::fabs(shot_get().keys[3].t - 12.1f) < 1e-4f && shot_current() == 2 &&
              undo_depth() == 1,
          "off the key, TIME didn't move key 3: %.3f %.3f", shot_get().keys[2].t, shot_get().keys[3].t);
    lens_tick(s, 16, no_input());
    CHECK(pose_near(cam().pose, away, 1e-4, 1e-3), "TIME moved the camera");
    // ... and KEY's left goes back to the key it left first, then to the key before; right goes straight on.
    lens_tick(s, 16, press(BTN_UP));
    lens_tick(s, 16, press(BTN_LEFT));
    CHECK(shot_current() == 2 && cam().gliding, "off the key, left didn't go back to it first");
    lens_settle(s);
    CHECK(cam_at_key(shot_get().keys[2], s.car), "the glide back didn't land on key 3");
    lens_tick(s, 16, press(BTN_LEFT));
    CHECK(shot_current() == 1 && cam().gliding, "on the key, left didn't go to key 2");
    lens_tick(s, 16, press(BTN_LEFT)); // still gliding there: on to key 1, as on SHOT
    CHECK(shot_current() == 0, "left during the glide didn't go on to key 1");
    lens_settle(s);
    lens_tick(s, 16, press(BTN_LEFT));
    CHECK(shot_current() == 0 && stub::sound_count(FH2_SOUND_ERROR) == err0 + 2, "left on key 1: no ERROR sound");
    for (int i = 0; i < 30; ++i) lens_tick(s, 16.667, fly);
    for (int i = 0; i < 30; ++i) lens_tick(s, 16.667, no_input());
    lens_tick(s, 16, press(BTN_RIGHT));
    CHECK(shot_current() == 1 && cam().gliding, "off the key, right didn't go to the next key");
    lens_settle(s);
    // B leaves.
    out = lens_tick(s, 16, press(BTN_B));
    CHECK(out.leave, "B doesn't leave from a key row");

    // No key yet: each row gives the ERROR sound once a press (not on its repeats), and nothing changes.
    open_lens(s, Shot{}, 0, LENS_KEY);
    for (int row = LENS_KEY; row <= LENS_MOTION; ++row) {
        const int err = stub::sound_count(FH2_SOUND_ERROR);
        lens_tick(s, 16, press(BTN_RIGHT));
        lens_tick(s, 150, repeat(BTN_RIGHT));
        lens_tick(s, 16, press(BTN_LEFT));
        CHECK(lens_selected() == row && stub::sound_count(FH2_SOUND_ERROR) == err + 2 && shot_get().count == 0 && undo_depth() == 0 &&
                  shot_current() == -1,
              "row %d with no key: %d ERROR sounds, %d undo entries", row, stub::sound_count(FH2_SOUND_ERROR) - err, undo_depth());
        lens_tick(s, 16, press(BTN_DOWN));
    }
    end();
}

void case_key_time_motion() {
    begin("LENS: TIME moves the key and the keys after it (steps, limits, one undo entry a run); MOTION");
    Sim s;
    fresh_shot(s);
    open_lens(s, test_shot4(), 2, LENS_TIME); // keys at 0, 4, 8, 12 s; on key 3
    const Shot before = shot_get();
    auto t = [](int i) { return static_cast<double>(shot_get().keys[i].t); };
    auto times = [&](double a, double b, double c, double d) {
        return std::fabs(t(0) - a) < 1e-4 && std::fabs(t(1) - b) < 1e-4 && std::fabs(t(2) - c) < 1e-4 && std::fabs(t(3) - d) < 1e-4;
    };
    // One step later: the key and the keys after it, their own gaps kept; the keys before stay.
    lens_tick(s, 16, press(BTN_RIGHT));
    CHECK(times(0, 4, 8.1, 12.1), "right: %.3f %.3f %.3f %.3f, not 0 4 8.1 12.1", t(0), t(1), t(2), t(3));
    CHECK(undo_depth() == 1, "TIME's first change pushed %d undo entries", undo_depth());
    lens_tick(s, 16, press(BTN_RIGHT));
    for (int i = 0; i < 3; ++i) lens_tick(s, 16, press(BTN_LEFT));
    CHECK(times(0, 4, 7.9, 11.9), "right, then left three times: %.3f %.3f %.3f %.3f, not 0 4 7.9 11.9", t(0), t(1), t(2), t(3));
    // Held, the d-pad's repeat runs it on: ten repeats of 0.1 s, then 0.5 s a step (to the next half second).
    lens_tick(s, 16, press(BTN_RIGHT));
    for (int i = 0; i < 10; ++i) lens_tick(s, 150, repeat(BTN_RIGHT));
    CHECK(times(0, 4, 9.0, 13.0), "a press and ten repeats: %.3f %.3f, not 9 and 13", t(2), t(3));
    lens_tick(s, 150, repeat(BTN_RIGHT));
    lens_tick(s, 150, repeat(BTN_RIGHT));
    CHECK(times(0, 4, 10.0, 14.0), "two repeats more, 0.5 s each: %.3f %.3f, not 10 and 14", t(2), t(3));
    lens_tick(s, 16, press(BTN_LEFT)); // a new press is 0.1 s again
    CHECK(times(0, 4, 9.9, 13.9), "a new press isn't 0.1 s (%.3f)", t(2));
    CHECK(undo_depth() == 1, "one run of TIME changes pushed %d undo entries", undo_depth());
    CHECK(stub::tip_count(TIP_LENGTH_LIMIT) == 0 && stub::sound_count(FH2_SOUND_ERROR) == 0, "a refusal on the way");
    // That one entry is the shot before the run, as key 3's time; undone, the next change is a new entry.
    UndoEntry e{};
    CHECK(undo_pop(e) && e.kind == UNDO_SHOT && e.what == UNDO_KEY_TIME && e.a == 3 &&
              std::memcmp(&e.shot, &before, sizeof before) == 0,
          "the run's undo entry isn't the shot before it, for key 3");
    shot_restore(e.shot);
    CHECK(times(0, 4, 8, 12) && shot_current() == 2, "undo didn't put the times back");
    lens_tick(s, 16, press(BTN_RIGHT));
    CHECK(undo_depth() == 1 && times(0, 4, 8.1, 12.1), "after an undo the next change isn't a new entry");
    // Another key's time is another run.
    lens_tick(s, 16, press(BTN_UP));
    lens_tick(s, 16, press(BTN_RIGHT)); // KEY: to key 4
    lens_settle(s);
    lens_tick(s, 16, press(BTN_DOWN));
    lens_tick(s, 16, press(BTN_LEFT));
    CHECK(shot_current() == 3 && times(0, 4, 8.1, 12.0) && undo_depth() == 2, "key 4's time: %.3f, %d entries", t(3), undo_depth());
    CHECK(undo_pop(e) && e.what == UNDO_KEY_TIME && e.a == 4, "key 4's entry");
    // A run also ends when LENS is entered again, and with any other change (a SCENE row here).
    undo_clear();
    lens_tick(s, 16, press(BTN_RIGHT));
    lens_tick(s, 16, press(BTN_RIGHT));
    lens_enter(s.frame(16));
    lens_tick(s, 16, press(BTN_RIGHT));
    CHECK(undo_depth() == 2, "TIME, LENS again, TIME is %d undo entries, not 2", undo_depth());
    undo_push_scene(SceneValues{}, UNDO_WEATHER);
    lens_tick(s, 16, press(BTN_RIGHT));
    lens_tick(s, 16, press(BTN_RIGHT));
    CHECK(undo_depth() == 4, "a SCENE change between two runs: %d undo entries, not 4", undo_depth());
    // From between steps, to the next step that way.
    Shot odd = test_shot4();
    odd.keys[2].t = 8.37f;
    open_lens(s, odd, 2, LENS_TIME);
    lens_tick(s, 16, press(BTN_RIGHT));
    CHECK(times(0, 4, 8.4, 12.03), "from 4.37 s right goes to 4.4 s: %.3f %.3f", t(2), t(3));
    lens_tick(s, 16, press(BTN_LEFT));
    CHECK(times(0, 4, 8.3, 11.93), "then left to 4.3 s: %.3f %.3f", t(2), t(3));
    // The least gap is 0.1 s: the ERROR sound alone, once a press however long it's held.
    odd           = test_shot4();
    odd.keys[2].t = 4.25f;
    open_lens(s, odd, 2, LENS_TIME);
    lens_tick(s, 16, press(BTN_LEFT));
    lens_tick(s, 16, press(BTN_LEFT));
    CHECK(times(0, 4, 4.1, 11.85), "down to the least gap: %.3f %.3f", t(2), t(3));
    int err = stub::sound_count(FH2_SOUND_ERROR);
    const int depth = undo_depth();
    lens_tick(s, 16, press(BTN_LEFT));
    for (int i = 0; i < 5; ++i) lens_tick(s, 150, repeat(BTN_LEFT));
    CHECK(times(0, 4, 4.1, 11.85) && stub::sound_count(FH2_SOUND_ERROR) == err + 1 && undo_depth() == depth,
          "under 0.1 s: %.3f, %d ERROR sounds, %d entries", t(2), stub::sound_count(FH2_SOUND_ERROR) - err, undo_depth() - depth);
    lens_tick(s, 16, press(BTN_LEFT));
    CHECK(stub::sound_count(FH2_SOUND_ERROR) == err + 2 && stub::tip_count(TIP_LENGTH_LIMIT) == 0, "a second press at the least gap");
    // The shot is 2:00 at most: up to it, then TIP_LENGTH_LIMIT and the ERROR sound.
    odd           = test_shot4();
    odd.keys[3].t = 119.85f;
    open_lens(s, odd, 1, LENS_TIME);
    lens_tick(s, 16, press(BTN_RIGHT));
    CHECK(times(0, 4.1, 8.1, 119.95), "towards 2:00: %.3f %.3f %.3f", t(1), t(2), t(3));
    lens_tick(s, 16, press(BTN_RIGHT));
    CHECK(times(0, 4.15, 8.15, 120.0) && shot_length(shot_get()) <= 120.0f, "to 2:00 exactly: %.4f %.4f %.4f", t(1), t(2), t(3));
    err = stub::sound_count(FH2_SOUND_ERROR);
    lens_tick(s, 16, press(BTN_RIGHT));
    for (int i = 0; i < 5; ++i) lens_tick(s, 150, repeat(BTN_RIGHT));
    CHECK(times(0, 4.15, 8.15, 120.0) && stub::tip_count(TIP_LENGTH_LIMIT) == 1 && stub::sound_count(FH2_SOUND_ERROR) == err + 1,
          "past 2:00: %d tips, %d ERROR sounds", stub::tip_count(TIP_LENGTH_LIMIT), stub::sound_count(FH2_SOUND_ERROR) - err);
    // Key 1 is always at 0:00 and has no motion: the ERROR sound, nothing changed, nothing to undo.
    open_lens(s, test_shot4(), 0, LENS_TIME);
    err = stub::sound_count(FH2_SOUND_ERROR);
    lens_tick(s, 16, press(BTN_RIGHT));
    lens_tick(s, 16, press(BTN_LEFT));
    lens_tick(s, 16, press(BTN_DOWN));
    lens_tick(s, 16, press(BTN_RIGHT));
    lens_tick(s, 16, press(BTN_LEFT));
    CHECK(stub::sound_count(FH2_SOUND_ERROR) == err + 4 && undo_depth() == 0 && times(0, 4, 8, 12) && shot_get().keys[0].motion == 0,
          "key 1: %d ERROR sounds, %d entries", stub::sound_count(FH2_SOUND_ERROR) - err, undo_depth());
    // MOTION: right steps through the six and wraps, left goes back; each change is an undo entry.
    open_lens(s, test_shot4(), 2, LENS_MOTION);
    const int order[] = {MOTION_LINEAR, MOTION_EASE_IN, MOTION_EASE_OUT, MOTION_EASE_IN_OUT, MOTION_CUT, MOTION_SMOOTH};
    for (int i = 0; i < 6; ++i) {
        lens_tick(s, 16, press(BTN_RIGHT));
        CHECK(shot_get().keys[2].motion == order[i] && undo_depth() == i + 1, "right %d: motion %d, %d entries", i + 1,
              shot_get().keys[2].motion, undo_depth());
    }
    lens_tick(s, 16, press(BTN_LEFT));
    CHECK(shot_get().keys[2].motion == MOTION_CUT, "left from Smooth isn't Cut");
    lens_tick(s, 150, repeat(BTN_LEFT));
    CHECK(shot_get().keys[2].motion == MOTION_CUT && undo_depth() == 7, "MOTION ran on while the d-pad was held");
    CHECK(shot_get().keys[1].motion == 0 && shot_get().keys[3].motion == 0 && times(0, 4, 8, 12), "another key changed");
    CHECK(undo_pop(e) && e.what == UNDO_KEY_MOTION && e.a == 3 && e.shot.keys[2].motion == MOTION_SMOOTH,
          "the motion's undo entry isn't key 3 as it was before");
    // A change of MOTION ends a run of TIME changes: the next is a new entry.
    undo_clear();
    lens_tick(s, 16, press(BTN_UP));
    lens_tick(s, 16, press(BTN_RIGHT));
    lens_tick(s, 16, press(BTN_RIGHT));
    lens_tick(s, 16, press(BTN_DOWN));
    lens_tick(s, 16, press(BTN_LEFT)); // MOTION: from Cut back to Ease in and out
    lens_tick(s, 16, press(BTN_UP));
    lens_tick(s, 16, press(BTN_RIGHT));
    CHECK(undo_depth() == 3, "time, motion, time is %d undo entries, not 3", undo_depth());
    // Back on SHOT, replacing the key (A held) keeps its motion; the evaluator plays it.
    const uint8_t motion = shot_get().keys[2].motion;
    CHECK(motion == MOTION_EASE_IN_OUT, "the test's key should be Ease in and out by now, it's %d", motion);
    shot_enter(s.frame(16));
    settle(s);
    InputFrame fly = no_input();
    fly.s.lx       = 1.0;
    for (int i = 0; i < 30; ++i) shot_tick(s, 16.667, fly);
    shot_idle(s, 30);
    shot_tick(s, 16, held(BTN_A));
    CHECK(stub::tip_count(TIP_REPLACED) == 1 && shot_get().keys[2].motion == motion, "replacing key 3 changed its motion to %d",
          shot_get().keys[2].motion);
    end();
}

void case_key_at_playhead() {
    begin("playing: A held while paused adds a key at that moment, on the path; its tap carries on; the refusals");
    Sim s;
    fresh_shot(s);
    Shot shot = test_shot3(); // keys at 0, 4 and 8 s
    shot.keys[2].motion = MOTION_LINEAR;
    shot_load(shot);
    told_play(s);
    for (int i = 0; i < 60; ++i) told_tick(s, 25, no_input()); // 1.5 s
    TabOut out = told_tick(s, 16, press(BTN_A));
    CHECK(shot_play_state() == PLAY_PAUSED && out.busy && out.hold_mask == bit(BTN_A), "paused, A isn't SHOT's one hold");
    // Its tap carries on (with no holds while it plays), and a press pauses again.
    out = told_tick(s, 16, tap(BTN_A));
    CHECK(shot_play_state() == PLAY_PLAYING && out.hold_mask == 0, "A's tap didn't carry on");
    told_tick(s, 16, tap(BTN_A));
    CHECK(shot_play_state() == PLAY_PLAYING, "a tap paused a playing shot (only a press does: A has no hold then)");
    told_tick(s, 16, press(BTN_A));
    CHECK(shot_play_state() == PLAY_PAUSED, "A didn't pause again");
    const double t  = shot_play_t();
    const Pose here = cam().pose;
    const int told0 = stub::vista_count();
    // A held: the key goes in at the paused moment with the pose the camera has there, and the playback stops on it.
    out = told_tick(s, 16, held(BTN_A));
    const Shot now = shot_get();
    CHECK(now.count == 4 && shot_current() == 1 && std::fabs(now.keys[1].t - t) < 1e-5 && t > 1.5 && t < 1.7,
          "%u keys, key %d current at %.4f s (paused at %.4f s)", now.count, shot_current() + 1, now.keys[1].t, t);
    CHECK(shot_play_state() == PLAY_NONE && out.play_done && out.stay_on_shot && !out.busy, "the playback didn't stop there");
    CHECK(out.hold_mask == (bit(BTN_A) | bit(BTN_X) | bit(BTN_R3) | bit(BTN_Y)), "SHOT's holds aren't back");
    CHECK(pose_near(key_pose(now.keys[1], s.car), here, 1e-6, 1e-5), "the new key isn't the pose the camera had (%.7f m off)",
          len(key_pose(now.keys[1], s.car).eye - here.eye));
    CHECK(pose_near(shot_eval(now, s.car, t), here, 1e-4, 1e-3), "the shot's path moved at the new key");
    CHECK(now.keys[1].kind == KEY_FOLLOW && now.keys[1].motion == MOTION_SMOOTH && now.keys[2].motion == MOTION_SMOOTH &&
              now.keys[3].motion == MOTION_LINEAR,
          "the new key isn't Smooth, or a key after it lost its own motion");
    CHECK(std::memcmp(&now.keys[0], &shot.keys[0], sizeof(Key)) == 0 && std::memcmp(&now.keys[2], &shot.keys[1], sizeof(Key)) == 0 &&
              std::memcmp(&now.keys[3], &shot.keys[2], sizeof(Key)) == 0,
          "the other keys changed");
    CHECK(stub::pulse_count() == 1 && stub::sound_count(FH2_SOUND_SHUTTER) == 1, "no pulse and shutter for the key");
    // Vista is told once that the shot stopped, where it stopped.
    Told last = told(-1);
    CHECK(stub::vista_count() == told0 + 1 && last.flags == 0 && !last.named && std::fabs(last.at - t) < 1e-4,
          "Vista: %d calls, the last with flags 0x%X at %.4f s", stub::vista_count() - told0, last.flags, last.at);
    for (int i = 0; i < 5; ++i) told_tick(s, 16, no_input());
    CHECK(stub::vista_count() == told0 + 1, "Vista was told more than once that it stopped");
    // The camera stays where it was, on the new key (not MOVED), ready to fly and replace it.
    settle(s);
    CHECK(pose_near(cam().pose, here, 1e-4, 1e-3) && !shot_moved() && cam_at_key(now.keys[1], s.car),
          "the camera left the new key (%.5f m)", len(cam().pose.eye - here.eye));
    // It's a normal add to undo.
    UndoEntry e{};
    CHECK(undo_depth() == 1 && undo_pop(e) && e.what == UNDO_KEY_ADDED && e.a == 2 && e.shot.count == 3, "the add's undo entry");
    // In a segment played in the free form the key is a free one, on the path too.
    shot_load(test_shot3());
    undo_clear();
    Frame f = s.frame(16);
    shot_play(f);
    cam_frame_end(f);
    shot_idle(s, 120, 50.0); // 6 s: between the Follow car key at 4 s and the free one at 8 s
    shot_tick(s, 16, press(BTN_A));
    const Pose there = cam().pose;
    shot_tick(s, 16, held(BTN_A));
    CHECK(shot_get().count == 4 && shot_current() == 2 && shot_get().keys[2].kind == KEY_FREE &&
              pose_near(key_pose(shot_get().keys[2], s.car), there, 1e-6, 1e-5),
          "a key in a free segment: %u keys, kind %d", shot_get().count, shot_get().keys[2].kind);
    // Within 0.1 s of a key: refused with its tip and the ERROR sound; still paused, nothing changed.
    shot_load(test_shot3());
    undo_clear();
    f = s.frame(16);
    shot_play(f);
    cam_frame_end(f);
    shot_idle(s, 81, 50.0); // 4.05 s
    shot_tick(s, 16, press(BTN_A));
    int err       = stub::sound_count(FH2_SOUND_ERROR);
    int pulses    = stub::pulse_count();
    out           = shot_tick(s, 16, held(BTN_A));
    CHECK(std::fabs(shot_play_t() - 4.066) < 1e-6, "paused at %.4f s, not 4.066", shot_play_t());
    CHECK(shot_get().count == 3 && shot_play_state() == PLAY_PAUSED && !out.play_done && out.busy, "a key 0.066 s after key 2 went in");
    CHECK(stub::tip_count(TIP_KEY_HERE) == 1 && stub::tip_last_a(TIP_KEY_HERE) == 0 && stub::sound_count(FH2_SOUND_ERROR) == err + 1 &&
              undo_depth() == 0 && stub::pulse_count() == pulses,
          "the refusal: %d tips, %d ERROR sounds", stub::tip_count(TIP_KEY_HERE), stub::sound_count(FH2_SOUND_ERROR) - err);
    out = shot_tick(s, 16, tap(BTN_A)); // and its tap still carries on
    CHECK(shot_play_state() == PLAY_PLAYING, "after the refusal A's tap didn't carry on");
    shot_idle(s, 2, 20.0);
    shot_tick(s, 16, press(BTN_A)); // paused at 4.122 s: far enough from key 2 now
    shot_tick(s, 16, held(BTN_A));
    CHECK(shot_get().count == 4 && shot_current() == 2 && std::fabs(shot_get().keys[2].t - 4.122) < 1e-4,
          "0.122 s after key 2 the key wasn't added (%u keys, the playhead at %.4f s)", shot_get().count, shot_play_t());
    // 16 keys: the limit's own tip.
    Shot full{};
    for (int i = 0; i < 16; ++i) full.keys[full.count++] = follow_key(i * 3.0f, i * 10.0f, 6, 0.5f, 0, 0, 35);
    shot_load(full);
    f = s.frame(16);
    shot_play(f);
    cam_frame_end(f);
    shot_idle(s, 30, 50.0);
    shot_tick(s, 16, press(BTN_A));
    err = stub::sound_count(FH2_SOUND_ERROR);
    shot_tick(s, 16, held(BTN_A));
    CHECK(shot_get().count == 16 && shot_play_state() == PLAY_PAUSED && stub::tip_count(TIP_KEY_LIMIT) == 1 &&
              stub::sound_count(FH2_SOUND_ERROR) == err + 1,
          "a 17th key at the playhead");
    shot_stop();
    // On a Cut's segment the camera waits on the key before, so that is the pose the new key takes.
    Shot cut = test_shot3();
    cut.keys[1].motion = MOTION_CUT;
    shot_load(cut);
    f = s.frame(16);
    shot_play(f);
    cam_frame_end(f);
    shot_idle(s, 40, 50.0); // 2 s
    shot_tick(s, 16, press(BTN_A));
    shot_tick(s, 16, held(BTN_A));
    const Shot& c = shot_get();
    CHECK(c.count == 4 && pose_near(key_pose(c.keys[1], s.car), key_pose(c.keys[0], s.car), 1e-9, 1e-5) &&
              c.keys[1].motion == MOTION_SMOOTH && c.keys[2].motion == MOTION_CUT,
          "a key on a Cut's segment isn't a Smooth copy of the key before, with the Cut after it");
    end();
}

void case_paused_step() {
    begin("paused: left and right step the playhead 0.1 s (0.5 s held on), within the shot; a key lands on the step");
    Sim s;
    fresh_shot(s);
    const Shot shot = test_shot3(); // keys at 0, 4 and 8 s
    shot_load(shot);
    told_play(s);
    for (int i = 0; i < 60; ++i) told_tick(s, 25, no_input()); // 1.5 s
    told_tick(s, 16, press(BTN_A));
    const double t0 = shot_play_t();
    CHECK(shot_play_state() == PLAY_PAUSED && t0 > 1.5 && t0 < 1.6 && std::fabs(t0 * 10 - std::round(t0 * 10)) > 0.05,
          "paused at %.4f s, which should be between two tenths", t0);
    auto at = [&](double want) { return std::fabs(shot_play_t() - want) < 1e-9; };
    // One step: to the next tenth that way, the camera on the evaluator there, Vista told the new place, still paused.
    TabOut out = told_tick(s, 16, press(BTN_RIGHT));
    CHECK(at(1.6) && shot_play_state() == PLAY_PAUSED && out.busy && out.hold_mask == bit(BTN_A), "right from %.4f s: %.4f s", t0,
          shot_play_t());
    CHECK(pose_near(cam().pose, shot_eval(shot, s.car, 1.6), 1e-9, 1e-9), "the camera isn't on the shot at 1.6 s");
    Told t = told(-1);
    CHECK(t.flags == VISTA_SHOT_PAUSED && std::fabs(t.at - 1.6f) < 1e-6f && t.length == 8.0f, "Vista was told flags 0x%X at %.4f s",
          t.flags, t.at);
    told_tick(s, 16, press(BTN_LEFT));
    told_tick(s, 16, press(BTN_LEFT));
    CHECK(at(1.4) && pose_near(cam().pose, shot_eval(shot, s.car, 1.4), 1e-9, 1e-9) && std::fabs(told(-1).at - 1.4f) < 1e-6f,
          "left twice: %.4f s", shot_play_t());
    // It waits there as long as it's paused, and the shot is as it was: its length doesn't change while paused.
    for (int i = 0; i < 40; ++i) told_tick(s, 25, no_input());
    CHECK(at(1.4) && told(-1).flags == VISTA_SHOT_PAUSED, "the playhead moved by itself while paused (%.4f s)", shot_play_t());
    CHECK(std::memcmp(&shot_get(), &shot, sizeof shot) == 0 && undo_depth() == 0, "stepping changed the shot (or pushed an undo entry)");
    // Held, the d-pad's repeat runs it on: ten repeats of 0.1 s, then 0.5 s a step (to the next half second).
    told_tick(s, 16, press(BTN_RIGHT));
    for (int i = 0; i < 10; ++i) told_tick(s, 150, repeat(BTN_RIGHT));
    CHECK(at(2.5), "a press and ten repeats from 1.4 s: %.4f s, not 2.5", shot_play_t());
    told_tick(s, 150, repeat(BTN_RIGHT));
    told_tick(s, 150, repeat(BTN_RIGHT));
    CHECK(at(3.5), "two repeats more, 0.5 s each: %.4f s, not 3.5", shot_play_t());
    told_tick(s, 16, press(BTN_LEFT)); // a new press is 0.1 s again
    CHECK(at(3.4), "a new press isn't 0.1 s (%.4f s)", shot_play_t());
    // The ends: 0:00 and the shot's length, with the ERROR sound once a press however long it's held.
    int err = stub::sound_count(FH2_SOUND_ERROR);
    told_tick(s, 16, press(BTN_LEFT));
    for (int i = 0; i < 40; ++i) told_tick(s, 150, repeat(BTN_LEFT));
    CHECK(at(0.0) && stub::sound_count(FH2_SOUND_ERROR) == err + 1 && shot_play_state() == PLAY_PAUSED,
          "held left: %.4f s, %d ERROR sounds", shot_play_t(), stub::sound_count(FH2_SOUND_ERROR) - err);
    CHECK(pose_near(cam().pose, key_pose(shot.keys[0], s.car), 1e-9, 1e-9), "at 0:00 the camera isn't on key 1");
    told_tick(s, 16, press(BTN_LEFT));
    CHECK(at(0.0) && stub::sound_count(FH2_SOUND_ERROR) == err + 2, "a second press at 0:00");
    told_tick(s, 16, press(BTN_RIGHT));
    for (int i = 0; i < 40; ++i) told_tick(s, 150, repeat(BTN_RIGHT));
    CHECK(at(8.0) && stub::sound_count(FH2_SOUND_ERROR) == err + 3 && shot_play_state() == PLAY_PAUSED,
          "held right: %.4f s, %d ERROR sounds", shot_play_t(), stub::sound_count(FH2_SOUND_ERROR) - err);
    CHECK(pose_near(cam().pose, key_pose(shot.keys[2], s.car), 1e-9, 1e-9) && told(-1).at == 8.0f && told(-1).flags == VISTA_SHOT_PAUSED,
          "at the end the camera isn't on the last key, or Vista wasn't told");
    // A's tap plays on from where it was stepped to.
    for (int i = 0; i < 30; ++i) told_tick(s, 16, press(BTN_LEFT)); // to 5.0 s
    CHECK(at(5.0), "30 steps back from the end: %.4f s", shot_play_t());
    told_tick(s, 16, tap(BTN_A));
    for (int i = 0; i < 20; ++i) told_tick(s, 25, no_input());
    CHECK(shot_play_state() == PLAY_PLAYING && std::fabs(shot_play_t() - 5.5) < 0.03 && told(-1).flags == VISTA_SHOT_PLAYING,
          "played on to %.4f s, not about 5.5", shot_play_t());
    // While it plays they are shorter and longer, as ever.
    told_tick(s, 0, press(BTN_RIGHT));
    CHECK(std::fabs(shot_length(shot_get()) - 9.0) < 1e-5 && undo_depth() == 1, "playing, right isn't longer (%.3f s)",
          shot_length(shot_get()));
    shot_stop();
    shot_tell(true, 0, nullptr, false);

    // A key at the playhead lands exactly where the player stepped to; within 0.1 s of a key it is refused, and one
    // step on it goes in.
    shot_load(shot);
    undo_clear();
    told_play(s);
    for (int i = 0; i < 100; ++i) told_tick(s, 25, no_input()); // 2.5 s
    told_tick(s, 16, press(BTN_A));
    for (int i = 0; i < 5; ++i) told_tick(s, 16, press(BTN_LEFT));
    CHECK(at(2.1), "five steps back from %.3f s: %.4f s", 2.516, shot_play_t());
    const Pose here = cam().pose;
    out             = told_tick(s, 16, held(BTN_A));
    CHECK(shot_get().count == 4 && shot_current() == 1 && shot_get().keys[1].t == 2.1f && out.play_done && out.stay_on_shot,
          "the key isn't at the stepped place: %u keys, key 2 at %.6f s", shot_get().count, shot_get().keys[1].t);
    CHECK(pose_near(key_pose(shot_get().keys[1], s.car), here, 1e-6, 1e-5), "the key isn't the pose the camera was stepped to");
    shot_load(shot);
    undo_clear();
    told_play(s);
    for (int i = 0; i < 150; ++i) told_tick(s, 25, no_input()); // 3.75 s
    told_tick(s, 16, press(BTN_A));
    for (int i = 0; i < 3; ++i) told_tick(s, 16, press(BTN_RIGHT));
    CHECK(at(4.0), "three steps on from 3.766 s: %.4f s", shot_play_t());
    told_tick(s, 16, held(BTN_A));
    CHECK(shot_get().count == 3 && stub::tip_count(TIP_KEY_HERE) == 1 && shot_play_state() == PLAY_PAUSED, "a key on key 2 went in");
    told_tick(s, 16, press(BTN_RIGHT));
    told_tick(s, 16, held(BTN_A));
    CHECK(shot_get().count == 4 && shot_current() == 2 && shot_get().keys[2].t == 4.1f, "one step on from key 2: %u keys, key 3 at %.6f s",
          shot_get().count, shot_get().keys[2].t);

    // A step across a Cut key is a jump either way: that frame is a cut, and only that one.
    Shot cut = test_shot3();
    cut.keys[1].motion = MOTION_CUT;
    shot_load(cut);
    told_play(s);
    for (int i = 0; i < 158; ++i) told_tick(s, 25, no_input()); // 3.95 s
    told_tick(s, 16, press(BTN_A));
    told_tick(s, 16, press(BTN_LEFT)); // 3.9 s
    CHECK(at(3.9) && !cam().cut && pose_near(cam().pose, key_pose(cut.keys[0], s.car), 1e-9, 1e-9), "before the Cut: %.4f s", shot_play_t());
    told_tick(s, 16, press(BTN_RIGHT)); // 4.0 s: the Cut's own time
    CHECK(at(4.0) && cam().cut && pose_near(cam().pose, key_pose(cut.keys[1], s.car), 1e-4, 1e-3), "the step onto a Cut key isn't a cut");
    told_tick(s, 16, press(BTN_RIGHT));
    CHECK(at(4.1) && !cam().cut, "the step after the Cut is a cut too");
    told_tick(s, 16, press(BTN_LEFT));
    CHECK(at(4.0) && !cam().cut, "back onto the Cut key's time is a cut");
    told_tick(s, 16, press(BTN_LEFT));
    CHECK(at(3.9) && cam().cut && pose_near(cam().pose, key_pose(cut.keys[0], s.car), 1e-9, 1e-9), "the step back across a Cut key isn't a cut");
    // Stepped to the very end and played on: the hold on the last key, then the stop.
    for (int i = 0; i < 4; ++i) told_tick(s, 16, press(BTN_RIGHT));
    for (int i = 0; i < 40; ++i) told_tick(s, 150, repeat(BTN_RIGHT));
    CHECK(at(8.0), "to the end: %.4f s", shot_play_t());
    told_tick(s, 16, tap(BTN_A));
    CHECK(shot_play_state() == PLAY_END_HOLD, "played on from the end: state %d, not the hold", shot_play_state());
    bool done = false;
    for (int i = 0; i < 60 && !done; ++i) done = told_tick(s, 25, no_input()).play_done;
    CHECK(done && shot_play_state() == PLAY_NONE && shot_current() == 2, "the hold at the end didn't stop on the last key");
    end();
}

// =====================================================================================================================
// Focus and aperture (SPEC 26)
// =====================================================================================================================

// The test's own reading of a pose's lens: the distance in focus (a pose "on the car" is the eye's distance to the
// car's target point, never under the nearest focus), and the aperture in stops (off is f/64).
double car_m(const Pose& p, const CarPose& car) { return std::max(len(p.eye - target_point(car)), kFocusMinM); }
double focus_of(const Pose& p, const CarPose& car) { return p.focus > 0 ? p.focus : car_m(p, car); }
double key_focus(const Key& k, const Pose& at, const CarPose& car) {
    return k.focus > 0 ? std::min(std::max(double{k.focus}, kFocusMinM), kFocusMaxM) : car_m(at, car);
}
double key_stops(const Key& k) { return std::log(k.aperture > 0 && k.aperture < 45.0f ? std::max(double{k.aperture}, 0.7) : 64.0); }

void random_lens(std::mt19937& rng, Shot& s) {
    static const float kStops[10] = {1, 1.4f, 2, 2.8f, 4, 5.6f, 8, 11, 16, 22};
    std::uniform_real_distribution<double> u(0.0, 1.0);
    for (uint32_t i = 0; i < s.count; ++i) {
        const double a     = u(rng);
        s.keys[i].aperture = a < 0.3 ? 0.0f : a < 0.7 ? kStops[rng() % 10] : static_cast<float>(std::exp(u(rng) * std::log(22.0)));
        s.keys[i].focus    = u(rng) < 0.4 ? 0.0f : static_cast<float>(std::exp(std::log(0.5) + u(rng) * std::log(1000.0)));
    }
}

void case_lens_evaluator() {
    begin("lens: old shots stay sharp and on the car; focus and aperture pass each key and never leave their two keys' values");
    // A shot made before the lens (every key off and on the car) is off and on the car at every moment.
    std::mt19937 rng(20261110);
    long long samples = 0;
    for (int n = 0; n < 200 && g_ok; ++n) {
        Shot s = random_shot(rng);
        random_motions(rng, s);
        const int end_ms = static_cast<int>(shot_length(s) * 1000.0f) + 20;
        for (int ms = -20; ms <= end_ms && g_ok; ms += 11) {
            const Pose p = shot_eval(s, kCarA, ms / 1000.0);
            ++samples;
            CHECK(p.aperture == 0.0 && p.focus == 0.0, "shot %d at %d ms has aperture %.3f and focus %.3f", n, ms, p.aperture,
                  p.focus);
        }
    }
    // Keys with a lens, every motion: on each key its own values; between two keys never outside them (the aperture
    // in stops with off as f/64 and on only under f/45; the focus with "on the car" as the car's distance that frame).
    double worst = 0;
    for (int n = 0; n < 1500 && g_ok; ++n) {
        Shot s = random_shot(rng);
        random_motions(rng, s);
        random_lens(rng, s);
        const CarPose& car = n & 1 ? kCarB : kCarA;
        for (uint32_t i = 0; i < s.count && g_ok; ++i) {
            const Key& k = s.keys[i];
            const Pose p = shot_eval(s, car, k.t);
            const double want_a = k.aperture > 0 ? k.aperture : 0.0;
            CHECK(std::fabs(p.aperture - want_a) <= 1e-4 * (1.0 + want_a), "shot %d key %u: aperture %.5f, the key's %.5f", n,
                  i + 1, p.aperture, want_a);
            CHECK(std::fabs(std::log(focus_of(p, car) / key_focus(k, p, car))) <= 1e-4, "shot %d key %u: focus %.5f m, the key's %.5f",
                  n, i + 1, focus_of(p, car), key_focus(k, p, car));
        }
        for (uint32_t i = 0; i + 1 < s.count && g_ok; ++i) {
            const Key& k0 = s.keys[i];
            const Key& k1 = s.keys[i + 1];
            const double a_lo = std::min(key_stops(k0), key_stops(k1)), a_hi = std::max(key_stops(k0), key_stops(k1));
            const int ms0 = static_cast<int>(std::ceil(k0.t * 1000.0)), ms1 = static_cast<int>(std::floor(k1.t * 1000.0));
            for (int ms = ms0; ms <= ms1 && g_ok; ms += 3) {
                const Pose p = shot_eval(s, car, ms / 1000.0);
                ++samples;
                if (p.aperture > 0) {
                    const double a = std::log(p.aperture);
                    worst          = std::max(worst, std::max(a_lo - a, a - a_hi));
                    CHECK(p.aperture < 45.0 && a >= a_lo - 2e-4 && a <= a_hi + 2e-4,
                          "shot %d segment %u (motion %d) at %d ms: f/%.4f is outside f/%.4f..f/%.4f", n, i, k1.motion, ms,
                          p.aperture, std::exp(a_lo), std::exp(a_hi));
                } else {
                    CHECK(a_hi >= std::log(45.0) - 2e-4, "shot %d segment %u at %d ms: off between f/%.3f and f/%.3f", n, i, ms,
                          std::exp(a_lo), std::exp(a_hi));
                }
                const double f = std::log(focus_of(p, car));
                const double f0 = std::log(key_focus(k0, p, car)), f1 = std::log(key_focus(k1, p, car));
                worst = std::max(worst, std::max(std::min(f0, f1) - f, f - std::max(f0, f1)));
                CHECK(f >= std::min(f0, f1) - 2e-4 && f <= std::max(f0, f1) + 2e-4,
                      "shot %d segment %u (motion %d) at %d ms: focus %.4f m is outside %.4f..%.4f m", n, i, k1.motion, ms,
                      std::exp(f), std::exp(std::min(f0, f1)), std::exp(std::max(f0, f1)));
                // Two keys on the car stay on the car: nothing fixed is worked out, so it tracks the car exactly.
                if (!(k0.focus > 0) && !(k1.focus > 0)) CHECK(p.focus == 0.0, "shot %d segment %u: on the car to on the car gave %.4f m", n, i, p.focus);
            }
        }
    }
    std::printf("      %lld samples; the furthest a lens value strayed outside its keys was %.2g (in the logarithm)\n",
                samples, worst);
    end();
}

void case_lens_blends() {
    begin("lens: off to f/2.8 opens up smoothly from f/45; on the car to a distance pulls focus; a Cut holds the lens");
    // Two Follow car keys 4 s apart, 6 m and 9 m from the car's vertical; key 2 arrives Linear.
    Shot s = shot_of({follow_key(0, 0, 6, 0.5f, 0, 0, 50), follow_key(4, 60, 9, 0.5f, 0, 0, 50)});
    s.keys[1].motion   = MOTION_LINEAR;
    s.keys[1].aperture = 2.8f;
    s.keys[1].focus    = 3.0f;
    double last = 64.0;
    bool was_on = false, smooth = true;
    double first_on = 0;
    for (int ms = 0; ms <= 4000 && g_ok; ms += 2) {
        const double u    = ms / 4000.0;
        const Pose p      = shot_eval(s, kCarA, ms / 1000.0);
        const double want = std::exp(std::log(64.0) + (std::log(2.8) - std::log(64.0)) * u); // in stops, from f/64
        if (want >= 45.0 + 1e-3) CHECK(p.aperture == 0.0, "at %d ms the aperture is on at f/%.3f, over f/45", ms, p.aperture);
        if (want < 45.0 - 1e-3) {
            CHECK(std::fabs(p.aperture - want) <= 1e-4 * want, "at %d ms the aperture is f/%.5f, not f/%.5f", ms, p.aperture, want);
            if (!was_on) first_on = last = p.aperture;
            was_on = true;
            smooth = smooth && p.aperture <= last + 1e-6 && last / p.aperture < 1.01; // never back, never a jump
            last   = p.aperture;
        }
        // The focus: key 1 is on the car (its distance from this frame's eye), key 2 a fixed 3 m.
        const double car = car_m(p, kCarA);
        const double f   = std::exp(std::log(car) + (std::log(3.0) - std::log(car)) * u);
        CHECK(std::fabs(std::log(focus_of(p, kCarA) / f)) <= 1e-4, "at %d ms the focus is %.5f m, not %.5f m", ms, focus_of(p, kCarA), f);
    }
    CHECK(was_on && first_on > 44.0 && first_on < 45.0 && smooth, "it didn't open up smoothly from just under f/45 (first f/%.3f)",
          first_on);
    // Ease in between a fixed distance and "on the car": e(u) = u^2.
    Shot e = s;
    e.keys[0].focus    = 40.0f;
    e.keys[0].aperture = 4.0f;
    e.keys[1].focus    = 0.0f;
    e.keys[1].motion   = MOTION_EASE_IN;
    for (int ms = 0; ms <= 4000 && g_ok; ms += 5) {
        const double u = ms / 4000.0, w = u * u;
        const Pose p   = shot_eval(e, kCarA, ms / 1000.0);
        const double f = std::exp(std::log(40.0) + (std::log(car_m(p, kCarA)) - std::log(40.0)) * w);
        const double a = std::exp(std::log(4.0) + (std::log(2.8) - std::log(4.0)) * w);
        CHECK(std::fabs(std::log(focus_of(p, kCarA) / f)) <= 1e-4 && std::fabs(p.aperture - a) <= 1e-4 * a,
              "Ease in at %d ms: %.5f m and f/%.5f, not %.5f m and f/%.5f", ms, focus_of(p, kCarA), p.aperture, f, a);
    }
    // A Cut: the lens stays the key before's until the key's time, then it is the key's.
    Shot c = e;
    c.keys[1].motion = MOTION_CUT;
    c.keys[1].focus  = 12.0f;
    const Pose before = shot_eval(c, kCarA, 3.999), at = shot_eval(c, kCarA, 4.0);
    CHECK(before.aperture == 4.0 && before.focus == 40.0 && std::fabs(at.aperture - 2.8) < 1e-6 && at.focus == 12.0,
          "a Cut's lens: f/%.2f at %.1f m before, f/%.2f at %.1f m on the key", before.aperture, before.focus, at.aperture, at.focus);
    // Smooth through three keys: no overshoot past the middle key's wide aperture or near focus.
    Shot m = shot_of({follow_key(0, 0, 6, 0.5f, 0, 0, 50), follow_key(2, 30, 6, 0.5f, 0, 0, 50), follow_key(6, 60, 6, 0.5f, 0, 0, 50)});
    m.keys[0].aperture = 8.0f, m.keys[1].aperture = 1.4f, m.keys[2].aperture = 5.6f;
    m.keys[0].focus = 20.0f, m.keys[1].focus = 2.0f, m.keys[2].focus = 9.0f;
    for (int ms = 0; ms <= 6000 && g_ok; ms += 3) {
        const Pose p = shot_eval(m, kCarA, ms / 1000.0);
        CHECK(p.aperture >= 1.4 - 1e-5 && p.aperture <= 8.0 + 1e-5 && p.focus >= 2.0 - 1e-5 && p.focus <= 20.0 + 1e-4,
              "Smooth at %d ms overshoots: f/%.5f at %.5f m", ms, p.aperture, p.focus);
    }
    end();
}

void case_lens_camera() {
    begin("lens: the camera's focus and aperture, their steps, kept in a key, MOVED, glides and playback");
    Sim s;
    fresh_shot(s);
    CHECK(cam().aperture == 0.0 && cam().focus_m == 0.0 && cam().pose.aperture == 0.0, "the camera doesn't start off and on the car");
    // APERTURE: Off, f/1, f/1.4 ... f/22, stopping at both ends.
    static const double kStops[10] = {1, 1.4, 2, 2.8, 4, 5.6, 8, 11, 16, 22};
    cam_step_aperture(-1);
    CHECK(cam().aperture == 0.0, "left of Off isn't Off");
    for (double want : kStops) {
        cam_step_aperture(+1);
        CHECK(cam().aperture == want, "a step right gave f/%.2f, not f/%.2f", cam().aperture, want);
    }
    cam_step_aperture(+1);
    CHECK(cam().aperture == 22.0, "right of f/22 isn't f/22");
    for (int i = 8; i >= 3; --i) {
        cam_step_aperture(-1);
        CHECK(cam().aperture == kStops[i], "a step left gave f/%.2f, not f/%.2f", cam().aperture, kStops[i]);
    }
    cam_toggle_aperture();
    CHECK(cam().aperture == 0.0, "A didn't turn f/2.8 off");
    cam_toggle_aperture();
    CHECK(cam().aperture == 2.8, "A didn't bring back f/2.8 (f/%.2f)", cam().aperture);
    for (int i = 0; i < 5; ++i) cam_step_aperture(-1);
    CHECK(cam().aperture == 0.0, "left of f/1 isn't Off");
    cam_toggle_aperture();
    CHECK(cam().aperture == 1.0, "A after stepping to Off didn't bring back the last value, f/1");
    cam_step_aperture(+1), cam_step_aperture(+1), cam_step_aperture(+1);
    CHECK(cam().aperture == 2.8, "(harness) not at f/2.8");
    // FOCUS: on the car by default; a step moves it 5 % from the car's distance; A's cam_set_focus(0) puts it back.
    shot_idle(s, 2);
    const double car = cam().dist_m;
    CHECK(car > 1.0 && std::fabs(car - len(cam().pose.eye - target_point(s.car))) < 1e-9, "(harness) no distance to the car");
    cam_step_focus(+1);
    CHECK(std::fabs(cam().focus_m - car * 1.05) < 1e-9, "a step further from on the car gave %.4f m, not %.4f m", cam().focus_m, car * 1.05);
    cam_step_focus(-1), cam_step_focus(-1);
    CHECK(std::fabs(cam().focus_m - car / 1.05) < 1e-9, "two steps nearer gave %.4f m", cam().focus_m);
    for (int i = 0; i < 400; ++i) cam_step_focus(-1);
    CHECK(cam().focus_m == 0.5, "the nearest focus isn't 0.5 m (%.3f)", cam().focus_m);
    for (int i = 0; i < 400; ++i) cam_step_focus(+1);
    CHECK(cam().focus_m == 2000.0, "the furthest focus isn't 2000 m (%.1f)", cam().focus_m);
    cam_set_focus(0.0);
    CHECK(cam().focus_m == 0.0, "the focus isn't back on the car");
    cam_set_focus(4.8);
    // A key keeps them; a different aperture or focus is MOVED; replacing takes the new ones.
    shot_tick(s, 16, press(BTN_A));
    CHECK(shot_get().count == 1 && shot_get().keys[0].aperture == 2.8f && shot_get().keys[0].focus == 4.8f,
          "key 1 keeps f/%.2f at %.2f m", shot_get().keys[0].aperture, shot_get().keys[0].focus);
    shot_idle(s, 2);
    CHECK(!shot_moved(), "MOVED with the camera's lens the key's own");
    cam_step_aperture(+1);
    shot_idle(s, 2);
    CHECK(shot_moved(), "a different aperture isn't MOVED");
    cam_step_aperture(-1);
    shot_idle(s, 2);
    CHECK(!shot_moved(), "back at the key's aperture is still MOVED");
    cam_step_focus(+1);
    shot_idle(s, 2);
    CHECK(shot_moved(), "a different focus isn't MOVED");
    shot_tick(s, 16, held(BTN_A));
    CHECK(std::fabs(shot_get().keys[0].focus - 4.8f * 1.05f) < 1e-4 && !shot_moved(), "replacing didn't keep the new focus");
    // A second key, off and on the car; gliding to a key eases the lens to the key's and ends on it exactly.
    cam_toggle_aperture();
    cam_set_focus(0.0);
    shot_tick(s, 16, tap(BTN_A));
    CHECK(shot_get().count == 2 && shot_get().keys[1].aperture == 0.0f && shot_get().keys[1].focus == 0.0f, "key 2 isn't off and on the car");
    shot_tick(s, 16, press(BTN_LEFT));
    shot_idle(s, 10);
    CHECK(cam().gliding && cam().aperture > 2.8 && cam().aperture < 45.0 && cam().focus_m > 0.0,
          "mid-glide the lens isn't between the keys' (f/%.2f at %.2f m)", cam().aperture, cam().focus_m);
    settle(s);
    CHECK(cam().aperture == 2.8f && std::fabs(cam().focus_m - shot_get().keys[0].focus) < 1e-9 && !shot_moved(),
          "the glide didn't end on key 1's lens (f/%.3f at %.3f m)", cam().aperture, cam().focus_m);
    CHECK(cam().pose.aperture == cam().aperture && cam().pose.focus == cam().focus_m, "the camera's pose doesn't carry its lens");
    // Playback puts the evaluated lens on the camera each frame, and stops on the nearest key's.
    shot_tick(s, 16, press(BTN_Y));
    for (int i = 0; i < 60 && g_ok; ++i) {
        shot_idle(s, 1);
        if (shot_play_state() != PLAY_PLAYING) break;
        const Pose want = shot_eval(shot_get(), s.car, shot_play_t());
        CHECK(std::fabs(cam().aperture - want.aperture) < 1e-9 && std::fabs(cam().focus_m - want.focus) < 1e-9,
              "playing at %.3f s the camera has f/%.4f at %.4f m, the shot f/%.4f at %.4f m", shot_play_t(), cam().aperture,
              cam().focus_m, want.aperture, want.focus);
    }
    shot_tick(s, 16, press(BTN_Y));
    settle(s);
    // Back to the car puts the focus on the car and keeps the aperture; a pose with no lens (a recipe's) turns it off.
    cam_set_focus(30.0);
    if (!(cam().aperture > 0)) cam_toggle_aperture();
    const double kept = cam().aperture;
    cam_back_to_car(s.car);
    shot_idle(s, 2);
    CHECK(cam().focus_m == 0.0 && cam().aperture == kept && kept > 0, "back to the car: f/%.2f at %.2f m", cam().aperture, cam().focus_m);
    cam_glide(look_at(car_point(s.car, V3{3, 1.5, 6}), target_point(s.car), fov_from_mm(35.0)), 0.0);
    shot_idle(s, 1);
    CHECK(cam().aperture == 0.0 && cam().focus_m == 0.0, "a pose without a lens left f/%.2f on", cam().aperture);
    end();
}

// 0.3.4: SAVED's A on a used slot makes that slot the shot (shot_keep with the slot's number), one undo from the shot
// there was; a recipe's keep is as it was.
void case_keep_slot() {
    begin("keep: a saved slot becomes the shot, one undo from the shot there was; a recipe's keep is as it was");
    shot_load(test_shot3());
    undo_clear();
    const Shot mine = shot_get();
    Shot slot       = test_shot3();
    slot.count      = 2; // another shot than the one there is
    CHECK(shot_keep(slot, 4) && shot_get().count == 2 && shot_current() == 1, "the slot's keys are the shot, on its last key");
    UndoEntry e{};
    CHECK(undo_depth() == 1 && undo_pop(e) && e.what == UNDO_SLOT_OPENED && e.a == 4 && e.shot.count == mine.count,
          "its undo entry holds the shot there was, under the slot's number");
    shot_load(mine);
    undo_clear();
    CHECK(shot_keep(slot) && undo_pop(e) && e.what == UNDO_RECIPE_KEPT && e.a == 2, "a recipe's keep is as it was");
    Shot none{};
    undo_clear();
    CHECK(!shot_keep(none, 4) && undo_depth() == 0 && shot_get().count == 2, "a slot with no keys changes nothing");
    end();
}

void case_lens_back_to_shot() {
    begin("lens: back on SHOT the camera set on LENS stays (MOVED), and the key added next keeps it");
    Sim s;
    fresh_shot(s);
    open_lens(s, test_shot3(), 1, LENS_ROLL);
    // Nothing changed on LENS: an ordinary entry, on the key, not MOVED.
    shot_enter(s.frame(16), true);
    settle(s);
    CHECK(!shot_moved(), "back from LENS with nothing changed is MOVED");
    // Roll and aperture changed on LENS: they're still there on SHOT, which shows MOVED; a tap of A keeps them in a key.
    lens_enter(s.frame(16));
    cam_set_roll(7.0);
    cam_step_aperture(+1), cam_step_aperture(+1), cam_step_aperture(+1), cam_step_aperture(+1); // f/2.8
    lens_tick(s, 16, no_input());
    shot_enter(s.frame(16), true);
    shot_idle(s, 2);
    CHECK(shot_moved() && cam().aperture == 2.8 && std::fabs(cam().roll - 7.0) < 0.01,
          "back from LENS the camera lost what was set there (moved %d, f/%.2f, roll %.2f)", shot_moved() ? 1 : 0, cam().aperture,
          cam().roll);
    const int before = shot_get().count;
    shot_tick(s, 16, tap(BTN_A));
    const Shot& now = shot_get();
    bool kept = false;
    for (uint32_t i = 0; i < now.count; ++i) kept = kept || (now.keys[i].aperture == 2.8f && std::fabs(now.keys[i].roll - 7.0f) < 0.01f);
    CHECK(static_cast<int>(now.count) == before + 1 && kept, "the key added after LENS didn't keep f/2.8 and the roll");
    // From any other tab SHOT's entry still glides back to the current key.
    cam_set_roll(-20.0);
    shot_idle(s, 2);
    shot_enter(s.frame(16));
    settle(s);
    CHECK(!shot_moved() && std::fabs(cam().roll - 7.0) < 0.05, "an entry from another tab didn't glide to the key (roll %.2f)",
          cam().roll);
    end();
}

void case_lens_sums() {
    begin("lens: the depth-of-field readout's sums, and what the game is given at most and at least");
    // 50 mm at f/8 focused at 5 m, circle of confusion 0.03 mm: the hyperfocal distance is 10.4667 m.
    const SharpRange a = sharp_range(50.0, 5.0, 8.0);
    CHECK(std::fabs(a.near_m - 3.38937) < 1e-4 && std::fabs(a.far_m - 9.52744) < 1e-4, "50 mm f/8 at 5 m: %.5f to %.5f m", a.near_m,
          a.far_m);
    // 24 mm at f/8 focused at 20 m is past its hyperfocal 2.424 m: sharp to the horizon.
    const SharpRange b = sharp_range(24.0, 20.0, 8.0);
    CHECK(std::fabs(b.near_m - 2.14516) < 1e-4 && std::isinf(b.far_m), "24 mm f/8 at 20 m: %.5f m to %.1f", b.near_m, b.far_m);
    // 200 mm at f/1 focused at 4 m: a sliver.
    const SharpRange c = sharp_range(200.0, 4.0, 1.0);
    CHECK(c.near_m > 3.98 && c.near_m < 4.0 && c.far_m > 4.0 && c.far_m < 4.02, "200 mm f/1 at 4 m: %.5f to %.5f m", c.near_m, c.far_m);
    // The focus is never nearer than 0.5 m or three focal lengths, nor beyond 2000 m; the f-number 0.7 to 64.
    CHECK(focus_written(0.1, 35.0) == 0.5 && focus_written(0.55, 200.0) == 0.6 && focus_written(0.7, 200.0) == 0.7 &&
              focus_written(5000.0, 35.0) == 2000.0 && focus_written(std::nan(""), 35.0) == 0.5 && focus_written(6.2, 35.0) == 6.2,
          "focus_written's limits");
    CHECK(aperture_written(0.1) == 0.7 && aperture_written(100.0) == 64.0 && aperture_written(2.8) == 2.8 &&
              aperture_written(std::nan("")) == 0.7,
          "aperture_written's limits");
    // What a key or the camera keeps: off unless a number under f/45; on the car unless a distance.
    CHECK(lens_aperture(0.0) == 0.0 && lens_aperture(-2.0) == 0.0 && lens_aperture(45.0) == 0.0 && lens_aperture(44.9) == 44.9 &&
              lens_aperture(0.3) == 0.7 && lens_aperture(std::nan("")) == 0.0 && lens_aperture(INFINITY) == 0.0,
          "lens_aperture");
    CHECK(lens_focus(0.0) == 0.0 && lens_focus(-1.0) == 0.0 && lens_focus(0.1) == 0.5 && lens_focus(1e9) == 2000.0 &&
              lens_focus(std::nan("")) == 0.0 && lens_focus(INFINITY) == 0.0 && lens_focus(6.2) == 6.2,
          "lens_focus");
    CHECK(aperture_stops(0.0) == std::log(64.0) && aperture_stops(2.8) == std::log(2.8), "aperture_stops");
    end();
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "-v") == 0) stub::set_echo(true);
    std::printf("shot_test: the evaluator, SHOT, undo, RECIPES and the camera (SPEC 15 c)\n");
    case_no_overshoot();
    case_keys_on_time();
    case_real_time_hitches();
    case_timing_fps();
    case_pause_and_stop();
    case_tell_vista();
    case_shorter_longer();
    case_moved_and_keys(); // first to fly off a key: TIP_STICKS is once per start-up
    case_add();
    case_key_limit();
    case_replace_delete();
    case_play_refusals();
    case_undo();
    case_redo();
    case_roll();
    case_recipe_table();
    case_recipe_poses();
    case_recipe_adjust();
    case_recipes_frame();
    case_round_trips();
    case_zoom();
    case_follow_conversion();
    case_fly();
    case_far();
    case_cut_flag();
    case_old_shots_unchanged(); // 0.2.4
    case_motion_sweep();
    case_motion_curves();
    case_cut();
    case_key_rows();
    case_key_time_motion();
    case_key_at_playhead();
    case_paused_step();
    case_lens_evaluator(); // SPEC 26
    case_lens_blends();
    case_lens_camera();
    case_lens_back_to_shot();
    case_keep_slot();
    case_lens_sums();
    std::printf("%d cases, %d failed\n", g_cases, g_failed);
    return g_failed ? 1 : 0;
}
