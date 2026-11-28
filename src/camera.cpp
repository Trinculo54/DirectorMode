// Director Mode: the camera: free fly, Follow car, glides, zoom, back to the car, the far warning; key_pose, cam_key.
// Owner: camera (SPEC.txt section 17). What it does: SPEC.txt sections 7.1-7.4. Every declaration it shares is in
// director.hpp.
//
// Everything here runs on the game thread, inside the director's frame (SPEC 4.1). Nothing here reads or writes game
// memory: the camera is a pose the session hands to ops_set_pose each tick, and the override in hooks\camera.inc
// builds the game's view from it (CamProbe camera.md 3.1.4). So there is no SEH and no byte check in this file.
//
// Conventions (SPEC 7.1, director.hpp section 2): the world is left-handed with Y up; a car's level frame is x right,
// y up, z forward. Yaw 0 looks along z and grows to the right; pitch grows upwards; there is no roll. An azimuth
// round the car grows clockwise seen from above (0 in front, 90 on its right). FOV is vertical, in radians, and
// focal lengths are mm on a 24 mm high frame.
//
// The camera is in one of two forms at any time:
//   Follow car  an orbit round the target point T (the car's position + TargetHeight up): azimuth, radius (the
//               horizontal distance from the vertical through T), height above T, and the frame angles (how far the
//               look is turned right of and up from T). Rebuilt round the car every tick, so it moves with the car.
//   Free        an eye in the world and a world yaw and pitch. It stays put when the car moves.
// Glides run in the car's level frame and are rebuilt round this tick's car, so a glide to a key lands on the key
// even if the car has crept since the glide began. A glide of 0 s is a cut (that is how recipes.cpp and shot.cpp
// ask for one: a move's loop restarting, a shot starting to play).
#include "director.hpp"

#include <algorithm>
#include <cmath>

