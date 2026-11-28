// Director Mode: the shot, the evaluator, SHOT's frame and undo.
// Owner: camera (SPEC.txt section 17). What it does: SPEC.txt sections 7.4, 7.5, 7.7 and 7.8, and section 25 for
// the motions, a key's time and motion (LENS's rows), a paused playback's step and a key at the playhead. Every
// declaration it shares is in director.hpp.
//
// Everything here runs on the game thread inside the director's frame (SPEC 4.1); nothing touches game memory.
// The evaluator is pure and runs on real time (the adapter's clock, through Frame::now_ms), never on game time, so it
// plays with the world frozen at speed 0 and a hitch skips ahead rather than slowing the shot (D-6).
#include "director.hpp"
#include "vista_shots.h"

#include <algorithm>
#include <cmath>

namespace dm {
namespace {

// ---- the numbers of SPEC 7.5 and 7.8 ---------------------------------------------------------------------------------

constexpr double kMaxLength   = 120.0; // a shot is 2:00 at most
constexpr double kAddAfter    = 4.0;   // a new last key goes this long after the last
constexpr double kTightGap    = 1.0;   // two keys closer than this: the later keys move ...
constexpr double kPushLater   = 2.0;   // ... this much later before a key goes halfway between
constexpr double kKeyGlideS   = 0.5;   // gliding to a key, and to the nearest key when a playback stops
constexpr double kZoomS       = 0.15;  // one zoom stop
constexpr double kEndHoldS    = 1.0;   // the last key held when a playback reaches the end (PLAY_END_HOLD)
constexpr double kLengthStep  = 1.0;   // shorter / longer while playing (paused, left and right step the playhead)
constexpr double kMinLengthPerGap = 0.5; // the shortest a shot can be made: max(1, 0.5 * (count - 1)) s
// SPEC 25: a key's time (LENS's TIME row), a paused playback's step, and a key at the playhead
constexpr double kMinGap       = 0.1;  // TIME keeps two keys this far apart; a key at the playhead needs as much
constexpr double kTimeStep     = 0.1;  // TIME's left and right, and a paused playhead's
constexpr double kTimeStepFast = 0.5;  // ... once the d-pad's repeat has run on for a while
constexpr int kTimeFastAfter   = 10;   // ... this many repeats

double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }
double wrap180(double a) {
    if (!std::isfinite(a)) return 0;
    a = std::fmod(a + 180.0, 360.0);
    if (a < 0) a += 360.0;
    return a - 180.0;
}
double unwrap_near(double a, double ref) { return ref + wrap180(a - ref); }
double clamp_mm(double mm) { return std::isfinite(mm) ? clampd(mm, kMinMm, kMaxMm) : kNormalMm; }

// ---- the evaluator (SPEC 7.5) -------------------------------------------------------------------------------------------

// A key's six channels in one form: Follow car (azimuth, ln radius, height, frame yaw, frame pitch, ln mm) or free
// (x, y, z, yaw, pitch, ln mm). A key of the other kind is converted (key_fill), and its angle unwrapped near `ref`.
// A key already of that kind keeps its stored (unwrapped) azimuth; a free yaw is always unwrapped near `ref` when
// asked, so a free camera turns the shorter way between two keys.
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

// The tangent at an interior key (Fritsch-Butland / Brodlie): 0 where the secants differ in sign or either is 0,
// else a weighted harmonic mean that is never more than 3 times either secant. With 0 at the ends, every segment's
// cubic stays between its two keys' values: no overshoot (Fritsch and Carlson's 0..3 square).
double tangent(double h0, double h1, double d0, double d1) {
    if (!(h0 > 0) || !(h1 > 0)) return 0;
    if (std::fabs(d0) < 1e-12 || std::fabs(d1) < 1e-12 || (d0 > 0) != (d1 > 0)) return 0;
    return 3.0 * (h0 + h1) / ((2.0 * h1 + h0) / d0 + (h1 + 2.0 * h0) / d1);
}

// 0.2.4: a segment that isn't Smooth goes straight from its first key to its second with u' = e(u).
double ease(int motion, double u) {
    switch (motion) {
    case MOTION_EASE_IN: return u * u;
    case MOTION_EASE_OUT: return 1.0 - (1.0 - u) * (1.0 - u);
    case MOTION_EASE_IN_OUT: return u * u * (3.0 - 2.0 * u);
    default: return u; // Linear
    }
}

// How fast such a segment is where it starts (`arriving` false) or where it arrives, as a multiple of its secant:
// e'(0) or e'(1). 1 for Linear, 2 where an ease is at its fastest, 0 where it rests; a Cut stands still throughout.
double end_rate(int motion, bool arriving) {
    switch (motion) {
    case MOTION_LINEAR: return 1.0;
    case MOTION_EASE_IN: return arriving ? 2.0 : 0.0;
    case MOTION_EASE_OUT: return arriving ? 0.0 : 2.0;
    default: return 0.0; // Ease in and out, Cut
    }
}

// A Smooth segment's tangent at a key where it meets a segment of another kind: that segment's own speed there
// (`want`), so nothing jumps that the player didn't ask for, limited the Fritsch-Carlson way against this segment's
// secant `d` so the cubic still can't overshoot: 0 when they differ in sign or either is 0, and at most 3 d.
double matched(double want, double d) {
    if (std::fabs(d) < 1e-12 || std::fabs(want) < 1e-12 || (want > 0) != (d > 0)) return 0;
    return std::fabs(want) > 3.0 * std::fabs(d) ? 3.0 * d : want;
}

// One segment [i, i+1] at time u of it: what every channel of it shares. `motion` is key i+1's; `before` and `after`
// are the motions of the segments either side (key i's, key i+2's), which a Smooth segment's tangents must meet.
struct Seg {
    double h, hp, hn; // this segment's length in seconds, the one before's, the one after's
    bool has_prev, has_next;
    int motion, before, after;
    double e;                  // ease(motion, u)
    double h00, h10, h01, h11; // the cubic Hermite basis at u
};

// One channel of it: p0 and p1 are the segment's keys' values, pp and pn the keys' either side (when there are any).
double seg_value(const Seg& g, double p0, double p1, double pp, double pn) {
    if (g.motion != MOTION_SMOOTH) return p0 + (p1 - p0) * g.e;
    const double d = (p1 - p0) / g.h;
    double m0 = 0.0, m1 = 0.0;
    if (g.has_prev) {
        const double dp = (p0 - pp) / g.hp;
        m0              = g.before == MOTION_SMOOTH ? tangent(g.hp, g.h, dp, d) : matched(end_rate(g.before, true) * dp, d);
    }
    if (g.has_next) {
        const double dn = (pn - p1) / g.hn;
        m1              = g.after == MOTION_SMOOTH ? tangent(g.h, g.hn, d, dn) : matched(end_rate(g.after, false) * dn, d);
    }
    return g.h00 * p0 + g.h10 * g.h * m0 + g.h01 * p1 + g.h11 * g.h * m1;
}

Key default_key() {
    Key k{};
    k.kind    = KEY_FOLLOW;
    k.mm      = static_cast<float>(kNormalMm);
    k.azimuth = 180.0f;
    k.radius  = 6.5f;
    k.height  = 1.0f;
    key_fill(k);
    return k;
}

// The shot at t seconds as a key in the car's level frame (the evaluator: SPEC 7.5, and 25 for the motions). The
// key is in its segment's form with the other form unfilled, and its t and motion are not for keeping: shot_eval
// only poses it, and a key at the playhead fills in the rest.
Key eval_key(const Shot& s, double t) {
    const uint32_t n = std::min(s.count, static_cast<uint32_t>(kMaxKeys));
    if (n == 0) return default_key();
    if (!std::isfinite(t) || t <= s.keys[0].t || n == 1) return s.keys[0];
    if (t >= s.keys[n - 1].t) return s.keys[n - 1];
    uint32_t i = 0;
    while (i + 2 < n && t >= s.keys[i + 1].t) ++i;
    const Key& k0  = s.keys[i];
    const Key& k1  = s.keys[i + 1];
    const double t0 = k0.t, t1 = k1.t, h = t1 - t0;
    if (!(h > 1e-9)) return k1;
    const int motion = key_motion(k1);
    if (motion == MOTION_CUT) return k0; // it stays on the key before until this key's time
    const bool follow = k0.kind == KEY_FOLLOW && k1.kind == KEY_FOLLOW;

    // The four keys round the segment, all in its form, angles unwrapped along the way.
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
    const Seg g{h,
                hp,
                hn,
                has_prev,
                has_next,
                motion,
                has_prev ? key_motion(k0) : MOTION_SMOOTH,
                has_next ? key_motion(s.keys[i + 2]) : MOTION_SMOOTH,
                ease(motion, u),
                2 * u3 - 3 * u2 + 1,
                u3 - 2 * u2 + u,
                -2 * u3 + 3 * u2,
                u3 - u2};
    double v[6];
    for (int c = 0; c < 6; ++c) v[c] = seg_value(g, c0.v[c], c1.v[c], cp.v[c], cn.v[c]);

    Key r{};
    r.t  = static_cast<float>(t);
    r.mm = static_cast<float>(std::exp(v[5]));
    // 1.0: the roll, one more channel of the same kind
    r.roll = static_cast<float>(seg_value(g, k0.roll, k1.roll, has_prev ? s.keys[i - 1].roll : 0.0f,
                                          has_next ? s.keys[i + 2].roll : 0.0f));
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
    // SPEC 26: the lens, two more channels moving by the segment's motion. The aperture moves in stops, a key with it
    // off counting as f/64, and is on only where it comes out under f/45, so a move from off to f/2.8 opens up
    // smoothly. The focus moves in the logarithm of its distance; a key "on the car" counts as the car's distance
    // from this frame's eye, so a move between that and a fixed distance pulls focus smoothly, and between two keys
    // on the car it simply stays on the car (0), which tracks it.
    const Key& kp = has_prev ? s.keys[i - 1] : k0; // only read where there is a key before, or after
    const Key& kn = has_next ? s.keys[i + 2] : k1;
    const double stops = seg_value(g, aperture_stops(k0.aperture), aperture_stops(k1.aperture),
                                   aperture_stops(kp.aperture), aperture_stops(kn.aperture));
    r.aperture         = static_cast<float>(lens_aperture(std::exp(stops)));
    if (lens_focus(k0.focus) > 0 || lens_focus(k1.focus) > 0) {
        Key e = r;
        if (!follow) key_fill(e); // the eye's distance to the car's target point: an orbit's radius and height
        const double car = std::log(std::max(std::hypot(double{e.radius}, double{e.height}), kFocusMinM));
        auto lf          = [car](const Key& k) { return lens_focus(k.focus) > 0 ? std::log(lens_focus(k.focus)) : car; };
        r.focus          = static_cast<float>(lens_focus(std::exp(seg_value(g, lf(k0), lf(k1), lf(kp), lf(kn)))));
    }
    return r;
}

// ---- the shot and SHOT's state (SPEC 7.8) -------------------------------------------------------------------------------

Shot g_shot{};
int g_current     = -1;    // the key the bar shows
bool g_arrived    = false; // the camera got to the current key (a glide's end, an add): MOVED counts from here
bool g_to_key     = false; // a glide to the current key is under way
bool g_moved      = false;
bool g_moved_seen = false; // TIP_STICKS: the first MOVED since start-up

int g_play           = PLAY_NONE;
double g_play_base   = 0;    // play_t at g_play_since_ms (PLAYING), or play_t itself (PAUSED)
uint64_t g_play_since_ms = 0;
double g_play_t      = 0;    // seconds into the playback, unclamped (it runs on through PLAY_END_HOLD)
bool g_length_undo   = false; // this playback's shorter/longer already pushed its UNDO_LENGTH entry
bool g_done_pending  = false; // a refused play reports play_done on the next shot_frame (SCENE's Y comes back)
double g_play_shown  = 0;    // the shot's time the camera was last put on (a Cut key passed since is a cut)

// LENS's TIME row (SPEC 25.1), and the d-pad's press that both it and a paused playback's step run on with (25.3)
int g_time_run    = -1;    // the key whose run of TIME changes has its undo entry; -1: the next change starts a run
int g_time_reps   = 0;     // the d-pad's repeats since left or right went down
bool g_time_stuck = false; // it is at a limit and has said so: a held d-pad doesn't say it again

CarPose g_car{};
uint64_t g_now = 0;

UndoEntry g_undo[kUndoSteps]{};
int g_undo_top = 0; // the next free slot
int g_undo_n   = 0;
UndoEntry g_redo[kUndoSteps]{}; // 1.0: the states undone, newest last; cleared by any new change
int g_redo_n = 0;

double length_now() { return shot_length(g_shot); }

void error_sound() { hud_sound(FH2_SOUND_ERROR); }

// A key taken mid-glide is where the camera is now: the glide stops there, so the camera stays on the new key.
void stop_glide_here() {
    if (cam().gliding) cam_put(cam().pose);
}
void shutter() {
    hud_pulse();
    hud_sound(FH2_SOUND_SHUTTER);
}

int clamp_current(int c) {
    if (!g_shot.count) return -1;
    return std::clamp(c, 0, static_cast<int>(g_shot.count) - 1);
}

void glide_to_current(double seconds) {
    if (g_current < 0) return;
    cam_glide_key(g_shot.keys[g_current], g_car, seconds);
    g_to_key  = true;
    g_arrived = false;
    g_moved   = false;
}

double clock_play_t() {
    if (g_play == PLAY_PAUSED) return g_play_base;
    return g_play_base + static_cast<double>(g_now - g_play_since_ms) / 1000.0;
}

int nearest_key(double t) {
    int best      = 0;
    double best_d = 1e300;
    for (uint32_t i = 0; i < g_shot.count; ++i) {
        const double d = std::fabs(g_shot.keys[i].t - t);
        if (d < best_d) {
            best_d = d;
            best   = static_cast<int>(i);
        }
    }
    return best;
}

// Stop playing: on the key nearest the stop time, gliding there (SPEC 7.8).
void stop_here() {
    if (g_play == PLAY_NONE) return;
    const double t = std::min(g_play_t, length_now());
    g_play         = PLAY_NONE;
    g_length_undo  = false;
    g_current      = g_shot.count ? nearest_key(t) : -1;
    glide_to_current(kKeyGlideS);
    log_own("Director Mode stopped playing Shot 1 at %.2f s, on key %d.", t, g_current + 1);
}

// Y with fewer than two keys: line 2 already says so, so the tip only once and the ERROR sound always.
void refuse_play() {
    if (g_shot.count == 1) tip_post(TIP_ONE_MORE_KEY);
    error_sound();
}

void start_play() {
    notes_count(NC_PLAY);
    notes_event("Played the shot (%u keys, %.1f s).", g_shot.count, length_now());
    g_done_pending  = false; // an earlier refusal's play_done must not end this playback
    g_play          = PLAY_PLAYING;
    g_play_base     = 0;
    g_play_since_ms = g_now;
    g_play_t        = 0;
    g_length_undo   = false;
    g_to_key        = false;
    g_arrived       = false;
    g_moved         = false;
    g_play_shown    = 0;
    cam_glide(shot_eval(g_shot, g_car, 0.0), 0.0); // a cut to key 1
    tour_event(TOUR_PLAYED);
    log_own("Director Mode is playing Shot 1: %u keys, %.2f s.", g_shot.count, length_now());
}

// Shorter / longer while playing (SPEC 7.5): every key's time and the playhead scale together.
void change_length(int dir) {
    const double old = length_now();
    if (!(old > 0)) return;
    const double lo  = std::max(1.0, kMinLengthPerGap * (static_cast<double>(g_shot.count) - 1.0));
    const double now = clampd(old + dir * kLengthStep, lo, kMaxLength);
    if (std::fabs(now - old) < 1e-6) {
        error_sound(); // at a limit
        return;
    }
    if (!g_length_undo) {
        undo_push_shot(UNDO_LENGTH, 0);
        g_length_undo = true;
    }
    const double k = now / old;
    for (uint32_t i = 1; i + 1 < g_shot.count; ++i) g_shot.keys[i].t = static_cast<float>(g_shot.keys[i].t * k);
    g_shot.keys[0].t               = 0.0f;
    g_shot.keys[g_shot.count - 1].t = static_cast<float>(now);
    const double t = clock_play_t() * k;
    g_play_base    = t;
    g_play_since_ms = g_now;
    g_play_t       = t;
    g_play_shown *= k;
}

// Add a key after the current one (or key 1): SPEC 7.8's times.
void add_key() {
    if (g_shot.count >= static_cast<uint32_t>(kMaxKeys)) {
        tip_post(TIP_KEY_LIMIT);
        error_sound();
        log_own("Director Mode refused a 17th key: a shot holds up to 16.");
        return;
    }
    const int n  = static_cast<int>(g_shot.count);
    const int at = n == 0 ? 0 : (g_current < 0 ? n : g_current + 1); // the new key's index
    double t     = 0;
    bool push    = false;
    if (n > 0) {
        if (at >= n) {
            const double last = g_shot.keys[n - 1].t;
            if (last >= kMaxLength - 1e-6) {
                tip_post(TIP_LENGTH_LIMIT);
                error_sound();
                log_own("Director Mode refused a key after 2:00: a shot is 2:00 at most.");
                return;
            }
            t = std::min(last + kAddAfter, kMaxLength);
        } else {
            const double a = g_shot.keys[at - 1].t, b = g_shot.keys[at].t;
            if (b - a < kTightGap) {
                if (g_shot.keys[n - 1].t + kPushLater > kMaxLength + 1e-6) {
                    tip_post(TIP_LENGTH_LIMIT);
                    error_sound();
                    log_own("Director Mode refused a key: making room would take the shot past 2:00.");
                    return;
                }
                push = true;
                t    = (a + b + kPushLater) * 0.5;
            } else {
                t = (a + b) * 0.5;
            }
        }
    }
    undo_push_shot(UNDO_KEY_ADDED, at + 1);
    if (push)
        for (int i = at; i < n; ++i) g_shot.keys[i].t = static_cast<float>(g_shot.keys[i].t + kPushLater);
    for (int i = n; i > at; --i) g_shot.keys[i] = g_shot.keys[i - 1];
    g_shot.keys[at] = cam_key(g_car, static_cast<float>(t));
    stop_glide_here();
    g_shot.count    = static_cast<uint32_t>(n + 1);
    g_current       = at;
    g_arrived       = true;
    g_to_key        = false;
    g_moved         = false;
    shutter();
    log_own("Director Mode added key %d of %d at %.2f s.", at + 1, n + 1, t);
}

void replace_key() {
    if (g_current < 0) return;
    undo_push_shot(UNDO_KEY_REPLACED, g_current + 1);
    const uint8_t motion          = g_shot.keys[g_current].motion; // how the camera gets here stays the key's own
    g_shot.keys[g_current]        = cam_key(g_car, g_shot.keys[g_current].t);
    g_shot.keys[g_current].motion = motion;
    stop_glide_here();
    g_arrived              = true;
    g_to_key               = false;
    g_moved                = false;
    shutter();
    tip_post(TIP_REPLACED, g_current + 1);
    log_own("Director Mode replaced key %d of %u.", g_current + 1, g_shot.count);
}

void delete_key() {
    if (g_current < 0) return;
    const int at = g_current;
    undo_push_shot(UNDO_KEY_DELETED, at + 1);
    for (uint32_t i = static_cast<uint32_t>(at); i + 1 < g_shot.count; ++i) g_shot.keys[i] = g_shot.keys[i + 1];
    --g_shot.count;
    g_shot.keys[g_shot.count] = Key{};
    if (at == 0 && g_shot.count) {
        // Key 1 went: the shot still starts at 0:00.
        const float shift = g_shot.keys[0].t;
        for (uint32_t i = 0; i < g_shot.count; ++i) g_shot.keys[i].t -= shift;
        g_shot.keys[0].t = 0.0f;
    }
    g_current = g_shot.count ? std::min(at, static_cast<int>(g_shot.count) - 1) : -1;
    g_arrived = true; // the camera stays where it is
    g_to_key  = false;
    tip_post(TIP_DELETED, at + 1);
    log_own("Director Mode deleted key %d; the shot has %u keys.", at + 1, g_shot.count);
}

// The playback's step for this tick: the clock, the end, the hold, and the camera on the evaluator.
void playback_step(TabOut& out) {
    if (g_play == PLAY_NONE) return;
    g_play_t       = clock_play_t();
    const double L = length_now();
    if (g_play == PLAY_PLAYING && g_play_t >= L) g_play = PLAY_END_HOLD;
    if (g_play == PLAY_END_HOLD && g_play_t >= L + kEndHoldS) {
        g_play_t = L;
        stop_here(); // on the last key
        out.play_done = true;
        return;
    }
    const double t = std::min(g_play_t, L);
    const Pose p   = shot_eval(g_shot, g_car, t);
    // A Cut key passed since the last frame is a jump: the override resets the motion blur for it (SPEC 7.3.4).
    // Passed either way: a paused playback's step goes back as well.
    const double lo = std::min(g_play_shown, t), hi = std::max(g_play_shown, t);
    bool cut        = false;
    for (uint32_t i = 1; i < g_shot.count; ++i)
        cut = cut || (key_motion(g_shot.keys[i]) == MOTION_CUT && g_shot.keys[i].t > lo && g_shot.keys[i].t <= hi);
    if (cut) cam_glide(p, 0.0);
    else cam_put(p);
    g_play_shown = t;
}

// ---- a key's time and motion (LENS's rows), and a key at the playhead (SPEC 25) --------------------------------------

// Previous / next key (SPEC 7.8): MOVED and left goes back to the current key first; the ERROR sound at an end.
void step_key(int dir, bool moved) {
    if (dir < 0) {
        if (moved) glide_to_current(kKeyGlideS);
        else if (g_current > 0) {
            --g_current;
            glide_to_current(kKeyGlideS);
        } else error_sound();
    } else if (g_current + 1 < static_cast<int>(g_shot.count)) {
        ++g_current;
        glide_to_current(kKeyGlideS);
    } else error_sound();
}

// The step of a d-pad press that runs on (TIME, a paused playhead): 0.1 s, and 0.5 s once it has repeated more than
// kTimeFastAfter times. `edge`: the d-pad went down this tick (else it's a repeat).
double held_step(bool edge) {
    if (edge) {
        g_time_reps  = 0;
        g_time_stuck = false;
    } else ++g_time_reps;
    return g_time_reps > kTimeFastAfter ? kTimeStepFast : kTimeStep;
}
// From v, the next multiple of `step` that way.
double next_step(double v, double step, int dir) {
    const double q = v / step;
    return dir > 0 ? (std::floor(q + 1e-3) + 1.0) * step : (std::ceil(q - 1e-3) - 1.0) * step;
}

// Left and right while a playback is paused (SPEC 25.3): the playhead to the next 0.1 s that way (0.5 s once the
// repeat has run on), within the shot; the ERROR sound at an end, once a press. The shot isn't changed.
// playback_step then puts the camera on the evaluator there, and a key at the playhead lands there.
void step_playhead(int dir, bool edge) {
    const double step = held_step(edge);
    const double t    = clampd(clock_play_t(), 0.0, length_now());
    const double want = clampd(next_step(t, step, dir), 0.0, length_now());
    if (!((want - t) * dir > 1e-4)) {
        if (!g_time_stuck) error_sound();
        g_time_stuck = true;
        return;
    }
    g_time_stuck = false;
    g_play_base  = want;
}

// TIME: the gap from the key before, to the next step that way; the keys after move with it, their own gaps kept.
// `edge`: the d-pad went down this tick (else it's a repeat: after kTimeFastAfter of them the step is 0.5 s).
void change_time(int dir, bool edge) {
    const double step = held_step(edge);
    const int k = g_current;
    const int n = static_cast<int>(g_shot.count);
    // A limit says so once a press, not on every repeat: 2:00 with its tip, the others with the ERROR sound alone.
    auto refuse = [](bool length) {
        if (!g_time_stuck) {
            if (length) tip_post(TIP_LENGTH_LIMIT);
            error_sound();
        }
        g_time_stuck = true;
    };
    if (k <= 0 || k >= n) return refuse(false); // key 1 is always at 0:00
    const double gap = static_cast<double>(g_shot.keys[k].t) - g_shot.keys[k - 1].t;
    double want      = next_step(gap, step, dir);
    if (dir > 0) want = std::min(want, gap + kMaxLength - length_now()); // the shot is 2:00 at most
    else want = std::max(want, kMinGap);
    if (!((want - gap) * dir > 1e-4)) return refuse(dir > 0);
    if (g_time_run != k) {
        undo_push_shot(UNDO_KEY_TIME, k + 1); // one entry for the whole run of changes to this key's time
        g_time_run = k;
    }
    g_time_stuck  = false;
    const float d = static_cast<float>(want - gap);
    for (int i = k; i < n; ++i) g_shot.keys[i].t += d;
    if (g_shot.keys[n - 1].t > static_cast<float>(kMaxLength)) g_shot.keys[n - 1].t = static_cast<float>(kMaxLength);
    log_own("Director Mode moved key %d to %.2f s, %.2f s after key %d%s.", k + 1, g_shot.keys[k].t, want, k,
            k + 1 < n ? "; the keys after it moved with it" : "");
}

// MOTION: how the camera gets to this key, stepping through the six (wrapping). Each change is an undo entry.
void change_motion(int dir) {
    const int k = g_current;
    if (k <= 0 || k >= static_cast<int>(g_shot.count)) { // key 1 has none: nothing moves into it
        error_sound();
        return;
    }
    static const char* const kNames[MOTION_COUNT] = {"Smooth", "Linear", "Ease in", "Ease out", "Ease in and out", "Cut"};
    undo_push_shot(UNDO_KEY_MOTION, k + 1);
    const int m           = (key_motion(g_shot.keys[k]) + dir + MOTION_COUNT) % MOTION_COUNT;
    g_shot.keys[k].motion = static_cast<uint8_t>(m);
    log_own("Director Mode set key %d's motion to %s.", k + 1, kNames[m]);
}

// A held on a paused playback (SPEC 25): a key at the paused moment, on the path as it is, so nothing jumps. The
// playback stops with that key current, as a normal add. (A saved slot playing is refused by the session: it knows.)
void key_at_playhead(TabOut& out) {
    const int n    = static_cast<int>(g_shot.count);
    const double t = clampd(clock_play_t(), 0.0, length_now());
    if (n >= kMaxKeys) {
        tip_post(TIP_KEY_LIMIT);
        error_sound();
        log_own("Director Mode refused a 17th key: a shot holds up to 16.");
        return;
    }
    int at = n; // the new key's index: before the first key later than t
    for (int i = n - 1; i >= 0; --i) {
        if (std::fabs(g_shot.keys[i].t - t) < kMinGap - 1e-6) {
            tip_post(TIP_KEY_HERE, 0);
            error_sound();
            log_own("Director Mode refused a key at %.2f s: key %d is within %.1f s of it.", t, i + 1, kMinGap);
            return;
        }
        if (g_shot.keys[i].t > t) at = i;
    }
    Key k    = eval_key(g_shot, t);
    k.t      = static_cast<float>(t);
    k.motion = MOTION_SMOOTH; // the key after it keeps its own
    key_fill(k);
    undo_push_shot(UNDO_KEY_ADDED, at + 1);
    for (int i = n; i > at; --i) g_shot.keys[i] = g_shot.keys[i - 1];
    g_shot.keys[at] = k;
    g_shot.count    = static_cast<uint32_t>(n + 1);
    g_play          = PLAY_NONE;
    g_length_undo   = false;
    g_current       = at;
    glide_to_current(kKeyGlideS); // the camera is there already: this gives it the key's zoom and Follow setting
    shutter();
    out.play_done    = true;
    out.stay_on_shot = true;
    log_own("Director Mode added key %d of %d at the paused moment, %.2f s, and stopped playing there.", at + 1, n + 1,
            t);
}

// The buttons with a hold now (SPEC 5.2, 5.3), for the next tick.
uint32_t holds_now() {
    if (g_play == PLAY_PAUSED) return bit(BTN_A); // 0.2.4: A held is a key at the playhead; its tap carries on
    if (g_play != PLAY_NONE) return 0u;
    return (g_shot.count ? bit(BTN_A) | bit(BTN_X) | bit(BTN_R3) : bit(BTN_R3)) |
           (g_shot.count >= 2 ? bit(BTN_Y) : 0u); // 1.0: Y held is Action
}

} // namespace

