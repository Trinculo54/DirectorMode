// Director Mode: the cameras of TAKES (takecam.cpp) over a driven path, without a game (0.3.0; SPEC 27.4).
// Owner: takes. Links takecam.cpp with camera.cpp, shot.cpp and recipes.cpp (the real evaluator, for YOUR SHOT) and
// shot_stubs.cpp. The path is a car's pose a frame, as the game hands it over while a take plays: a start from rest, a
// straight at speed, a 90-degree corner, a hill up and a steeper one down, a hairpin and a stop, at frame times from 3
// to 40 ms with a 160 ms hitch now and then (what the dry runs measured).
// Every case prints one line; the last line is "N cases, M failed", and the exit code is 1 on any failure.
#include "director.hpp"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace dm;

namespace {

int g_cases = 0, g_failed = 0;
bool g_ok = true;
std::string g_name, g_why;

void begin(const char* name) {
    g_name = name;
    g_ok   = true;
    g_why.clear();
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

// A car at `pos` heading `heading_deg`, pitched so its nose rises `slope` metres a metre, at `mps`.
CarPose car_at(V3 pos, double heading_deg, double slope, double mps) {
    CarPose c{};
    c.valid        = true;
    c.pos          = pos;
    const double h = rad(heading_deg);
    c.row[2]       = norm(V3{std::sin(h), slope, std::cos(h)});
    c.row[0]       = norm(cross(kUp, c.row[2]));
    c.row[1]       = cross(c.row[2], c.row[0]);
    c.vel          = c.row[2] * mps;
    c.speed_mps    = mps;
    make_level_frame(c);
    return c;
}

// The path: what the car does at each moment (its speed, how fast it turns, the road's slope), integrated a frame at a
// time, so the car's pose changes exactly as far as its speed carries it.
struct Step {
    double t, dt;
    CarPose car;
};
struct Leg {
    double secs, mps0, mps1, turn_dps, slope; // speed from mps0 to mps1 over the leg; degrees a second; rise per metre
};
const Leg kLegs[] = {
    {3.0, 0, 30, 0, 0},      // off the line
    {4.0, 30, 70, 0, 0},     // a straight, up to 252 km/h
    {2.0, 70, 25, 0, 0},     // braking
    {1.5, 25, 25, 60, 0},    // a 90-degree right
    {3.0, 25, 40, 0, 0.10},  // uphill
    {3.0, 40, 45, 0, -0.20}, // over the top and steeply down
    {2.0, 45, 15, 0, 0},     // braking for the hairpin
    {2.25, 15, 15, -80, 0},  // 180 degrees left
    {3.0, 15, 0, 0, 0},      // to a stop
    {2.0, 0, 0, 0, 0},       // standing
};
constexpr double kMaxTurnRad = 80.0 * kPi / 180.0; // the path's fastest turn, radians a second

std::vector<Step> drive(uint32_t seed, double fixed_dt = 0) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> frame(0.003, 0.040);
    std::vector<Step> out;
    V3 pos{1017.3, 136.4, -1799.9};
    double heading = 30.0, t = 0, slope = 0;
    for (const Leg& l : kLegs) {
        for (double u = 0; u < l.secs;) {
            double dt = fixed_dt > 0 ? fixed_dt : (rng() % 97 == 0 ? 0.160 : frame(rng));
            if (u + dt > l.secs) dt = l.secs - u;
            if (dt < 1e-6) break;
            const double mps = l.mps0 + (l.mps1 - l.mps0) * ((u + dt) / l.secs);
            heading += l.turn_dps * dt;
            slope += (l.slope - slope) * std::min(1.0, dt / 0.3); // the car's pitch follows the road in a third of a second
            const CarPose c = car_at(pos, heading, slope, mps);
            pos             = pos + c.row[2] * (mps * dt);
            u += dt;
            t += dt;
            out.push_back(Step{t, dt, car_at(pos, heading, slope, mps)});
        }
    }
    return out;
}

bool pose_sound(const Pose& p) {
    return finite3(p.eye) && finite3(p.fwd) && finite3(p.up) && std::isfinite(p.fov) && std::fabs(len(p.fwd) - 1) < 1e-6 &&
           std::fabs(len(p.up) - 1) < 1e-6 && std::fabs(dot(p.fwd, p.up)) < 1e-6 && p.fov > 0.05 && p.fov < 2.5;
}

Shot orbit_shot() { // the ORBIT recipe: three Follow car keys over 8 s
    Shot s{};
    RecipeAdjust a{};
    a.radius_scale = 1.0;
    recipe_keys(recipe(GROUP_MOVES, 0), a, s);
    return s;
}

const int kRigs[] = {TSTYLE_CHASE, TSTYLE_LOW_CHASE, TSTYLE_HELICOPTER, TSTYLE_ORBIT};
const char* const kRigNames[] = {"Chase", "Low chase", "Helicopter", "Orbit"};
// How far each rig's eye is from the car at most (its lever arm when the heading turns), in metres.
const double kArm[] = {8.5, 5.4, 45.0, 7.5};
// ... and how fast it may move against the car: the arm times the fastest the lagged heading can turn (never faster
// than the car's own fastest turn; the orbit adds its own 18 degrees a second), plus the slope and speed terms' drift.
const double kDrift[] = {8.5 * kMaxTurnRad + 8.0, 5.4 * kMaxTurnRad + 6.0, 45.0 * kMaxTurnRad + 1.0,
                         7.5 * (kMaxTurnRad + 18.0 * kPi / 180.0) + 1.0};

void test_path() {
    begin("every camera over a driven path: a sound pose each frame, and no jump beyond the car's own movement and its lag");
    const Shot shot = orbit_shot();
    for (uint32_t seed = 1; seed <= 5; ++seed) {
        const std::vector<Step> path = drive(seed);
        CHECK(path.size() > 800, "the path has %zu frames", path.size());
        for (int r = 0; r < 4; ++r) {
            TakeCamState st{};
            Pose prev{};
            V3 prev_car{};
            bool have = false;
            for (const Step& s : path) {
                Pose p{};
                CHECK(take_cam_pose(kRigs[r], st, s.car, shot, s.t, s.dt, p), "%s gave no pose at %.2f s", kRigNames[r], s.t);
                CHECK(pose_sound(p), "%s's pose at %.2f s isn't sound", kRigNames[r], s.t);
                const double away = len(p.eye - s.car.pos);
                CHECK(away < kArm[r] * 1.4 + 30.0 * (r == 2), "%s is %.1f m from the car at %.2f s", kRigNames[r], away, s.t);
                if (have) {
                    const double moved = len(p.eye - prev.eye), car = len(s.car.pos - prev_car);
                    CHECK(moved <= car + kDrift[r] * s.dt + 1e-6,
                          "%s jumped %.3f m in a %.0f ms frame at %.2f s (the car moved %.3f m)", kRigNames[r], moved,
                          s.dt * 1000, s.t, car);
                }
                prev     = p;
                prev_car = s.car.pos;
                have     = true;
            }
        }
    }
    end();
}

void test_your_shot() {
    begin("YOUR SHOT is the evaluator round the car as it is each frame, once, then held on its last key");
    const Shot shot                = orbit_shot();
    const double L                 = shot_length(shot);
    const std::vector<Step> path = drive(7);
    TakeCamState st{};
    int after = 0;
    for (const Step& s : path) {
        Pose p{};
        CHECK(take_cam_pose(TSTYLE_YOUR_SHOT, st, s.car, shot, s.t, s.dt, p), "no pose at %.2f s", s.t);
        const Pose want = shot_eval(shot, s.car, s.t);
        CHECK(std::memcmp(&p, &want, sizeof p) == 0, "at %.2f s it isn't shot_eval's pose", s.t);
        if (s.t > L) {
            const Pose held = shot_eval(shot, s.car, L);
            CHECK(std::memcmp(&p, &held, sizeof p) == 0, "past the shot's %.1f s it isn't held on the last key", L);
            ++after;
        }
    }
    CHECK(L > 2 && after > 100, "the path outlasts the shot (%.1f s, %d frames after it)", L, after);
    Shot one{};
    one.count = 1;
    Pose p{V3{1, 2, 3}, V3{0, 0, 1}, kUp, 0.5};
    const Pose was = p;
    CHECK(!take_cam_pose(TSTYLE_YOUR_SHOT, st, path[0].car, one, 0, 0.016, p) && std::memcmp(&p, &was, sizeof p) == 0,
          "with fewer than 2 keys it gives no pose and leaves the camera alone");
    end();
}

void test_numbers() {
    begin("each rig's place and lens: Chase, Low chase, Helicopter, Orbit");
    const Shot none{};
    struct Want {
        int style;
        double back0, back1, height, look_ahead, look_up, mm;
    };
    const Want w[] = {{TSTYLE_CHASE, 6.5, 8.5, 2.0, 3.0, 1.0, 28},
                      {TSTYLE_LOW_CHASE, 4.2, 5.4, 0.55, 3.0, 0.6, 24},
                      {TSTYLE_HELICOPTER, 45.0, 45.0, 28.0, 0.0, 0.5, 85}};
    for (const Want& x : w) {
        for (int fast = 0; fast < 2; ++fast) {
            const CarPose c = car_at(V3{100, 50, 200}, 40.0, 0, fast ? 90.0 : 0.0); // 324 km/h: as far back as it goes
            TakeCamState st{};
            Pose p{};
            for (int i = 0; i < 600; ++i) take_cam_pose(x.style, st, c, none, i / 60.0, 1 / 60.0, p);
            const V3 l    = car_local(c, p.eye);
            const double b = fast ? x.back1 : x.back0;
            CHECK(std::fabs(l.z + b) < 1e-6 && std::fabs(l.x) < 1e-6 && std::fabs(l.y - x.height) < 1e-9,
                  "%s at %s is at (%.3f, %.3f, %.3f) in the car's frame, not %.2f m behind and %.2f m up",
                  kTakeStyleNames[x.style], fast ? "speed" : "rest", l.x, l.y, l.z, b, x.height);
            const V3 want = norm(car_point(c, V3{0, x.look_up, x.look_ahead}) - p.eye);
            CHECK(len(p.fwd - want) < 1e-9, "%s doesn't look at the point %.1f m ahead of the car", kTakeStyleNames[x.style],
                  x.look_ahead);
            CHECK(std::fabs(mm_from_fov(p.fov) - x.mm) < 1e-9, "%s's lens is %.1f mm", kTakeStyleNames[x.style],
                  mm_from_fov(p.fov));
        }
    }
    // Orbit: 7.5 m out, 1.2 m up, 35 mm, looking at the car's middle; a turn in 20 s on the take's time, clockwise.
    const CarPose c = car_at(V3{100, 50, 200}, 0.0, 0, 0);
    TakeCamState st{};
    Pose p0{}, p5{}, p20{}, again{};
    take_cam_pose(TSTYLE_ORBIT, st, c, none, 0.0, 0.016, p0);
    take_cam_pose(TSTYLE_ORBIT, st, c, none, 5.0, 0.016, p5);
    take_cam_pose(TSTYLE_ORBIT, st, c, none, 20.0, 0.016, p20);
    take_cam_pose(TSTYLE_ORBIT, st, c, none, 5.0, 0.016, again);
    const V3 l0 = car_local(c, p0.eye), l5 = car_local(c, p5.eye);
    CHECK(std::fabs(l0.x) < 1e-9 && std::fabs(l0.z - 7.5) < 1e-9 && std::fabs(l0.y - 1.2) < 1e-9,
          "Orbit starts in front of the car, 7.5 m out and 1.2 m up (%.3f, %.3f, %.3f)", l0.x, l0.y, l0.z);
    CHECK(std::fabs(l5.x - 7.5) < 1e-9 && std::fabs(l5.z) < 1e-9, "after 5 s it is at the car's right side");
    CHECK(len(p20.eye - p0.eye) < 1e-9, "after 20 s it has gone round once");
    CHECK(len(again.eye - p5.eye) < 1e-12, "it is a function of the take's time: a pause holds it, a skip moves it");
    CHECK(std::fabs(mm_from_fov(p0.fov) - 35) < 1e-9 && len(p0.fwd - norm(c.pos + kUp * 0.6 - p0.eye)) < 1e-9,
          "Orbit looks at the car's middle through 35 mm");
    end();
}

void test_lag() {
    begin("the heading lags the car's: a quarter of a second for the chase cameras, a second and a half for the helicopter");
    const Shot none{};
    const struct {
        int style;
        double lag, arm;
    } w[] = {{TSTYLE_CHASE, 0.25, 6.5}, {TSTYLE_LOW_CHASE, 0.25, 4.2}, {TSTYLE_HELICOPTER, 1.5, 45.0}, {TSTYLE_ORBIT, 0.5, 7.5}};
    for (const auto& x : w) {
        const CarPose before = car_at(V3{0, 0, 0}, 0.0, 0, 0), turned = car_at(V3{0, 0, 0}, 90.0, 0, 0);
        TakeCamState st{};
        Pose p{}, q{};
        take_cam_pose(x.style, st, before, none, 0, 1 / 60.0, p);
        // The car's heading steps 90 degrees in one frame (a spin, a tap from traffic): the camera moves a little.
        take_cam_pose(x.style, st, turned, none, 0, 1 / 60.0, q);
        const double step = len(q.eye - p.eye), unlagged = x.arm * std::sqrt(2.0);
        CHECK(step < 1.0 && step < unlagged * 0.1, "%s moved %.2f m in the frame the car turned 90 degrees",
              kTakeStyleNames[x.style], step);
        // ... and is 63 % of the way round after its lag.
        const int frames = static_cast<int>((x.lag - 1 / 60.0) * 240.0 + 0.5); // the first frame was a 60th
        for (int i = 0; i < frames; ++i) take_cam_pose(x.style, st, turned, none, 0, 1 / 240.0, q);
        CHECK(std::fabs(st.heading - 90.0 * (1.0 - std::exp(-1.0))) < 1.5, "%s's heading is %.1f degrees after %.2f s",
              kTakeStyleNames[x.style], st.heading, x.lag);
        for (int i = 0; i < 240 * 20; ++i) take_cam_pose(x.style, st, turned, none, 0, 1 / 240.0, q);
        CHECK(std::fabs(wrap180(st.heading - 90.0)) < 1e-3, "%s comes all the way round in the end", kTakeStyleNames[x.style]);
    }
    // The short way round: from 170 to -170 degrees is 20 degrees, not 340.
    TakeCamState st{};
    Pose p{};
    take_cam_pose(TSTYLE_CHASE, st, car_at(V3{0, 0, 0}, 170.0, 0, 0), none, 0, 0.016, p);
    double worst = 0;
    for (int i = 0; i < 600; ++i) {
        take_cam_pose(TSTYLE_CHASE, st, car_at(V3{0, 0, 0}, -170.0, 0, 0), none, 0, 0.016, p);
        worst = std::max(worst, std::fabs(wrap180(st.heading - 180.0)));
    }
    CHECK(worst <= 10.0 + 1e-9 && std::fabs(wrap180(st.heading + 170.0)) < 1e-3, "it turns the short way (%.1f degrees off 180 at most)", worst);
    // A new take, a skip, a jump: the state started afresh is on the car at once.
    TakeCamState fresh{};
    take_cam_pose(TSTYLE_HELICOPTER, fresh, car_at(V3{0, 0, 0}, 123.0, 0, 50), none, 0, 0.016, p);
    CHECK(fresh.on && std::fabs(fresh.heading - 123.0) < 1e-9 && fresh.speed == 50.0,
          "a fresh state takes the car's heading and speed as they are");
    end();
}

void test_slope_and_rate() {
    begin("the chase cameras follow the road's slope; the same path at 30 and 240 frames a second gives the same picture");
    const Shot none{};
    // Going down a 20 % hill at 20 m/s: the road 4.2 m behind is 0.84 m higher than under the car.
    const CarPose down = car_at(V3{0, 100, 0}, 0.0, -0.20, 20.0), flat = car_at(V3{0, 100, 0}, 0.0, 0, 20.0);
    for (int style : {TSTYLE_CHASE, TSTYLE_LOW_CHASE}) {
        TakeCamState a{}, b{};
        Pose pd{}, pf{};
        for (int i = 0; i < 300; ++i) {
            take_cam_pose(style, a, down, none, 0, 1 / 60.0, pd);
            take_cam_pose(style, b, flat, none, 0, 1 / 60.0, pf);
        }
        const double back = -car_local(flat, pf.eye).z;
        CHECK(std::fabs((pd.eye.y - pf.eye.y) - 0.20 * back) < 1e-6, "%s is %.2f m higher behind a car going downhill, not %.2f",
              kTakeStyleNames[style], pd.eye.y - pf.eye.y, 0.20 * back);
        CHECK(pd.eye.y - down.pos.y > 0.5, "%s stays above the road behind the car", kTakeStyleNames[style]);
    }
    TakeCamState a{}, b{};
    Pose pd{}, pf{};
    take_cam_pose(TSTYLE_HELICOPTER, a, down, none, 0, 1 / 60.0, pd);
    take_cam_pose(TSTYLE_HELICOPTER, b, flat, none, 0, 1 / 60.0, pf);
    CHECK(pd.eye.y == pf.eye.y, "the helicopter keeps its height");
    // Frame-rate independence: the lags are in seconds, not frames.
    const std::vector<Step> slow = drive(1, 1 / 30.0), fast = drive(1, 1 / 240.0);
    for (int r = 0; r < 4; ++r) {
        TakeCamState s1{}, s2{};
        Pose p1{}, p2{};
        std::size_t j = 0;
        double worst  = 0;
        for (const Step& s : slow) {
            take_cam_pose(kRigs[r], s1, s.car, none, s.t, s.dt, p1);
            for (; j < fast.size() && fast[j].t <= s.t + 1e-9; ++j) take_cam_pose(kRigs[r], s2, fast[j].car, none, fast[j].t, fast[j].dt, p2);
            // against the car each run saw: the two paths differ by their own integration step
            const double d = len((p1.eye - s.car.pos) - (p2.eye - fast[j ? j - 1 : 0].car.pos));
            if (s.t > 0.5) worst = std::max(worst, d);
        }
        CHECK(worst < kArm[r] * 0.06, "%s at 30 and at 240 frames a second differ by %.2f m at most", kRigNames[r], worst);
    }
    end();
}

void test_refusals() {
    begin("FREE and a car that can't be read give no pose and leave the camera alone");
    const Shot shot = orbit_shot();
    const CarPose c = car_at(V3{0, 0, 0}, 0, 0, 10);
    TakeCamState st{};
    Pose p{V3{1, 2, 3}, V3{0, 0, 1}, kUp, 0.5};
    const Pose was = p;
    CHECK(!take_cam_pose(TSTYLE_FREE, st, c, shot, 1, 0.016, p) && std::memcmp(&p, &was, sizeof p) == 0 && !st.on,
          "FREE is the sticks': no pose, no state");
    CHECK(!take_cam_pose(TSTYLE_COUNT, st, c, shot, 1, 0.016, p) && !take_cam_pose(-1, st, c, shot, 1, 0.016, p),
          "a style that doesn't exist gives no pose");
    CarPose bad = c;
    bad.pos.x   = std::nan("");
    for (int style = 0; style < TSTYLE_COUNT; ++style)
        CHECK(!take_cam_pose(style, st, bad, shot, 1, 0.016, p) && std::memcmp(&p, &was, sizeof p) == 0,
              "%s gave a pose for a car with no place", kTakeStyleNames[style]);
    // A frame time that isn't one (0, negative, not a number, a second) still gives a sound pose.
    for (double dt : {0.0, -1.0, std::nan(""), 1.0}) {
        Pose q{};
        CHECK(take_cam_pose(TSTYLE_CHASE, st, c, shot, 1, dt, q) && pose_sound(q), "Chase with a frame of %g s", dt);
    }
    // A car pointing straight up (rolled onto its tail) has no heading to speak of: still a sound pose.
    CarPose up = c;
    up.row[2]  = V3{0, 1, 0};
    make_level_frame(up);
    TakeCamState s2{};
    for (int r = 0; r < 4; ++r) {
        Pose q{};
        CHECK(take_cam_pose(kRigs[r], s2, up, shot, 1, 0.016, q) && pose_sound(q), "%s with the car on its tail", kRigNames[r]);
    }
    end();
}

} // namespace

int main() {
    std::printf("Director Mode takecam_test: the cameras of TAKES over a driven path (SPEC 27.4).\n");
    test_path();
    test_your_shot();
    test_numbers();
    test_lag();
    test_slope_and_rate();
    test_refusals();
    std::printf("%d cases, %d failed\n", g_cases, g_failed);
    return g_failed ? 1 : 0;
}
