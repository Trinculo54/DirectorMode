// Director Mode: the cameras of TAKES (0.3.0; SPEC 27.4). Owner: takes. Pure: each style is a function of the style,
// its own small state, the car's pose this frame, the take's time and the frame's length, so tests\takecam_test.cpp
// runs every one of them over a recorded path without a game.
//
// All of them are Director Mode's own camera, placed from the car's pose each frame in the car's level frame (x right,
// y up, z forward: director.hpp section 2). The chase cameras and the helicopter look along a heading that follows the
// car's with a lag, so a corner shows as the car turning in the picture before the camera comes round; their distance
// grows a little with speed. The two chase cameras also rise and fall with the road's slope, read from the car's pitch
// and lagged the same way, so a low camera behind a car going downhill isn't under the road. ORBIT circles the car's
// lagged heading at a steady rate on the take's own time, so a pause holds it and a skip moves it. YOUR SHOT is the
// evaluator itself (shot_eval) round the car as it is now, clamped to the shot's length, so it ends held on the last
// key. FREE isn't here: the sticks fly it (cam_fly).
#include "director.hpp"

#include <cmath>

namespace dm {
namespace {

struct Rig {
    double back;      // metres behind the car at rest
    double back_fast; // ... and this much further at kFastMps
    double height;    // metres above the car's position
    double ahead;     // the look goes to a point this far in front of the car ...
    double look_up;   // ... and this far above its position (so the car sits below the middle: "past the car")
    double mm;        // the lens
    double lag;       // seconds: how far the heading it looks along trails the car's
    bool slope;       // rises and falls with the road
};
constexpr Rig kChase{6.5, 2.0, 2.0, 3.0, 1.0, 28.0, 0.25, true};
constexpr Rig kLowChase{4.2, 1.2, 0.55, 3.0, 0.6, 24.0, 0.25, true};
constexpr Rig kHelicopter{45.0, 0.0, 28.0, 0.0, 0.5, 85.0, 1.5, false};
constexpr double kFastMps      = 60.0; // 216 km/h: a chase camera is furthest back from here on
constexpr double kSpeedLag     = 0.6;  // seconds: how quickly that distance follows the car's speed
constexpr double kSlopeMax     = 0.35; // the steepest road the chase cameras follow (rise per metre)
constexpr double kOrbitRadius  = 7.5;  // metres
constexpr double kOrbitHeight  = 1.2;  // metres above the car's position: eye height, the car's origin being 0.45 m up
constexpr double kOrbitLookUp  = 0.6;  // it looks at the car's middle
constexpr double kOrbitDegPerS = 18.0; // a turn in 20 s, clockwise seen from above
constexpr double kOrbitMm      = 35.0;
constexpr double kOrbitLag     = 0.5;  // seconds, for the heading the circle is measured from

double wrap180(double a) {
    a = std::fmod(a + 180.0, 360.0);
    if (a < 0) a += 360.0;
    return a - 180.0;
}
// How much of the way a lagged value goes in dt seconds (a first-order lag of `tau` seconds).
double toward(double dt, double tau) { return tau > 0 ? 1.0 - std::exp(-dt / tau) : 1.0; }
double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

} // namespace

bool take_cam_pose(int style, TakeCamState& st, const CarPose& car, const Shot& shot, double t, double dt, Pose& out) {
    if (style < 0 || style >= TSTYLE_COUNT || style == TSTYLE_FREE) return false;
    if (!finite3(car.pos) || !finite3(car.row[2]) || !std::isfinite(car.heading_deg) || !std::isfinite(t)) return false;
    if (style == TSTYLE_YOUR_SHOT) {
        if (shot.count < 2) return false;
        const Pose p = shot_eval(shot, car, t); // clamped to the shot's length: it holds its last key
        if (!finite3(p.eye) || !finite3(p.fwd) || !std::isfinite(p.fov)) return false;
        out = p;
        return true;
    }
    const Rig* r = style == TSTYLE_CHASE ? &kChase : style == TSTYLE_LOW_CHASE ? &kLowChase
                   : style == TSTYLE_HELICOPTER ? &kHelicopter : nullptr; // null: ORBIT
    dt               = std::isfinite(dt) ? clampd(dt, 0.0, kDtMax) : 0.0;
    const double mps = std::isfinite(car.speed_mps) ? clampd(car.speed_mps, 0.0, kFastMps) : 0.0;
    const double flat = std::sqrt(car.row[2].x * car.row[2].x + car.row[2].z * car.row[2].z);
    const double rise = flat > 0.2 ? clampd(car.row[2].y / flat, -kSlopeMax, kSlopeMax) : 0.0;
    if (!st.on) { // afresh on the car: nothing to catch up with
        st.on      = true;
        st.heading = car.heading_deg;
        st.speed   = mps;
        st.slope   = rise;
    }
    const double lag = r ? r->lag : kOrbitLag;
    st.heading = wrap180(st.heading + wrap180(car.heading_deg - st.heading) * toward(dt, lag));
    st.speed += (mps - st.speed) * toward(dt, kSpeedLag);
    st.slope += (rise - st.slope) * toward(dt, lag);
    Pose p{};
    if (r) {
        const double a = rad(st.heading);
        const V3 fwd{std::sin(a), 0, std::cos(a)};
        const double back = r->back + r->back_fast * (st.speed / kFastMps);
        const double road = r->slope ? st.slope : 0.0; // the road's height, back there and ahead, against the car's
        const V3 eye      = car.pos - fwd * back + kUp * (r->height - road * back);
        const V3 look     = car.pos + fwd * r->ahead + kUp * (r->look_up + road * r->ahead);
        p                 = look_at(eye, look, fov_from_mm(r->mm));
    } else {
        const double a = rad(st.heading + kOrbitDegPerS * t); // azimuth 0 is in front of the car, growing clockwise
        const V3 eye   = car.pos + V3{std::sin(a), 0, std::cos(a)} * kOrbitRadius + kUp * kOrbitHeight;
        p              = look_at(eye, car.pos + kUp * kOrbitLookUp, fov_from_mm(kOrbitMm));
    }
    if (!finite3(p.eye) || !finite3(p.fwd) || !finite3(p.up)) return false;
    out = p;
    return true;
}

} // namespace dm