// =====================================================================================================================
// The evaluator (SPEC 7.5, 25)
// =====================================================================================================================

Pose shot_eval(const Shot& s, const CarPose& car, double t) { return key_pose(eval_key(s, t), car); }

// =====================================================================================================================
// SHOT (SPEC 7.8)
// =====================================================================================================================

void shot_load(const Shot& s) {
    g_shot = s;
    if (g_shot.count > static_cast<uint32_t>(kMaxKeys)) g_shot.count = kMaxKeys;
    g_current = g_shot.count ? static_cast<int>(g_shot.count) - 1 : -1;
    g_arrived = false;
    g_to_key  = false;
    g_moved   = false;
    g_play    = PLAY_NONE;
    g_time_run = -1; // another shot: a change of TIME is a new entry
}

const Shot& shot_get() { return g_shot; }

void shot_enter(const Frame& f, bool from_lens) {
    g_car          = f.car;
    g_now          = f.now_ms;
    g_done_pending = false; // a refusal heard on another tab is old news here
    g_current = clamp_current(g_current);
    g_moved   = false;
    // From LENS, a camera the player changed there (zoom, roll, focus, aperture, or flown) stays as it is, so the key
    // added or replaced next keeps it, as LENS's line 2 says (SPEC 25.1): SHOT shows MOVED. A glide LENS's KEY row
    // started, or a camera still on the key, is an ordinary entry.
    if (from_lens && g_current >= 0 && !cam().gliding && !cam_at_key(g_shot.keys[g_current], g_car)) {
        g_arrived = true;
        g_to_key  = false;
    } else if (g_current >= 0) glide_to_current(kKeyGlideS);
    else g_arrived = false;
}

