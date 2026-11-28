// Director Mode: the twelve recipes and RECIPES' frame.
// Owner: camera (SPEC.txt section 17). What it does: SPEC.txt section 7.6. Every declaration it shares is in
// director.hpp.
//
// A recipe is a little shot in the car's level frame: a still is one key, a move two or three. They are placed round
// the car's target point T (its position + TargetHeight up) by the evaluator, so they frame the car wherever it is.
// The sticks adjust the recipe as it plays (SPEC 7.6.3) and A keeps it, adjusted, as Shot 1. Game thread only.
#include "director.hpp"

#include <algorithm>
#include <cmath>

#define MID "\xC2\xB7" // U+00B7, the middle dot (one UTF-16 unit)

namespace dm {
namespace {

// ---- the table (SPEC 7.6.1) ---------------------------------------------------------------------------------------------

struct FollowDef {
    float t, az, r, h, fy, fp, mm; // seconds, degrees, metres above T, degrees, mm
};
struct FreeDef {
    float t, x, y, z, yaw, pitch, mm; // seconds; metres from the car's position; degrees; mm
};
struct RecipeDef {
    const char* name;
    const char* line2;
    int key_count;
    bool free;
    FollowDef f[3];
    FreeDef e[3];
};

// Stills: one KEY_FOLLOW key at t = 0. Moves: KEY_FOLLOW unless marked free. Everything is the spec's, as given.
const RecipeDef kStills[kRecipesPerGroup] = {
    {"HERO", "Front corner, low " MID " a still", 1, false, {{0, 35, 5.5f, -0.15f, 0, 2, 28}}, {}},
    {"REAR QUARTER", "Rear corner, eye level " MID " a still", 1, false, {{0, 145, 6.0f, 0.5f, 0, 0, 35}}, {}},
    {"PROFILE", "Side on, long lens " MID " a still", 1, false, {{0, 90, 10.0f, 0.2f, 0, 0, 50}}, {}},
    {"HEAD ON", "Straight ahead, low " MID " a still", 1, false, {{0, 0, 8.0f, -0.1f, 0, 0, 70}}, {}},
    {"OVERHEAD", "High above, looking down " MID " a still", 1, false, {{0, 170, 3.0f, 8.4f, 0, 0, 24}}, {}},
    {"LOW REAR", "Behind, at ground level " MID " a still", 1, false, {{0, 180, 5.0f, -0.3f, 0, 3, 24}}, {}},
};
const RecipeDef kMoves[kRecipesPerGroup] = {
    {"ORBIT", "Half circle, clockwise " MID " 8 s " MID " makes 3 keys", 3, false,
     {{0, 0, 6.5f, 0.6f, 0, 0, 28}, {4, 90, 6.5f, 0.6f, 0, 0, 28}, {8, 180, 6.5f, 0.6f, 0, 0, 28}}, {}},
    {"PUSH IN", "Slowly closer from the front " MID " 6 s " MID " makes 2 keys", 2, false,
     {{0, 20, 14.0f, 0.4f, 0, 0, 35}, {6, 20, 5.5f, 0.0f, 0, 0, 35}}, {}},
    {"PULL BACK", "Rise and pull away " MID " 8 s " MID " makes 2 keys", 2, false,
     {{0, 200, 4.0f, 0.4f, 0, 0, 28}, {8, 200, 16.0f, 7.0f, 0, 0, 24}}, {}},
    {"CRANE UP", "Straight up beside the car " MID " 6 s " MID " makes 2 keys", 2, false,
     {{0, 70, 5.5f, -0.3f, 0, 0, 28}, {6, 70, 5.5f, 5.5f, 0, 0, 28}}, {}},
    {"SLIDE BY", "Along the side, front to back " MID " 8 s " MID " makes 2 keys", 2, true, {},
     {{0, 3.8f, 0.9f, 4.5f, -90, -3, 35}, {8, 3.8f, 0.9f, -4.5f, -90, -3, 35}}},
    {"REVEAL", "Turn from the road to the car " MID " 6 s " MID " makes 2 keys", 2, false,
     {{0, 45, 7.5f, 0.6f, 60, 0, 28}, {6, 45, 7.5f, 0.6f, 0, 0, 28}}, {}},
};

constexpr double kOpenEaseS    = 0.8; // from the game's camera into HERO
constexpr double kChangeGlideS = 0.4; // a still, and a recipe's start when the tab is entered
constexpr double kLoopHoldS    = 0.5; // a move holds its last key this long, then cuts to its start

constexpr double kRate[3]      = {0.4, 1.0, 2.5}; // the speed's factors (SPEC 7.3.2)
constexpr double kOrbitRate    = 60.0;            // azimuth, degrees a second
constexpr double kRadiusRate   = 0.8;             // radius_scale x exp(-ly * 0.8 * dt)
constexpr double kHeightRate   = 1.5;             // metres a second
constexpr double kFrameRate    = 40.0;            // degrees a second
constexpr double kScaleMin = 0.4, kScaleMax = 3.0, kHeightMin = -1.0, kHeightMax = 10.0, kFrameMax = 25.0;
constexpr double kFeelTau[3]   = {0.25, 0.12, 0.04};
constexpr double kTourStickS   = 0.5; // TOUR_STICKS after this long of the left stick past half-way

Recipe g_table[GROUP_COUNT][kRecipesPerGroup]{};
bool g_table_built = false;
double g_table_th  = 0;

double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

void build_table() {
    const double th = settings().target_height;
    // Built for this TargetHeight already (the keys' other forms depend on it; it never changes after start-up).
    if (g_table_built && (g_table_th == th || (std::isnan(th) && std::isnan(g_table_th)))) return;
    g_table_built = true;
    for (int g = 0; g < GROUP_COUNT; ++g) {
        for (int i = 0; i < kRecipesPerGroup; ++i) {
            const RecipeDef& d = g == GROUP_STILLS ? kStills[i] : kMoves[i];
            Recipe& r          = g_table[g][i];
            r                  = Recipe{};
            r.name             = d.name;
            r.line2            = d.line2;
            r.group            = g;
            r.key_count        = d.key_count;
            for (int k = 0; k < d.key_count; ++k) {
                Key key{};
                if (d.free) {
                    const FreeDef& e = d.e[k];
                    key.t            = e.t;
                    key.kind         = KEY_FREE;
                    key.ex           = e.x;
                    key.ey           = e.y;
                    key.ez           = e.z;
                    key.yaw          = e.yaw;
                    key.pitch        = e.pitch;
                    key.mm           = e.mm;
                } else {
                    const FollowDef& f = d.f[k];
                    key.t              = f.t;
                    key.kind           = KEY_FOLLOW;
                    key.azimuth        = f.az;
                    key.radius         = f.r;
                    key.height         = f.h;
                    key.frame_yaw      = f.fy;
                    key.frame_pitch    = f.fp;
                    key.mm             = f.mm;
                }
                key_fill(key);
                r.keys[k] = key;
            }
        }
    }
    g_table_th = th;
}

// ---- RECIPES' state -------------------------------------------------------------------------------------------------------

int g_group = GROUP_STILLS;
int g_index = 0;
int g_last[GROUP_COUNT] = {0, 0}; // each group's last recipe (D-pad down and up go back to it)
RecipeAdjust g_adj{0, 1, 0, 0, 0};
double g_sm[6]   = {};    // the smoothed sticks (Camera feel)
bool g_paused    = false; // a move, paused with Y
bool g_waiting   = false; // a glide to the recipe's start is under way; a move starts when it ends
double g_base    = 0;     // a move's time at g_since_ms
uint64_t g_since_ms = 0;
double g_t       = 0;     // seconds into the move, run on into the loop's hold
double g_stick_s = 0;     // the left stick past half-way, in total (the tour's step 2)
bool g_stick_toured = false;
CarPose g_car{};
uint64_t g_now = 0;

const Recipe& current() { return recipe(g_group, g_index); }
bool on_move() { return g_group == GROUP_MOVES; }
double move_length() { return on_move() ? current().keys[current().key_count - 1].t : 0.0; }

void reset_adjust() { g_adj = RecipeAdjust{0, 1, 0, 0, 0}; }

Shot adjusted() {
    Shot s{};
    recipe_keys(current(), g_adj, s);
    return s;
}

// The recipe from its start: a glide (a still, or a tab entered) or a cut (a move chosen with the d-pad).
void show(double glide_s) {
    g_base      = 0;
    g_t         = 0;
    g_since_ms  = g_now;
    const Shot s = adjusted();
    const Pose p = shot_eval(s, g_car, 0.0);
    if (glide_s > 0) {
        cam_glide(p, glide_s);
        g_waiting = true;
    } else {
        cam_glide(p, 0.0); // a cut (SPEC 7.3.4: a recipe move starting)
        g_waiting = false;
    }
}

void choose(int group, int index, double glide_s) {
    g_group         = std::clamp(group, 0, GROUP_COUNT - 1);
    g_index         = ((index % kRecipesPerGroup) + kRecipesPerGroup) % kRecipesPerGroup;
    g_last[g_group] = g_index;
    g_paused        = false;
    reset_adjust();
    show(on_move() ? glide_s : (glide_s > 0 ? glide_s : kChangeGlideS));
}

void smooth(const Sticks& s, double dt) {
    const int feel  = live_feel().load(std::memory_order_relaxed);
    const double tau = kFeelTau[feel >= FEEL_SMOOTH && feel <= FEEL_SNAPPY ? feel : FEEL_SMOOTH];
    const double raw[6] = {s.lx, s.ly, s.rx, s.ry, s.lt, s.rt};
    const double a      = 1.0 - std::exp(-dt / tau);
    for (int i = 0; i < 6; ++i) {
        const double in = std::isfinite(raw[i]) ? clampd(raw[i], -1, 1) : 0.0;
        g_sm[i] += (in - g_sm[i]) * a;
        if (in == 0 && std::fabs(g_sm[i]) < 1e-3) g_sm[i] = 0;
    }
}

// The sticks shape the recipe (SPEC 7.6.3).
void adjust(const Frame& f, double dt) {
    smooth(f.in.s, dt);
    const int sp      = std::clamp(cam().speed, static_cast<int>(SPEED_SLOW), static_cast<int>(SPEED_FAST));
    const double k    = kRate[sp];
    const double kb   = (f.in.fast ? 3.0 : 1.0) * (f.in.precise ? 0.3 : 1.0);
    const double look = std::isfinite(settings().look_speed) ? clampd(settings().look_speed, 0.25, 4.0) : 1.0;
    const double my   = std::isfinite(f.in.s.mouse_yaw) ? f.in.s.mouse_yaw : 0.0;
    const double mp   = std::isfinite(f.in.s.mouse_pitch) ? f.in.s.mouse_pitch : 0.0;
    g_adj.azimuth += g_sm[0] * kOrbitRate * k * kb * dt;
    g_adj.radius_scale = clampd(g_adj.radius_scale * std::exp(-g_sm[1] * kRadiusRate * k * kb * dt), kScaleMin, kScaleMax);
    g_adj.height       = clampd(g_adj.height + (g_sm[5] - g_sm[4]) * kHeightRate * k * kb * dt, kHeightMin, kHeightMax);
    g_adj.frame_yaw    = clampd(g_adj.frame_yaw + g_sm[2] * kFrameRate * k * look * dt + my, -kFrameMax, kFrameMax);
    g_adj.frame_pitch  = clampd(g_adj.frame_pitch + g_sm[3] * kFrameRate * k * look * dt + mp, -kFrameMax, kFrameMax);
    // The tour's step 2: the left stick, raw, past half-way for half a second in all.
    if (std::hypot(f.in.s.lx, f.in.s.ly) > 0.5) g_stick_s += dt;
    if (!g_stick_toured && g_stick_s >= kTourStickS) {
        g_stick_toured = true;
        tour_event(TOUR_STICKS);
    }
}

void keep(TabOut& out) {
    const Shot s = adjusted();
    if (!shot_keep(s)) return;
    hud_pulse();
    hud_sound(FH2_SOUND_SHUTTER);
    tip_post(TIP_KEPT, static_cast<int>(s.count));
    tour_event(TOUR_KEPT);
    out.to_shot = true;
    log_own("Director Mode kept the recipe %s as Shot 1 (%u keys, %.1f s).", current().name, s.count,
            shot_length(s));
}

} // namespace

// =====================================================================================================================
// The recipes (SPEC 7.6.1)
// =====================================================================================================================

const Recipe& recipe(int group, int index) {
    build_table();
    group = std::clamp(group, 0, GROUP_COUNT - 1);
    index = std::clamp(index, 0, kRecipesPerGroup - 1);
    return g_table[group][index];
}

void recipe_keys(const Recipe& r, const RecipeAdjust& a, Shot& out) {
    out       = Shot{};
    const int n = std::clamp(r.key_count, 0, 3);
    out.count = static_cast<uint32_t>(n);
    const double scale = std::isfinite(a.radius_scale) && a.radius_scale > 0 ? a.radius_scale : 1.0;
    const double daz   = std::isfinite(a.azimuth) ? a.azimuth : 0.0;
    const double dh    = std::isfinite(a.height) ? a.height : 0.0;
    const double dfy   = std::isfinite(a.frame_yaw) ? a.frame_yaw : 0.0;
    const double dfp   = std::isfinite(a.frame_pitch) ? a.frame_pitch : 0.0;
    for (int i = 0; i < n; ++i) {
        Key k = r.keys[i];
        if (k.kind == KEY_FOLLOW) {
            k.azimuth     = static_cast<float>(k.azimuth + daz);
            k.radius      = static_cast<float>(clampd(k.radius * scale, 1.0, 3000.0));
            k.height      = static_cast<float>(k.height + dh);
            k.frame_yaw   = static_cast<float>(k.frame_yaw + dfy);
            k.frame_pitch = static_cast<float>(k.frame_pitch + dfp);
        } else {
            // A free key turns with the azimuth round the vertical through T (clockwise from above), its
            // horizontal distance from T scales, its height adds, and its look turns with it.
            const double c = std::cos(rad(daz)), s = std::sin(rad(daz));
            const double x = k.ex * c + k.ez * s, z = k.ez * c - k.ex * s;
            k.ex    = static_cast<float>(x * scale);
            k.ez    = static_cast<float>(z * scale);
            k.ey    = static_cast<float>(k.ey + dh);
            k.yaw   = static_cast<float>(k.yaw + daz + dfy);
            k.pitch = static_cast<float>(clampd(k.pitch + dfp, -85.0, 85.0));
        }
        k.mm = static_cast<float>(clampd(std::isfinite(k.mm) ? k.mm : kNormalMm, kMinMm, kMaxMm));
        key_fill(k);
        out.keys[i] = k;
    }
}

// =====================================================================================================================
// RECIPES (SPEC 7.6.2)
// =====================================================================================================================

void recipes_open(const Frame& f) {
    g_car          = f.car;
    g_now          = f.now_ms;
    g_stick_s      = 0;
    g_stick_toured = false;
    for (double& v : g_sm) v = 0;
    cam_set_follow(true, f.car); // RECIPES is always Follow car
    g_group         = GROUP_STILLS;
    g_index         = 0;
    g_last[g_group] = 0;
    g_paused        = false;
    reset_adjust();
    show(kOpenEaseS); // HERO, eased in from the game's camera
}

void recipes_enter(const Frame& f) {
    g_car = f.car;
    g_now = f.now_ms;
    for (double& v : g_sm) v = 0;
    cam_set_follow(true, f.car);
    g_paused = false;
    show(kChangeGlideS); // the current recipe from its start
}

void recipes_frame(const Frame& f, TabOut& out) {
    out   = TabOut{};
    g_car = f.car;
    g_now = f.now_ms;
    const double dt      = clampd(std::isfinite(f.dt) ? f.dt : 0.0, 0.0, kDtMax);
    const Buttons& b     = f.in.b;
    const uint32_t press = b.pressed;
    if (!cam().follow && !cam().gliding) cam_set_follow(true, f.car); // RECIPES is always Follow car

    // ---- the buttons (SPEC 5.3) ----
    if (press & bit(BTN_RIGHT)) {
        choose(g_group, g_index + 1, on_move() ? 0.0 : kChangeGlideS);
        tour_event(TOUR_RECIPE_CHANGED);
    } else if (press & bit(BTN_LEFT)) {
        choose(g_group, g_index - 1, on_move() ? 0.0 : kChangeGlideS);
        tour_event(TOUR_RECIPE_CHANGED);
    } else if ((press & bit(BTN_DOWN)) && !on_move()) {
        choose(GROUP_MOVES, g_last[GROUP_MOVES], 0.0);
        tour_event(TOUR_MOVES);
    } else if ((press & bit(BTN_UP)) && on_move()) {
        choose(GROUP_STILLS, g_last[GROUP_STILLS], kChangeGlideS);
    } else if (press & bit(BTN_A)) {
        keep(out);
    } else if (press & bit(BTN_Y)) {
        if (!on_move()) {
            tip_post(TIP_STILLS);
        } else if (g_paused) {
            g_paused   = false;
            g_since_ms = g_now; // carries on from where it was
        } else {
            g_base   = std::min(g_base + (g_waiting ? 0.0 : static_cast<double>(g_now - g_since_ms) / 1000.0),
                                move_length() + kLoopHoldS);
            g_paused = true;
        }
    }
    if ((press | b.tapped) & bit(BTN_L3)) cam_cycle_speed(+1); // a tap: L3 held opens the card
    if (f.in.speed_step < 0) cam_cycle_speed(-1);
    else if (f.in.speed_step > 0) cam_cycle_speed(+2);
    if (press & bit(BTN_B)) out.leave = true; // B at the top of the tab

    // ---- the glide to the recipe's start; then the move's clock ----
    if (cam().gliding) return; // sticks are ignored while gliding
    if (g_waiting) {
        g_waiting  = false;
        g_base     = 0;
        g_since_ms = g_now;
    }
    adjust(f, dt);
    bool cut = false;
    if (on_move()) {
        const double L = move_length();
        g_t            = g_paused ? g_base : g_base + static_cast<double>(g_now - g_since_ms) / 1000.0;
        if (g_t >= L + kLoopHoldS) {
            // The loop: play, hold the last key, cut to the start (carrying the remainder, so its period is exact).
            const double over = std::fmod(g_t - (L + kLoopHoldS), L + kLoopHoldS);
            g_base     = std::min(over, L);
            g_since_ms = g_now;
            g_t        = g_base;
            cut        = true;
        }
    } else {
        g_t = 0;
    }
    const Pose p = shot_eval(adjusted(), g_car, std::min(g_t, move_length()));
    if (cut) cam_glide(p, 0.0);
    else cam_put(p);
}

int recipes_group() { return g_group; }
int recipes_index() { return g_index; }
bool recipes_playing() { return on_move() && !g_paused; }
double recipes_t() { return on_move() ? clampd(g_t, 0.0, move_length()) : 0.0; }
double recipes_length() { return move_length(); }

} // namespace dm