namespace dm {
namespace {

// ---- the numbers of SPEC 7.3 ---------------------------------------------------------------------------------------

constexpr double kZoomStops[] = {14, 18, 24, 28, 35, 50, 70, 85, 105, 135, 200}; // mm, the d-pad's stops (7.3.5)
constexpr int kZoomStopCount  = static_cast<int>(sizeof kZoomStops / sizeof kZoomStops[0]);
constexpr double kOnStopMm    = 0.05; // a focal length this close to a stop is on it

constexpr double kFreeMove[3]   = {1.5, 5.0, 15.0}; // m/s at full stick: Slow, Normal, Fast (7.3.1)
constexpr double kFreeTurn[3]   = {0.5, 1.0, 1.5};  // turning factors: Slow, Normal, Fast
constexpr double kFreeYawRate   = 90.0;             // degrees a second at full stick
constexpr double kFreePitchRate = 60.0;
constexpr double kFreePitchMax  = 85.0;             // free pitch is held within +/-85 degrees
constexpr double kKeyFast       = 3.0;              // keyboard Shift
constexpr double kRollRate = 30.0; // 1.0: degrees a second while [ or ] is held
constexpr double kKeyPrecise    = 0.3;              // keyboard Ctrl

constexpr double kFollowRate[3] = {0.4, 1.0, 2.5}; // Follow car's factors: Slow, Normal, Fast (7.3.2)
constexpr double kOrbitRate     = 60.0;            // degrees of azimuth a second
constexpr double kRadiusRate    = 0.8;             // radius x exp(-ly * 0.8 * dt)
constexpr double kHeightRate    = 2.0;             // metres a second
constexpr double kFrameRate     = 40.0;            // frame angles, degrees a second
constexpr double kFrameMax      = 25.0;            // frame angles are held within +/-25 degrees
constexpr double kMinRadius     = 1.5;             // Follow car's closest

constexpr double kFeelTau[3] = {0.25, 0.12, 0.04}; // Camera feel: Smooth, Normal, Snappy (7.3.3), seconds

constexpr double kOrbitPitchMax = 89.0; // the look of an orbit never goes quite vertical (the view needs a right axis)
constexpr double kClampGlideS   = 0.3;  // Follow turned on with the frame angles beyond their limits (7.3.2)
constexpr double kOpenZoomS     = 0.15; // the opening's FOV rounded to a whole mm, eased

constexpr double kBackAz = 180.0, kBackRadius = 6.5, kBackHeight = 1.0; // hold R3 (7.3.6)

constexpr uint64_t kFarHoldMs = 2000; // over FarWarningM this long before the warning shows (7.3.7)
constexpr double kFarClear    = 0.9;  // and it clears under 90 % of it

// SPEC 26: LENS's aperture stops (left of the first is Off), its first value from Off, and its focus step.
constexpr double kApertureStops[] = {1, 1.4, 2, 2.8, 4, 5.6, 8, 11, 16, 22};
constexpr int kApertureStopCount  = static_cast<int>(sizeof kApertureStops / sizeof kApertureStops[0]);
constexpr double kApertureFirst   = 4.0;  // what A turns on before any other value was chosen
constexpr double kFocusStep       = 1.05; // one press: 5 % further (or nearer)

// ---- small maths -----------------------------------------------------------------------------------------------------

double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Into -180..180.
double wrap180(double a) {
    if (!std::isfinite(a)) return 0;
    a = std::fmod(a + 180.0, 360.0);
    if (a < 0) a += 360.0;
    return a - 180.0;
}
double unwrap_near(double a, double ref) { return ref + wrap180(a - ref); }

// A value that may move back inside its limits but not further out (so a key or a recipe beyond a stick's limit
// never jumps onto the limit when the stick touches it).
double soft_clamp(double v, double old, double lo, double hi) {
    if (v > hi) v = std::max(hi, std::min(v, old));
    if (v < lo) v = std::min(lo, std::max(v, old));
    return v;
}

double smootherstep(double u) {
    u = clampd(u, 0, 1);
    return u * u * u * (u * (6.0 * u - 15.0) + 10.0);
}

V3 dir_from(double yaw_deg, double pitch_deg) {
    const double y = rad(yaw_deg), p = rad(pitch_deg);
    return {std::sin(y) * std::cos(p), std::sin(p), std::cos(y) * std::cos(p)};
}
void yaw_pitch_of(V3 d, double& yaw_deg, double& pitch_deg) {
    d         = norm(d);
    yaw_deg   = deg(std::atan2(d.x, d.z));
    pitch_deg = deg(std::asin(clampd(d.y, -1, 1)));
}

// A level camera looking along `dir` (no roll; look_at's fallback when it looks straight up or down).
Pose pose_dir(V3 eye, V3 dir, double fov) {
    Pose p{eye, norm(dir), kUp, fov};
    V3 r = cross(kUp, p.fwd);
    if (len(r) < 1e-6) r = cross(V3{0, 0, 1}, p.fwd);
    p.up = cross(p.fwd, norm(r));
    return p;
}

bool pose_ok(const Pose& p) {
    return finite3(p.eye) && finite3(p.fwd) && finite3(p.up) && std::isfinite(p.fov) && len(p.fwd) > 0.5 &&
           p.fov > 0 && p.fov < 3.0;
}

double clamp_mm(double mm) { return std::isfinite(mm) ? clampd(mm, kMinMm, kMaxMm) : kNormalMm; }

// ---- the ini's numbers, guarded (store.cpp reads them; a bad value never breaks the camera) -------------------------

double target_height() {
    const double v = settings().target_height;
    return std::isfinite(v) ? v : 0.6;
}
double far_warning_m() {
    const double v = settings().far_warning_m;
    return std::isfinite(v) && v > 1 ? v : 500.0;
}
double far_limit_m() {
    const double v = settings().far_limit_m;
    const double w = far_warning_m();
    return std::isfinite(v) && v > w ? v : std::max(3000.0, w * 1.5);
}
double look_speed() {
    const double v = settings().look_speed;
    return std::isfinite(v) ? clampd(v, 0.25, 4.0) : 1.0;
}
int feel_now() {
    const int f = live_feel().load(std::memory_order_relaxed);
    return f >= FEEL_SMOOTH && f <= FEEL_SNAPPY ? f : FEEL_SMOOTH;
}

// ---- the orbit (Follow car's form) -----------------------------------------------------------------------------------

struct Orbit {
    double az, r, h, fy, fp; // degrees, metres, metres, degrees, degrees
};

V3 orbit_eye_local(const Orbit& o) {
    const double a = rad(o.az);
    return {o.r * std::sin(a), o.h + target_height(), o.r * std::cos(a)};
}
// The look: the direction from the eye to T (yaw az + 180, pitch atan2(-h, r)), turned by the frame angles.
V3 orbit_dir_local(const Orbit& o) {
    const double yaw0 = o.az + 180.0, pitch0 = deg(std::atan2(-o.h, o.r));
    return dir_from(yaw0 + o.fy, clampd(pitch0 + o.fp, -kOrbitPitchMax, kOrbitPitchMax));
}
// The inverse, in the car's frame: the azimuth unwrapped to within 180 degrees of ref_az.
Orbit orbit_from_local(V3 e, V3 d, double ref_az) {
    Orbit o{};
    o.r  = std::hypot(e.x, e.z);
    o.az = o.r > 1e-9 ? unwrap_near(deg(std::atan2(e.x, e.z)), ref_az) : ref_az;
    o.h  = e.y - target_height();
    double yl = 0, pl = 0;
    yaw_pitch_of(d, yl, pl);
    const double yaw0 = o.az + 180.0, pitch0 = deg(std::atan2(-o.h, o.r));
    o.fy = wrap180(yl - yaw0);
    o.fp = pl - pitch0;
    return o;
}

// ---- the car ------------------------------------------------------------------------------------------------------------

// The car as the camera uses it: a usable level frame even before the first good read (then at the origin, facing +z).
CarPose sane_car(const CarPose& c) {
    CarPose s = c;
    if (!finite3(s.pos)) s.pos = V3{0, 0, 0};
    const bool frame_ok = finite3(s.lfwd) && finite3(s.lright) && std::fabs(len(s.lfwd) - 1.0) < 1e-3 &&
                          std::fabs(len(s.lright) - 1.0) < 1e-3 && std::fabs(s.lfwd.y) < 1e-6;
    if (!frame_ok) {
        if (!finite3(s.row[2])) s.row[2] = V3{0, 0, 1};
        make_level_frame(s);
    }
    return s;
}

Pose orbit_pose(const Orbit& o, const CarPose& c, double mm) {
    return pose_dir(car_point(c, orbit_eye_local(o)), car_dir(c, orbit_dir_local(o)), fov_from_mm(clamp_mm(mm)));
}
Orbit orbit_of_pose(const Pose& p, const CarPose& c, double ref_az) {
    return orbit_from_local(car_local(c, p.eye), car_local_dir(c, p.fwd), ref_az);
}

// ---- the state ------------------------------------------------------------------------------------------------------------

struct Free {
    V3 eye;            // world
    double yaw, pitch; // world, degrees
};

struct Glide {
    bool on;
    double t, dur;     // seconds
    bool orbit_path;   // Follow to Follow: along azimuth, radius, height and the frame angles
    Orbit o0, o1;      // the orbit path's ends (o1's azimuth unwrapped to within 180 of o0's)
    V3 e0, e1, d0, d1; // the straight path's ends: eye and look in the car's frame
    double lmm0, lmm1; // ln mm at the ends
    double r0, r1;     // 1.0: the roll at the ends, degrees
    double a0, a1;     // SPEC 26: the aperture at the ends (0 off): eased in stops
    double f0, f1;     // SPEC 26: the focus at the ends (0 on the car): eased in the logarithm of its distance
    bool mm_on;        // false once a zoom took the focal length over
    bool end_follow;   // the camera's form at the end
    Orbit end_orbit;   // Follow's state at the end (a key's own, unwrapped, azimuth)
};

struct Zoom {
    bool on;
    double t, dur, from, to; // seconds; mm
};

CamState g_cam{};
Free g_free{};
Glide g_glide{};
Zoom g_zoom{};
CarPose g_car{};
bool g_put         = false; // a pose was put (or cut to) this tick: cam_frame_end keeps it as it is
bool g_cut_pending = false; // the next cam_frame_end reports a cut
double g_sm[6]     = {};    // the smoothed sticks: lx, ly, rx, ry, lt, rt (Camera feel, 7.3.3)
bool g_far_timing  = false;
uint64_t g_far_since = 0;
Pose g_last_good{};
bool g_have_good  = false;
bool g_bad_logged = false;
double g_last_aperture = kApertureFirst; // SPEC 26: what LENS's A turns back on (kept for the launch)

// SPEC 26: a pose carries the camera's focus and aperture wherever it leaves this file (cam().pose, a key's pose), so
// that putting it back (cam_put, cam_glide) keeps them, as it keeps the zoom.
Pose with_lens(Pose p) {
    p.focus    = g_cam.focus_m;
    p.aperture = g_cam.aperture;
    return p;
}

Orbit orbit_state() { return {g_cam.azimuth, g_cam.radius, g_cam.height, g_cam.frame_yaw, g_cam.frame_pitch}; }
void set_orbit_state(const Orbit& o) {
    g_cam.azimuth     = o.az;
    g_cam.radius      = o.r;
    g_cam.height      = o.h;
    g_cam.frame_yaw   = o.fy;
    g_cam.frame_pitch = o.fp;
}
void set_free_from(const Pose& p) {
    g_free.eye = p.eye;
    yaw_pitch_of(p.fwd, g_free.yaw, g_free.pitch);
}

void reset_smoothing() {
    for (double& v : g_sm) v = 0;
}

Pose free_pose(double mm) { return pose_dir(g_free.eye, dir_from(g_free.yaw, g_free.pitch), fov_from_mm(mm)); }

// 1.0: roll. A pose's up turned about its look by `deg` (positive: the picture's top to the right), and a pose's roll
// against the level pose with the same eye and look. Every pose is worked out level, then rolled at the end.
Pose with_roll(const Pose& p, double deg) {
    if (!(std::fabs(deg) > 1e-9)) return p;
    const Pose l   = pose_dir(p.eye, p.fwd, p.fov);
    const V3 right = norm(cross(l.up, l.fwd));
    const double a = rad(deg);
    Pose q         = l;
    q.up           = norm(l.up * std::cos(a) + right * std::sin(a));
    q.focus        = p.focus; // the lens stays the pose's own (SPEC 26)
    q.aperture     = p.aperture;
    return q;
}
double roll_of(const Pose& p) {
    const Pose l   = pose_dir(p.eye, p.fwd, p.fov);
    const V3 right = norm(cross(l.up, l.fwd));
    const double r = deg(std::atan2(dot(p.up, right), dot(p.up, l.up)));
    return std::isfinite(r) ? clampd(r, -90.0, 90.0) : 0.0;
}

// The glide's pose at its own time (no step): its level pose, rolled between its ends.
Pose glide_pose_level(const CarPose& c);
Pose glide_pose(const CarPose& c) {
    const Glide& g = g_glide;
    const double s = smootherstep(g.dur > 0 ? g.t / g.dur : 1.0);
    return with_roll(glide_pose_level(c), g.r0 + (g.r1 - g.r0) * s);
}
Pose glide_pose_level(const CarPose& c) {
    const Glide& g  = g_glide;
    const double s  = smootherstep(g.dur > 0 ? g.t / g.dur : 1.0);
    const double mm = g.mm_on ? std::exp(g.lmm0 + (g.lmm1 - g.lmm0) * s) : g_cam.mm;
    if (g.orbit_path) {
        Orbit o{};
        o.az = g.o0.az + (g.o1.az - g.o0.az) * s;
        o.r  = std::exp(std::log(std::max(g.o0.r, 1e-3)) +
                        (std::log(std::max(g.o1.r, 1e-3)) - std::log(std::max(g.o0.r, 1e-3))) * s);
        o.h  = g.o0.h + (g.o1.h - g.o0.h) * s;
        o.fy = g.o0.fy + (g.o1.fy - g.o0.fy) * s;
        o.fp = g.o0.fp + (g.o1.fp - g.o0.fp) * s;
        return orbit_pose(o, c, mm);
    }
    const V3 e = g.e0 + (g.e1 - g.e0) * s;
    V3 d       = g.d0 * (1.0 - s) + g.d1 * s; // the normalised lerp of the look
    if (len(d) < 1e-3) {
        // Nearly opposite looks: turn through the yaw instead, the shorter way.
        double y0 = 0, p0 = 0, y1 = 0, p1 = 0;
        yaw_pitch_of(g.d0, y0, p0);
        yaw_pitch_of(g.d1, y1, p1);
        d = dir_from(y0 + wrap180(y1 - y0) * s, p0 + (p1 - p0) * s);
    }
    return pose_dir(car_point(c, e), car_dir(c, d), fov_from_mm(clamp_mm(mm)));
}

// What the camera shows now, from its state (a put this tick, a glide at its time, the orbit or the free camera).
Pose current_pose() {
    if (g_put) return with_lens(g_cam.pose);
    if (g_glide.on) return with_lens(glide_pose(g_car));
    return with_lens(
        with_roll(g_cam.follow ? orbit_pose(orbit_state(), g_car, g_cam.mm) : free_pose(g_cam.mm), g_cam.roll));
}

// SPEC 26: a glide's lens. It starts from the camera's and ends on `to`'s; each step eases the aperture in stops
// (off counting as f/64, and on only under f/45) and the focus in the logarithm of its distance, "on the car"
// counting as the car's distance from the glide's eye that frame, so two such ends simply stay on the car.
void glide_lens_ends(Glide& g, const Pose& to) {
    g.a0 = g_cam.aperture;
    g.f0 = g_cam.focus_m;
    g.a1 = lens_aperture(to.aperture);
    g.f1 = lens_focus(to.focus);
}
void glide_lens_step(const Pose& p) {
    const Glide& g = g_glide;
    if (g.t >= g.dur) {
        g_cam.aperture = g.a1;
        g_cam.focus_m  = g.f1;
        return;
    }
    const double s = smootherstep(g.dur > 0 ? g.t / g.dur : 1.0);
    g_cam.aperture = lens_aperture(std::exp(aperture_stops(g.a0) + (aperture_stops(g.a1) - aperture_stops(g.a0)) * s));
    if (g.f0 == 0 && g.f1 == 0) {
        g_cam.focus_m = 0;
        return;
    }
    const double car = std::log(std::max(len(p.eye - target_point(g_car)), kFocusMinM));
    const double l0 = g.f0 > 0 ? std::log(g.f0) : car, l1 = g.f1 > 0 ? std::log(g.f1) : car;
    g_cam.focus_m = lens_focus(std::exp(l0 + (l1 - l0) * s));
}

// Stops a glide where it is now: the state takes the current pose, in the camera's form. A zoom carries on.
void settle_here() {
    if (!g_glide.on) return;
    const Pose p = current_pose();
    g_glide.on    = false;
    g_cam.gliding = false;
    g_cam.roll    = roll_of(p);
    if (!g_zoom.on) g_cam.mm = clamp_mm(mm_from_fov(p.fov));
    if (g_cam.follow) set_orbit_state(orbit_of_pose(p, g_car, g_cam.azimuth));
    else set_free_from(p);
    g_cam.pose = p;
    g_put      = true;
}

// Puts a pose at once in the camera's form (no ease), optionally as a cut.
void put_now(const Pose& p, bool cut) {
    g_glide.on    = false;
    g_zoom.on     = false;
    g_cam.gliding = false;
    const Pose q  = pose_dir(p.eye, p.fwd, p.fov);
    g_cam.roll    = roll_of(p); // a put keeps its roll (a key's, during a playback)
    g_cam.focus_m  = lens_focus(p.focus); // ... and its focus and aperture (SPEC 26)
    g_cam.aperture = lens_aperture(p.aperture);
    g_cam.pose    = with_lens(with_roll(q, g_cam.roll));
    g_cam.mm      = clamp_mm(mm_from_fov(q.fov));
    if (g_cam.follow) set_orbit_state(orbit_of_pose(q, g_car, g_cam.azimuth));
    else set_free_from(q);
    g_put = true;
    if (cut) g_cut_pending = true;
}

// with_mm false: the glide leaves the focal length alone (a zoom under way carries on).
void start_glide(Glide& g, double seconds, bool with_mm = true) {
    g.on          = true;
    g.t           = 0;
    g.dur         = seconds;
    g.mm_on       = with_mm;
    g_glide       = g;
    g_cam.gliding = true;
    if (with_mm) g_zoom.on = false;
    g_put = false;
    reset_smoothing();
}

// Smooths this tick's stick values (Camera feel: v += (stick - v) * (1 - exp(-dt / tau))).
void smooth_sticks(const Sticks& s, double dt) {
    const double raw[6] = {s.lx, s.ly, s.rx, s.ry, s.lt, s.rt};
    const double a      = 1.0 - std::exp(-dt / kFeelTau[feel_now()]);
    for (int i = 0; i < 6; ++i) {
        const double in = std::isfinite(raw[i]) ? clampd(raw[i], -1, 1) : 0.0;
        g_sm[i] += (in - g_sm[i]) * a;
        if (in == 0 && std::fabs(g_sm[i]) < 1e-3) g_sm[i] = 0; // let go: the camera comes to rest, not a slow drift
    }
}

// The 3 km limit (7.3.7): the eye is pulled back onto the sphere of FarLimitM round T.
void apply_far_limit(Pose& p) {
    const V3 T     = target_point(g_car);
    const V3 off   = p.eye - T;
    const double d = len(off), lim = far_limit_m();
    if (!(d > lim)) return;
    const double k = lim / d;
    // Moving the eye straight towards T keeps the direction to T, so the look (and an orbit's frame angles) stay.
    p.eye = T + off * k;
    if (g_glide.on) return; // only this frame is pulled in; the glide carries on
    if (g_cam.follow) {
        // An orbit's eye is (r sin az, h, r cos az) from T, so scaling r and h scales its distance to T.
        Orbit o = orbit_state();
        o.r *= k;
        o.h *= k;
        set_orbit_state(o);
    } else {
        g_free.eye = p.eye;
    }
}

} // namespace

// =====================================================================================================================
// Keys (SPEC 7.4)
// =====================================================================================================================

void key_fill(Key& k) {
    if (k.kind == KEY_FOLLOW) {
        const Orbit o{k.azimuth, k.radius, k.height, k.frame_yaw, k.frame_pitch};
        const V3 e = orbit_eye_local(o), d = orbit_dir_local(o);
        double yaw = 0, pitch = 0;
        yaw_pitch_of(d, yaw, pitch);
        k.ex    = static_cast<float>(e.x);
        k.ey    = static_cast<float>(e.y);
        k.ez    = static_cast<float>(e.z);
        k.yaw   = static_cast<float>(wrap180(yaw));
        k.pitch = static_cast<float>(pitch);
    } else {
        const Orbit o = orbit_from_local(V3{k.ex, k.ey, k.ez}, dir_from(k.yaw, k.pitch), 0.0);
        k.azimuth     = static_cast<float>(o.az);
        k.radius      = static_cast<float>(o.r);
        k.height      = static_cast<float>(o.h);
        k.frame_yaw   = static_cast<float>(o.fy);
        k.frame_pitch = static_cast<float>(o.fp);
    }
}

V3 target_point(const CarPose& car) { return car.pos + V3{0, target_height(), 0}; }

Pose key_pose(const Key& k, const CarPose& car) {
    const CarPose c   = sane_car(car);
    const double roll = std::isfinite(k.roll) ? clampd(k.roll, -90.0, 90.0) : 0.0;
    Pose p = k.kind == KEY_FOLLOW
                 ? with_roll(orbit_pose(Orbit{k.azimuth, k.radius, k.height, k.frame_yaw, k.frame_pitch}, c, k.mm), roll)
                 : with_roll(pose_dir(car_point(c, V3{k.ex, k.ey, k.ez}), car_dir(c, dir_from(k.yaw, k.pitch)),
                                      fov_from_mm(clamp_mm(k.mm))),
                             roll);
    p.focus    = lens_focus(k.focus); // SPEC 26: the key's lens travels with its pose
    p.aperture = lens_aperture(k.aperture);
    return p;
}

Key cam_key(const CarPose& car, float t) {
    g_car        = sane_car(car);
    const Pose p = current_pose();
    Key k{};
    k.t    = t;
    k.mm   = static_cast<float>(clamp_mm(mm_from_fov(p.fov)));
    k.roll = static_cast<float>(roll_of(p));
    k.focus    = static_cast<float>(g_cam.focus_m); // SPEC 26: 0 stays "on the car"
    k.aperture = static_cast<float>(g_cam.aperture);
    if (g_cam.follow) {
        // The orbit's own azimuth (unwrapped as it was flown), so a key made where a glide ended is that key again.
        const Orbit o = g_glide.on ? orbit_of_pose(p, g_car, g_cam.azimuth) : orbit_state();
        k.kind        = KEY_FOLLOW;
        k.azimuth     = static_cast<float>(o.az);
        k.radius      = static_cast<float>(clampd(o.r, 1.0, 3000.0));
        k.height      = static_cast<float>(o.h);
        k.frame_yaw   = static_cast<float>(o.fy);
        k.frame_pitch = static_cast<float>(o.fp);
    } else {
        const V3 e = car_local(g_car, p.eye);
        double yaw = 0, pitch = 0;
        yaw_pitch_of(car_local_dir(g_car, p.fwd), yaw, pitch);
        k.kind  = KEY_FREE;
        k.ex    = static_cast<float>(e.x);
        k.ey    = static_cast<float>(e.y);
        k.ez    = static_cast<float>(e.z);
        k.yaw   = static_cast<float>(yaw);
        k.pitch = static_cast<float>(pitch);
    }
    key_fill(k);
    return k;
}

bool cam_at_key(const Key& k, const CarPose& car) {
    const Pose a = key_pose(k, car);
    const Pose& b = g_cam.pose;
    if (len(a.eye - b.eye) > 0.01) return false;
    const double c = clampd(dot(norm(a.fwd), norm(b.fwd)), -1, 1);
    if (deg(std::acos(c)) > 0.1) return false;
    if (std::fabs(roll_of(a) - roll_of(b)) > 0.1) return false; // 1.0: a different roll is MOVED too
    // SPEC 26: so is a different aperture, and, with the aperture on, a different focus (a hundredth of a stop, 1 %)
    if ((a.aperture > 0) != (g_cam.aperture > 0)) return false;
    if (a.aperture > 0) {
        if (std::fabs(std::log(a.aperture / g_cam.aperture)) > 0.01) return false;
        if ((a.focus > 0) != (g_cam.focus_m > 0)) return false;
        if (a.focus > 0 && std::fabs(std::log(a.focus / g_cam.focus_m)) > 0.01) return false;
    }
    return std::fabs(clamp_mm(k.mm) - clamp_mm(mm_from_fov(b.fov))) <= 0.5;
}

// =====================================================================================================================
// The camera (SPEC 7.3)
// =====================================================================================================================

const CamState& cam() { return g_cam; }

void cam_open(const Pose& game, const CarPose& car) {
    g_car = sane_car(car);
    Pose p = game;
    bool from_game = pose_ok(p);
    if (!from_game) {
        // No usable game camera (it shouldn't happen: the session checks ops_game_pose): start behind the car.
        p = orbit_pose(Orbit{kBackAz, kBackRadius, kBackHeight, 0, 0}, g_car, kNormalMm);
        log_own("Director Mode's camera found no usable game camera to start from, so it starts behind the car.");
    }
    const double mm_exact = clamp_mm(mm_from_fov(p.fov));
    p = pose_dir(p.eye, p.fwd, fov_from_mm(mm_exact)); // level: Director Mode has no roll in 0.1.0

    g_cam         = CamState{};
    g_cam.pose    = p;
    g_cam.follow  = false;
    g_cam.speed   = SPEED_NORMAL;
    g_cam.mm      = mm_exact;
    g_glide       = Glide{};
    g_zoom        = Zoom{};
    set_free_from(p);
    set_orbit_state(orbit_of_pose(p, g_car, 0.0));
    reset_smoothing();
    g_far_timing  = false;
    g_far_since   = 0;
    g_put         = true;
    g_cut_pending = true;
    g_last_good   = p;
    g_have_good   = true;
    g_bad_logged  = false;
    // Opening starts at the game's focal length rounded to a whole mm (SPEC 7.3.5), eased so the first frames are the
    // game's own picture.
    const double mm_round = clamp_mm(std::round(mm_exact));
    if (std::fabs(mm_round - mm_exact) > 1e-9) g_zoom = Zoom{true, 0.0, kOpenZoomS, mm_exact, mm_round};
    log_own("Director Mode's camera starts from the game's camera at (%.1f, %.1f, %.1f), %.0f mm.", p.eye.x, p.eye.y,
            p.eye.z, mm_round);
}

void cam_fly(const Frame& f) {
    g_car = sane_car(f.car);
    if (g_glide.on) {
        reset_smoothing(); // sticks are ignored while gliding (7.3.4)
        return;
    }
    const double dt = clampd(std::isfinite(f.dt) ? f.dt : 0.0, 0.0, kDtMax);
    if (dt <= 0) return;
    if (f.in.level) cam_set_roll(0.0);
    else if (f.in.roll) cam_roll_by(f.in.roll * kRollRate * dt); // 1.0: [ and ] held (Tools: Advanced)
    smooth_sticks(f.in.s, dt);
    const double lx = g_sm[0], ly = g_sm[1], rx = g_sm[2], ry = g_sm[3], lt = g_sm[4], rt = g_sm[5];
    const int sp            = std::clamp(g_cam.speed, static_cast<int>(SPEED_SLOW), static_cast<int>(SPEED_FAST));
    const double zoom_turn  = std::min(1.0, kNormalMm / clamp_mm(g_cam.mm));
    const double look       = look_speed();
    const double kb         = (f.in.fast ? kKeyFast : 1.0) * (f.in.precise ? kKeyPrecise : 1.0);
    const double mouse_yaw  = std::isfinite(f.in.s.mouse_yaw) ? f.in.s.mouse_yaw : 0.0;
    const double mouse_pit  = std::isfinite(f.in.s.mouse_pitch) ? f.in.s.mouse_pitch : 0.0;
    if (g_cam.follow) {
        // Follow car (7.3.2): LS right circles clockwise, LS up comes closer, the triggers lower and raise it, RS
        // turns where the car sits in the frame.
        const double k = kFollowRate[sp];
        Orbit o        = orbit_state();
        const Orbit was = o;
        o.az += lx * kOrbitRate * k * kb * dt;
        o.r  = soft_clamp(o.r * std::exp(-ly * kRadiusRate * k * kb * dt), was.r, kMinRadius, far_limit_m());
        o.h += (rt - lt) * kHeightRate * k * kb * dt;
        o.fy = soft_clamp(o.fy + rx * kFrameRate * k * look * dt + mouse_yaw * zoom_turn, was.fy, -kFrameMax, kFrameMax);
        o.fp = soft_clamp(o.fp + ry * kFrameRate * k * look * dt + mouse_pit * zoom_turn, was.fp, -kFrameMax, kFrameMax);
        set_orbit_state(o);
    } else {
        // Free (7.3.1): RS turns (about world up; pitch held within +/-85), LS moves level and relative to the look,
        // the triggers go down and up. Slower when zoomed in.
        g_free.yaw   = wrap180(g_free.yaw + rx * kFreeYawRate * look * kFreeTurn[sp] * zoom_turn * dt +
                               mouse_yaw * zoom_turn);
        g_free.pitch = soft_clamp(g_free.pitch + ry * kFreePitchRate * look * kFreeTurn[sp] * zoom_turn * dt +
                                      mouse_pit * zoom_turn,
                                  g_free.pitch, -kFreePitchMax, kFreePitchMax);
        const double v = kFreeMove[sp] * kb * std::sqrt(zoom_turn);
        const double y = rad(g_free.yaw);
        const V3 flat{std::sin(y), 0, std::cos(y)};
        const V3 right = cross(kUp, flat);
        g_free.eye     = g_free.eye + (flat * ly + right * lx) * (v * dt) + kUp * ((rt - lt) * v * dt);
    }
}

void cam_glide(const Pose& to, double seconds) {
    if (!pose_ok(to)) {
        log_own("Director Mode's camera was asked to glide to a pose that isn't usable, so it stays where it is.");
        return;
    }
    if (!(seconds > 0)) { // a glide of 0 s is a cut
        put_now(to, true);
        return;
    }
    const Pose from = current_pose();
    Glide g{};
    g.lmm0 = std::log(clamp_mm(mm_from_fov(from.fov)));
    g.lmm1 = std::log(clamp_mm(mm_from_fov(to.fov)));
    g.r0   = roll_of(from);
    g.r1   = roll_of(to);
    glide_lens_ends(g, to);
    if (g_cam.follow) {
        g.orbit_path = true;
        g.o0         = orbit_of_pose(from, g_car, g_cam.azimuth);
        g.o1         = orbit_of_pose(to, g_car, g.o0.az);
        g.end_follow = true;
        g.end_orbit  = g.o1;
    } else {
        g.e0         = car_local(g_car, from.eye);
        g.e1         = car_local(g_car, to.eye);
        g.d0         = car_local_dir(g_car, from.fwd);
        g.d1         = car_local_dir(g_car, to.fwd);
        g.end_follow = false;
    }
    start_glide(g, seconds);
}

void cam_glide_key(const Key& k, const CarPose& car, double seconds) {
    g_car             = sane_car(car);
    const Pose to     = key_pose(k, g_car);
    const bool follow = k.kind == KEY_FOLLOW;
    const Orbit ko{k.azimuth, k.radius, k.height, k.frame_yaw, k.frame_pitch};
    if (!(seconds > 0)) {
        g_cam.follow = follow;
        put_now(to, true);
        if (follow) set_orbit_state(ko);
        return;
    }
    const Pose from = current_pose();
    Glide g{};
    g.lmm0 = std::log(clamp_mm(mm_from_fov(from.fov)));
    g.lmm1 = std::log(clamp_mm(k.mm));
    g.r0   = roll_of(from);
    g.r1   = std::isfinite(k.roll) ? clampd(k.roll, -90.0, 90.0) : 0.0;
    glide_lens_ends(g, to);
    if (follow && g_cam.follow) {
        g.orbit_path = true;
        g.o0         = orbit_of_pose(from, g_car, g_cam.azimuth);
        g.o1         = ko;
        g.o1.az      = unwrap_near(ko.az, g.o0.az); // the shorter way round
    } else {
        g.e0 = car_local(g_car, from.eye);
        g.e1 = car_local(g_car, to.eye);
        g.d0 = car_local_dir(g_car, from.fwd);
        g.d1 = car_local_dir(g_car, to.fwd);
    }
    g.end_follow = follow;
    g.end_orbit  = ko;
    g_cam.follow = follow; // the chip shows the key's setting from the start of the glide
    start_glide(g, seconds);
}

void cam_put(const Pose& p) {
    if (!pose_ok(p)) return; // never a broken pose: the camera keeps the last one
    put_now(p, false);
}

void cam_back_to_car(const CarPose& car) {
    g_car         = sane_car(car);
    g_glide.on    = false;
    g_zoom.on     = false;
    g_cam.gliding = false;
    g_cam.follow  = true;
    // Behind the car, level, normal zoom; the azimuth unwrapped near the camera's so later keys don't spin round.
    const Orbit o{unwrap_near(kBackAz, g_cam.azimuth), kBackRadius, kBackHeight, 0, 0};
    set_orbit_state(o);
    g_cam.mm      = kNormalMm;
    g_cam.roll    = 0; // level (1.0)
    g_cam.focus_m = 0; // the focus back on the car too; the aperture stays as it is (SPEC 26)
    g_cam.pose    = with_lens(orbit_pose(o, g_car, kNormalMm));
    g_put         = true;
    g_cut_pending = true;
    reset_smoothing();
    tip_post(TIP_BACK_AT_CAR);
    log_own("Director Mode's camera went back to the car: behind it, %.1f m away, at %.0f mm.", kBackRadius,
            kNormalMm);
}

void cam_set_follow(bool on, const CarPose& car) {
    g_car = sane_car(car);
    settle_here();
    if (on == g_cam.follow) return;
    const Pose p = current_pose();
    if (on) {
        const Orbit o = orbit_of_pose(p, g_car, g_cam.azimuth);
        Orbit c       = o;
        c.fy          = clampd(c.fy, -kFrameMax, kFrameMax);
        c.fp          = clampd(c.fp, -kFrameMax, kFrameMax);
        c.r           = clampd(c.r, kMinRadius, far_limit_m());
        g_cam.follow  = true;
        set_orbit_state(o);
        const bool moved = std::fabs(c.fy - o.fy) > 1e-9 || std::fabs(c.fp - o.fp) > 1e-9 || std::fabs(c.r - o.r) > 1e-9;
        if (moved) {
            // Clamping moved the look: get there in a short glide rather than a jump.
            Glide g{};
            g.orbit_path = true;
            g.o0         = o;
            g.o1         = c;
            g.lmm0 = g.lmm1 = std::log(clamp_mm(g_cam.mm));
            g.r0 = g.r1  = g_cam.roll;
            glide_lens_ends(g, p); // the lens stays as it is (p is the camera's own pose)
            g.end_follow = true;
            g.end_orbit  = c;
            start_glide(g, kClampGlideS, false);
        } else {
            g_cam.pose = p;
            g_put      = true;
        }
        log_own("Director Mode's camera: Follow car on.");
    } else {
        g_cam.follow = false;
        set_free_from(p);
        g_cam.pose = p;
        g_put      = true;
        log_own("Director Mode's camera: Follow car off (free camera).");
    }
}

// dir +1 is L3: Slow, Normal, Fast and round again. -1 steps down and +2 steps up, without wrapping (the - and = keys).
void cam_cycle_speed(int dir) {
    int s = std::clamp(g_cam.speed, static_cast<int>(SPEED_SLOW), static_cast<int>(SPEED_FAST));
    if (dir == 1) s = s == SPEED_FAST ? SPEED_SLOW : s + 1;
    else if (dir > 1) s = std::min(s + 1, static_cast<int>(SPEED_FAST));
    else if (dir < 0) s = std::max(s - 1, static_cast<int>(SPEED_SLOW));
    g_cam.speed = s;
}

void cam_roll_by(double degrees) {
    if (!std::isfinite(degrees)) return;
    settle_here(); // a glide stops where it is: the roll starts from what's on screen
    g_cam.roll = clampd(g_cam.roll + degrees, -90.0, 90.0);
    if (g_put) g_cam.pose = with_roll(g_cam.pose, g_cam.roll);
}

void cam_set_roll(double degrees) {
    if (!std::isfinite(degrees)) return;
    settle_here();
    g_cam.roll = clampd(degrees, -90.0, 90.0);
    if (g_put) g_cam.pose = with_roll(g_cam.pose, g_cam.roll);
}

// ---- SPEC 26: focus and aperture (LENS's rows) -----------------------------------------------------------------------

namespace {
// As the roll: a glide under way stops where it is (it would ease the lens on to its own end), then the change.
void lens_changed() {
    if (g_put) g_cam.pose = with_lens(g_cam.pose);
}
void set_aperture(double f) {
    settle_here();
    g_cam.aperture = lens_aperture(f);
    if (g_cam.aperture > 0) g_last_aperture = g_cam.aperture;
    lens_changed();
}
} // namespace

void cam_set_focus(double metres) {
    settle_here();
    g_cam.focus_m = lens_focus(metres);
    lens_changed();
}

void cam_step_focus(int dir) {
    if (dir == 0) return;
    // From "on the car": from the car's distance now, so the first press moves it 5 % from where it was sharp.
    const double from = g_cam.focus_m > 0 ? g_cam.focus_m : std::max(g_cam.dist_m, kFocusMinM);
    cam_set_focus(dir > 0 ? from * kFocusStep : from / kFocusStep);
}

void cam_step_aperture(int dir) {
    if (dir == 0) return;
    const double a = g_cam.aperture; // 0: off, which sits to the left of f/1
    double to      = a;
    if (dir > 0) {
        for (int j = 0; j < kApertureStopCount; ++j)
            if (kApertureStops[j] > a * 1.001) {
                to = kApertureStops[j];
                break;
            }
    } else {
        to = 0.0; // left of the first stop is Off
        for (int j = kApertureStopCount - 1; j >= 0; --j)
            if (kApertureStops[j] < a * 0.999) {
                to = kApertureStops[j];
                break;
            }
    }
    if (to != a) set_aperture(to);
}

void cam_toggle_aperture() { set_aperture(g_cam.aperture > 0 ? 0.0 : g_last_aperture); }

void cam_zoom(int steps, double seconds) {
    if (steps == 0) return;
    // Repeated presses step on from where the zoom is heading, not from where it is now.
    double base = g_zoom.on ? g_zoom.to : clamp_mm(mm_from_fov(current_pose().fov));
    double to   = base;
    const int n = steps > 0 ? steps : -steps;
    for (int i = 0; i < n; ++i) {
        double next = to;
        if (steps > 0) {
            for (int j = 0; j < kZoomStopCount; ++j)
                if (kZoomStops[j] > to + kOnStopMm) {
                    next = kZoomStops[j];
                    break;
                }
        } else {
            for (int j = kZoomStopCount - 1; j >= 0; --j)
                if (kZoomStops[j] < to - kOnStopMm) {
                    next = kZoomStops[j];
                    break;
                }
        }
        to = next;
    }
    if (std::fabs(to - base) < 1e-9) return; // at the end of the stops
    const double from = clamp_mm(mm_from_fov(current_pose().fov));
    if (g_glide.on) {
        g_glide.mm_on = false; // the glide carries on; the zoom has the focal length now
        g_cam.mm      = from;
    }
    if (!(seconds > 0)) {
        g_zoom.on = false;
        g_cam.mm  = to;
        return;
    }
    g_zoom = Zoom{true, 0.0, seconds, from, to};
}

void cam_frame_end(const Frame& f) {
    g_car           = sane_car(f.car);
    const double dt = clampd(std::isfinite(f.dt) ? f.dt : 0.0, 0.0, kDtMax);

    // 1. The zoom's step.
    if (g_zoom.on) {
        g_zoom.t += dt;
        const double s = smootherstep(g_zoom.dur > 0 ? g_zoom.t / g_zoom.dur : 1.0);
        g_cam.mm       = std::exp(std::log(g_zoom.from) + (std::log(g_zoom.to) - std::log(g_zoom.from)) * s);
        if (g_zoom.t >= g_zoom.dur) {
            g_cam.mm  = g_zoom.to;
            g_zoom.on = false;
        }
        if (g_put) g_cam.pose.fov = fov_from_mm(g_cam.mm);
    }

    // 2. The pose: a put this tick as it is; a glide's step; else rebuilt round this tick's car.
    Pose p{};
    if (g_put) {
        p = g_cam.pose;
    } else if (g_glide.on) {
        g_glide.t += dt;
        if (g_glide.t >= g_glide.dur) {
            g_glide.t = g_glide.dur;
            p         = glide_pose(g_car);
            if (g_glide.mm_on) g_cam.mm = clamp_mm(std::exp(g_glide.lmm1));
            g_cam.roll   = g_glide.r1;
            g_cam.follow = g_glide.end_follow;
            if (g_glide.end_follow) set_orbit_state(g_glide.end_orbit);
            else set_free_from(p);
            glide_lens_step(p);
            g_glide.on    = false;
            g_cam.gliding = false;
        } else {
            p = glide_pose(g_car);
            glide_lens_step(p);
        }
    } else {
        p = with_roll(g_cam.follow ? orbit_pose(orbit_state(), g_car, g_cam.mm) : free_pose(g_cam.mm), g_cam.roll);
    }

    // 3. The 3 km limit.
    apply_far_limit(p);

    // 4. Never a broken pose: keep the last good one (and say so once).
    if (!pose_ok(p)) {
        if (!g_bad_logged) {
            g_bad_logged = true;
            log_own("Director Mode's camera worked out a pose that isn't usable, so it kept the last good one.");
        }
        p = g_have_good ? g_last_good : pose_dir(target_point(g_car) + V3{0, 2, -6}, V3{0, -0.3, 1}, fov_from_mm(35));
        set_free_from(p);
        if (g_cam.follow) set_orbit_state(orbit_of_pose(p, g_car, g_cam.azimuth));
    } else {
        g_last_good = p;
        g_have_good = true;
    }
    g_cam.pose = with_lens(p);

    // 5. The far warning (7.3.7), on real time.
    g_cam.dist_m      = len(p.eye - target_point(g_car));
    const double warn = far_warning_m();
    if (!g_cam.far_warn) {
        if (g_cam.dist_m > warn) {
            if (!g_far_timing) {
                g_far_timing = true;
                g_far_since  = f.now_ms;
            } else if (f.now_ms - g_far_since >= kFarHoldMs) {
                g_cam.far_warn = true;
                tip_post(TIP_FAR);
                log_own("Director Mode's camera is %.0f m from the car: the far warning is on.", g_cam.dist_m);
            }
        } else {
            g_far_timing = false;
        }
    } else if (g_cam.dist_m < kFarClear * warn) {
        g_cam.far_warn = false;
        g_far_timing = false;
    }

    // 6. The cut flag, for this frame only.
    g_cam.cut     = g_cut_pending;
    g_cut_pending = false;
    g_put         = false;
}

} // namespace dm