void shot_frame(const Frame& f, TabOut& out) {
    out   = TabOut{};
    g_car = f.car;
    g_now = f.now_ms;
    if (g_done_pending) {
        out.play_done  = true;
        g_done_pending = false;
    }
    const Buttons& b = f.in.b;
    const uint32_t press = b.pressed;

    // ---- playing: A pauses and carries on (held while paused: a key there), left/right shorter and longer (paused:
    // the playhead steps), Y or B stops (SPEC 5.3, 25) ----
    if (g_play != PLAY_NONE) {
        if (press & (bit(BTN_Y) | bit(BTN_B))) {
            g_play_t = clock_play_t();
            stop_here();
            out.play_done = true;
        } else if (g_play == PLAY_PAUSED && (b.held & bit(BTN_A))) {
            key_at_playhead(out); // 0.2.4: a key at the paused moment; the playback stops on it (or it's refused)
            playback_step(out);
        } else {
            // While paused A has a hold (a key at the playhead), so carrying on is its tap, on the release. The
            // press that paused acted on its way down, so input gives neither a tap nor a hold for it (SPEC 5.2).
            if (g_play == PLAY_PLAYING && (press & bit(BTN_A))) {
                g_play_base = clock_play_t();
                g_play      = PLAY_PAUSED;
            } else if (g_play == PLAY_PAUSED && ((press | b.tapped) & bit(BTN_A))) {
                g_play_since_ms = g_now;
                g_play          = PLAY_PLAYING;
            }
            if (g_play == PLAY_PLAYING || g_play == PLAY_PAUSED) {
                const uint32_t lr = press | b.repeat;
                const int dir     = lr & bit(BTN_LEFT) ? -1 : lr & bit(BTN_RIGHT) ? +1 : 0;
                // Paused, they step the playhead and the shot's length stays as it is (SPEC 25.3).
                if (dir && g_play == PLAY_PAUSED) step_playhead(dir, (press & (bit(BTN_LEFT) | bit(BTN_RIGHT))) != 0);
                else if (dir) change_length(dir);
            }
            playback_step(out);
        }
        out.busy      = g_play != PLAY_NONE;
        out.hold_mask = holds_now();
        return;
    }

    // ---- not playing ----
    if (g_to_key && !cam().gliding) {
        g_to_key  = false;
        g_arrived = true; // the glide to the current key ended
    }
    g_current = clamp_current(g_current);

    // The camera's own buttons, as on every free-flying tab (SPEC 5.3).
    if (b.tapped & bit(BTN_R3)) cam_set_follow(!cam().follow, g_car);
    if (b.held & bit(BTN_R3)) cam_back_to_car(g_car);
    if ((press | b.tapped) & bit(BTN_L3)) cam_cycle_speed(+1); // a tap: L3 held opens the card
    if (f.in.speed_step < 0) cam_cycle_speed(-1);
    else if (f.in.speed_step > 0) cam_cycle_speed(+2);
    const uint32_t ud = press | b.repeat;
    if (ud & bit(BTN_UP)) cam_zoom(+1, kZoomS);
    else if (ud & bit(BTN_DOWN)) cam_zoom(-1, kZoomS);

    if (g_shot.count == 0) {
        if (press & bit(BTN_A)) add_key();
        else if (press & bit(BTN_Y)) error_sound();
    } else {
        if (b.tapped & bit(BTN_A)) add_key();
        else if (b.held & bit(BTN_A)) replace_key();
        else if (b.held & bit(BTN_X)) delete_key();
        else if (press & bit(BTN_LEFT)) step_key(-1, g_moved);
        else if (press & bit(BTN_RIGHT)) step_key(+1, g_moved);
        else if ((b.held & bit(BTN_Y)) || f.in.action) {
            out.action = true; // the session's countdown, then this shot (1.0); it refuses a shot under 2 keys
        } else if ((press | b.tapped) & bit(BTN_Y)) {
            if (g_shot.count >= 2) start_play();
            else refuse_play();
        }
    }
    if (g_play == PLAY_NONE && (press & bit(BTN_B))) out.leave = true; // B at the top of the tab

    if (g_play == PLAY_NONE) cam_fly(f);
    else playback_step(out); // Y started a playback this tick: its first frame

    // MOVED (SPEC 7.8): off the current key after arriving on it. Judged on the pose the camera showed last.
    const bool was = g_moved;
    g_moved = g_play == PLAY_NONE && g_arrived && g_current >= 0 && !cam_at_key(g_shot.keys[g_current], g_car);
    if (g_moved && !was && !g_moved_seen) {
        g_moved_seen = true;
        tip_post(TIP_STICKS, g_current + 1);
    }

    out.busy      = g_play != PLAY_NONE;
    out.hold_mask = holds_now();
}

void shot_play(const Frame& f) {
    g_car = f.car;
    g_now = f.now_ms;
    if (g_shot.count < 2) {
        // SCENE's Y: SCENE's line 2 doesn't say what's missing, so a refusal that always shows (with its ERROR).
        tip_post(TIP_PLAY_REFUSED, static_cast<int>(g_shot.count));
        error_sound();
        g_done_pending = true; // the session hears play_done next tick (SCENE's Y goes back to SCENE)
        return;
    }
    start_play();
    TabOut ignored{};
    playback_step(ignored);
}

void shot_stop() { stop_here(); }

void shot_restore(const Shot& s) {
    g_shot = s;
    if (g_shot.count > static_cast<uint32_t>(kMaxKeys)) g_shot.count = kMaxKeys;
    g_current = clamp_current(g_current); // the camera stays where it is, so this usually reads MOVED
    g_arrived = g_current >= 0;
    g_to_key  = false;
    g_play    = PLAY_NONE;
    g_time_run = -1; // an undo or a redo ends a run of TIME changes: the next one is a new entry
}

bool shot_keep(const Shot& keys, int slot) {
    if (keys.count == 0) return false;
    if (g_play != PLAY_NONE) {
        g_play        = PLAY_NONE;
        g_length_undo = false;
    }
    if (slot > 0) undo_push_shot(UNDO_SLOT_OPENED, slot);
    else undo_push_shot(UNDO_RECIPE_KEPT, static_cast<int>(keys.count));
    g_shot = keys;
    if (g_shot.count > static_cast<uint32_t>(kMaxKeys)) g_shot.count = kMaxKeys;
    g_current = static_cast<int>(g_shot.count) - 1;
    g_arrived = false; // shot_enter glides to it
    g_to_key  = false;
    g_moved   = false;
    return true;
}

int shot_current() { return g_current; }
bool shot_moved() { return g_moved; }
int shot_play_state() { return g_play; }
double shot_play_t() { return g_play == PLAY_NONE ? 0.0 : clampd(g_play_t, 0.0, length_now()); }

// LENS's KEY, TIME and MOTION rows (SPEC 25.1). They act on the current key wherever the camera is: off SHOT nothing
// judges MOVED each tick, so KEY judges it here (at rest, and not on the key), and left then goes back to the key
// first, as SHOT's d-pad does.
void shot_key_row(const Frame& f, int row, int dir, bool edge) {
    g_car     = f.car;
    g_now     = f.now_ms;
    g_current = clamp_current(g_current);
    if (!dir || g_play != PLAY_NONE) return;
    if (g_current < 0) { // no key yet: the rows are grey
        if (edge) error_sound();
        return;
    }
    if (row == LENS_TIME) change_time(dir, edge);
    else if (!edge) return; // only TIME runs on while the d-pad is held
    else if (row == LENS_KEY) step_key(dir, !cam().gliding && !cam_at_key(g_shot.keys[g_current], g_car));
    else if (row == LENS_MOTION) change_motion(dir);
}

void shot_key_run_end() { g_time_run = -1; }

// =====================================================================================================================
// Vista's cards on cue (0.2.3; vista_shots.h)
// =====================================================================================================================

namespace {
// What Vista was last told, so the one call saying the shot stopped names the same shot and where it had got to.
bool g_told        = false;
uint32_t g_told_id = 0;
float g_told_at = 0, g_told_length = 0;
} // namespace

void shot_tell(bool open, int slot, const char* name, bool clean) {
    const bool playing = open && g_play != PLAY_NONE;
    const uint32_t id  = slot > 0 ? static_cast<uint32_t>(slot) : 0u;
    if (g_told && (!playing || id != g_told_id)) { // it stopped (or another shot plays already): said once
        g_told = false;
        vista_shot(g_told_id, nullptr, g_told_at, g_told_length, 0);
    }
    if (!playing) return;
    if (!g_told) vista_find(); // a playback starts: Vista is looked for here, as it starts after Director Mode
    g_told        = true;
    g_told_id     = id;
    g_told_length = static_cast<float>(length_now());
    // 0..length: the hold on the last key (PLAY_END_HOLD) reads the length itself, still as playing.
    g_told_at = static_cast<float>(shot_play_t());
    vista_shot(id, name, g_told_at, g_told_length,
               (g_play == PLAY_PAUSED ? VISTA_SHOT_PAUSED : VISTA_SHOT_PLAYING) | (clean ? VISTA_SHOT_CLEAN : 0u));
}

// =====================================================================================================================
// Undo (SPEC 7.7): a ring of kUndoSteps, newest on top; the 21st push drops the oldest
// =====================================================================================================================

namespace {
void undo_push(const UndoEntry& e) {
    g_undo[g_undo_top] = e;
    g_undo_top         = (g_undo_top + 1) % kUndoSteps;
    if (g_undo_n < kUndoSteps) ++g_undo_n;
    g_time_run = -1; // any change ends a run of TIME changes (change_time marks its own run after this)
}
} // namespace

void undo_push_shot(int what, int a) {
    UndoEntry e{};
    e.kind = UNDO_SHOT;
    e.what = what;
    e.a    = a;
    e.shot = g_shot;
    undo_push(e);
    g_redo_n = 0; // a new change: what was undone can't be redone over it
    notes_change(what, a);
}

void undo_push_scene(const SceneValues& before, int what) {
    UndoEntry e{};
    e.kind  = UNDO_SCENE;
    e.what  = what;
    e.scene = before;
    undo_push(e);
    g_redo_n = 0;
    notes_change(what, 0);
}

void undo_push_entry(const UndoEntry& e) { undo_push(e); }

void undo_push_change(const UndoEntry& e) {
    undo_push(e);
    g_redo_n = 0;
    notes_change(e.what, e.a);
}

void redo_push(const UndoEntry& e) {
    if (g_redo_n == kUndoSteps) { // as the undo ring: the oldest goes
        for (int i = 1; i < kUndoSteps; ++i) g_redo[i - 1] = g_redo[i];
        --g_redo_n;
    }
    g_redo[g_redo_n++] = e;
}

bool redo_pop(UndoEntry& out) {
    if (g_redo_n == 0) return false;
    out = g_redo[--g_redo_n];
    return true;
}

int redo_depth() { return g_redo_n; }

bool undo_pop(UndoEntry& out) {
    if (g_undo_n == 0) return false;
    g_undo_top = (g_undo_top + kUndoSteps - 1) % kUndoSteps;
    out        = g_undo[g_undo_top];
    --g_undo_n;
    return true;
}

int undo_depth() { return g_undo_n; }

void undo_clear() {
    g_undo_n   = 0;
    g_undo_top = 0;
    g_redo_n   = 0;
    g_time_run = -1;
}

} // namespace dm
