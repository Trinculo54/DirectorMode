// Director Mode: SCENE's rows and their levers.
// Owner: screens (SPEC.txt section 17). What it does: SPEC.txt section 10. The rows' texts are ui.cpp's (SPEC 11.5);
// this file holds the values (SceneValues, each an index into ui.cpp's tables) and drives the levers, only through
// the ledger (take_lever, release_lever, change_speed, set_keep_scene), on the game thread. It never reads or
// writes game memory: the game's own scene comes from ops_scene_now.
#include "director.hpp"

#include <cmath>
#include <cstdio>

namespace dm {
namespace {

constexpr double kAtRestMps = 1.0; // D3: GAME SPEED changes only with the car slower than this (Config::at_rest_mps)
constexpr int kStepMin      = 15;  // TIME's steps
constexpr int kLastMin      = 23 * 60 + 45;

// The looks (SPEC 10.1), in ui.cpp's order: the time of day (minutes) and the weather each one sets, with the clock
// stopped. Index 0 is "As it was".
struct Look {
    int32_t time_min;
    int32_t weather;
};
constexpr Look kLooks[] = {
    {-1, WX_AS_IT_WAS},          // As it was
    {18 * 60 + 30, WX_CLEAR},    // Golden hour · 18:30, clear
    {12 * 60, WX_CLEAR},         // Midday · 12:00, clear
    {14 * 60, WX_CLOUDY},        // Overcast · 14:00, cloudy
    {20 * 60 + 30, WX_CLEAR},    // Dusk · 20:30, clear
    {23 * 60, WX_CLEAR},         // Night · 23:00, clear
    {16 * 60, WX_STORM},         // Storm · 16:00, storm
    {6 * 60 + 30, WX_CLEAR},     // Dawn · 06:30, clear
};
constexpr int kLookCount = static_cast<int>(sizeof kLooks / sizeof kLooks[0]);

// GAME SPEED's values (change_speed): Frozen, One tenth, Quarter speed, Half speed, Normal speed.
constexpr float kSpeeds[] = {0.0f, 0.1f, 0.25f, 0.5f, 1.0f};
constexpr int kSpeedCount = static_cast<int>(sizeof kSpeeds / sizeof kSpeeds[0]);

const char* const kWeatherLog[WX_COUNT] = {"as it was", "clear", "cloudy", "threatening", "storm"};
const char* const kRowLog[ROW_COUNT]    = {"the look", "traffic", "the time of day", "the weather", "the clock",
                                           "the game speed", "when you leave"};

SceneValues g_v{0, 0, -1, WX_AS_IT_WAS, 0, 0, 0}; // the rows
bool g_loaded = false;                            // scene_load ran (else WHEN YOU LEAVE starts on the ini's)
int g_sel     = ROW_LOOK;                         // the selected row
SceneNow g_now{};                                 // the newest ops_scene_now

int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

bool same(const SceneValues& a, const SceneValues& b) {
    return a.look == b.look && a.traffic == b.traffic && a.time_min == b.time_min && a.weather == b.weather &&
           a.clock == b.clock && a.speed == b.speed && a.leave == b.leave;
}

void refresh_now() {
    SceneNow n{};
    if (ops_scene_now(n) && n.valid) g_now = n;
    else g_now.valid = false;
}

bool moving() { return g_now.valid && g_now.car_mps > kAtRestMps; }

// The lever behind a row passed its checks at start-up and isn't switched off in DirectorMode.ini.
bool lever_ok(int row) {
    const Settings& st = settings();
    const bool time    = feature(HOLD_TIME) && st.time_of_day;
    const bool weather = feature(HOLD_WEATHER) && st.weather;
    switch (row) {
    case ROW_LOOK: return time && weather;
    case ROW_TRAFFIC: return feature(HOLD_TRAFFIC) && st.traffic;
    case ROW_TIME:
    case ROW_CLOCK: return time;
    case ROW_WEATHER: return weather;
    case ROW_SPEED: return feature(HOLD_SPEED) && st.speed_rows;
    default: return true;
    }
}

// The row TIP_ROW_OFF names for a row that is off: LOOK has no lever of its own, so it names the one that's off.
int off_row(int row) {
    if (row != ROW_LOOK) return row;
    return lever_ok(ROW_TIME) ? ROW_WEATHER : ROW_TIME;
}

// "Custom" when TIME or WEATHER was changed by hand; "As it was" when both are back as they were.
void fix_look(SceneValues& v) {
    if (v.look > 0 && v.look < kLookCount &&
        (v.time_min != kLooks[v.look].time_min || v.weather != kLooks[v.look].weather))
        v.look = -1;
    if (v.look == 0 && (v.time_min >= 0 || v.weather != WX_AS_IT_WAS)) v.look = -1;
    if (v.look == -1 && v.time_min < 0 && v.weather == WX_AS_IT_WAS) v.look = 0;
}

SceneValues sanitized(const SceneValues& in) {
    SceneValues v = in;
    v.look        = clampi(v.look, -1, kLookCount - 1);
    v.traffic     = clampi(v.traffic, 0, 1);
    if (v.time_min < 0) v.time_min = -1;
    else v.time_min = clampi(v.time_min / kStepMin * kStepMin, 0, kLastMin);
    v.weather = clampi(v.weather, WX_AS_IT_WAS, WX_COUNT - 1);
    v.clock   = clampi(v.clock, 0, 1);
    v.speed   = clampi(v.speed, 0, kSpeedCount - 1);
    v.leave   = clampi(v.leave, 0, 1);
    fix_look(v);
    return v;
}

double game_min() {
    if (!g_now.valid || !std::isfinite(g_now.tod_s)) return 12 * 60;
    const double m = std::fmod(g_now.tod_s / 60.0, 1440.0);
    return m < 0 ? m + 1440.0 : m;
}

// From "Custom", left or right picks the look nearest the time now (on the clock face; the first in the list on a
// tie), whatever the direction.
int nearest_look(const SceneValues& v) {
    const double now = v.time_min >= 0 ? v.time_min : game_min();
    int best         = 1;
    double best_d    = 1e9;
    for (int k = 1; k < kLookCount; ++k) {
        double d = std::fabs(kLooks[k].time_min - now);
        if (d > 720) d = 1440 - d;
        if (d < best_d) {
            best_d = d;
            best   = k;
        }
    }
    return best;
}

// The selected row's next value that way (they don't wrap). False at an end: nothing changes.
bool step_value(int row, int dir, SceneValues& v) {
    const SceneValues was = v;
    switch (row) {
    case ROW_LOOK: {
        const int k = v.look < 0 ? nearest_look(v) : clampi(v.look + dir, 0, kLookCount - 1);
        v.look      = k;
        v.time_min  = kLooks[k].time_min;
        v.weather   = kLooks[k].weather;
        v.clock     = k > 0 ? 1 : 0;
        break;
    }
    case ROW_TRAFFIC: v.traffic = clampi(v.traffic + dir, 0, 1); break;
    case ROW_TIME:
        if (v.time_min < 0) {
            // The first step from "As it was" rounds the game's time to the nearest 15 minutes that way.
            const double q = game_min() / kStepMin;
            int m          = dir > 0 ? static_cast<int>(std::ceil(q - 1e-9)) * kStepMin
                                     : static_cast<int>(std::floor(q + 1e-9)) * kStepMin;
            if (m >= 1440) m = 0;
            v.time_min = clampi(m, 0, kLastMin);
        } else {
            const int m = v.time_min + dir * kStepMin;
            if (m > kLastMin) return false;
            v.time_min = m < 0 ? -1 : m; // left from 00:00 is "As it was", the first value
        }
        fix_look(v);
        break;
    case ROW_WEATHER:
        v.weather = clampi(v.weather + dir, WX_AS_IT_WAS, WX_COUNT - 1);
        fix_look(v);
        break;
    case ROW_CLOCK: v.clock = clampi(v.clock + dir, 0, 1); break;
    case ROW_SPEED: v.speed = clampi(v.speed + dir, 0, kSpeedCount - 1); break;
    case ROW_LEAVE: v.leave = clampi(v.leave + dir, 0, 1); break;
    default: return false;
    }
    return !same(v, was);
}

// ---- the levers, through the ledger (SPEC 10.2, 10.3) -------------------------------------------------------------

bool apply_traffic(int off) {
    if (!off) {
        if (!release_lever(HOLD_TRAFFIC))
            log_own("SCENE: traffic is still being given back; Director Mode keeps trying.");
        return true;
    }
    Take t{};
    return take_lever(HOLD_TRAFFIC, t);
}

bool apply_time(int time_min, int clock) {
    if (time_min < 0 && clock == 0) {
        if (!release_lever(HOLD_TIME))
            log_own("SCENE: the time of day is still being given back; Director Mode keeps trying.");
        return true;
    }
    Take t{};
    t.choice = clock ? 1 : 0;
    if (time_min < 0) {
        // "As it was" with the clock stopped: the game's own time, so any time Director Mode set goes back first.
        release_lever(HOLD_TIME);
        refresh_now();
        if (!g_now.valid) {
            log_line("SCENE couldn't stop the clock: the game's time of day can't be read.");
            return false;
        }
        t.value = g_now.tod_s;
    } else {
        t.value = static_cast<float>(time_min * 60);
    }
    return take_lever(HOLD_TIME, t);
}

bool apply_weather(int pick) {
    if (pick == WX_AS_IT_WAS) {
        if (!release_lever(HOLD_WEATHER))
            log_own("SCENE: the weather is still being given back; Director Mode keeps trying.");
        return true;
    }
    Take t{};
    t.choice = pick;
    return take_lever(HOLD_WEATHER, t);
}

bool apply_speed(int s) { return change_speed(kSpeeds[clampi(s, 0, kSpeedCount - 1)]); }

// Applies every lever whose values differ between `from` (what the game has now) and `to`. A lever that refuses
// keeps what it had: its fields in `to` go back to `from`'s. Returns the first row that refused, or -1.
int apply_diff(const SceneValues& from, SceneValues& to) {
    int failed = -1;
    if (to.traffic != from.traffic && !apply_traffic(to.traffic)) {
        to.traffic = from.traffic;
        failed     = ROW_TRAFFIC;
    }
    if ((to.time_min != from.time_min || to.clock != from.clock) && !apply_time(to.time_min, to.clock)) {
        const bool clock_only = to.time_min == from.time_min;
        to.time_min           = from.time_min;
        to.clock              = from.clock;
        if (failed < 0) failed = clock_only ? ROW_CLOCK : ROW_TIME;
    }
    if (to.weather != from.weather && !apply_weather(to.weather)) {
        to.weather = from.weather;
        if (failed < 0) failed = ROW_WEATHER;
    }
    if (to.speed != from.speed && !apply_speed(to.speed)) {
        to.speed = from.speed;
        if (failed < 0) failed = ROW_SPEED;
    }
    if (to.leave != from.leave) set_keep_scene(to.leave == 1);
    fix_look(to);
    return failed;
}

// A lever said no: the row is back as it was (apply_diff did that), and the player is told which.
void refused(int row) {
    if (row == ROW_SPEED && moving()) {
        tip_post(TIP_NEEDS_REST);
        return;
    }
    tip_post(TIP_ROW_OFF, row);
    log_line("SCENE couldn't change %s, so the row is back as it was; the lines above say why.", kRowLog[row]);
}

void log_scene(const char* what) {
    char time[16] = "as it was";
    if (g_v.time_min >= 0) std::snprintf(time, sizeof time, "%02d:%02d", g_v.time_min / 60, g_v.time_min % 60);
    log_own("SCENE: %s. Look %d, traffic %s, time %s, weather %s, clock %s, game speed %.2f, when you leave %s.",
            what, g_v.look, g_v.traffic ? "off" : "on", time, kWeatherLog[clampi(g_v.weather, 0, WX_COUNT - 1)],
            g_v.clock ? "stopped" : "running", static_cast<double>(kSpeeds[clampi(g_v.speed, 0, kSpeedCount - 1)]),
            g_v.leave ? "keep this scene" : "put the world back");
}

// Left or right on the selected row: the next value, an undo entry, then the lever on this tick.
void change(int row, int dir) {
    if (scene_row_dim(row)) {
        // A grey row says why: GAME SPEED with the car moving, or a lever that is off this session.
        if (row == ROW_SPEED && lever_ok(ROW_SPEED)) tip_post(TIP_NEEDS_REST);
        else tip_post(TIP_ROW_OFF, off_row(row));
        return;
    }
    SceneValues to = g_v;
    if (!step_value(row, dir, to)) return; // at an end
    const SceneValues before = g_v;
    const int failed         = apply_diff(before, to);
    if (failed >= 0) refused(failed);
    if (same(to, before)) return;
    undo_push_scene(before, UNDO_LOOK + row);
    g_v = to;
    log_scene(kRowLog[row]);
    if (to.weather != before.weather) tip_post(TIP_WEATHER);
    if (to.speed > 0 && before.speed == 0) tip_post(TIP_SLOWMO);
}

} // namespace

void scene_load(const SceneValues& v) {
    g_v       = sanitized(v);
    g_v.speed = 0; // GAME SPEED always comes back as Frozen
    g_loaded  = true;
}

const SceneValues& scene_get() { return g_v; }

void scene_open(const Frame& f) {
    (void)f;
    refresh_now();
    if (!g_loaded) {
        g_v.leave = settings().when_leave ? 1 : 0;
        g_loaded  = true;
    }
    // The kept rows come back (SPEC 10.5); a lever that is off this session can't bring its row back, so the row
    // shows "As it was". GAME SPEED is Frozen on opening: the ledger has just taken speed 0.
    SceneValues want = g_v;
    want.speed       = 0;
    if (!lever_ok(ROW_TRAFFIC)) want.traffic = 0;
    if (!lever_ok(ROW_TIME)) {
        want.time_min = -1;
        want.clock    = 0;
    }
    if (!lever_ok(ROW_WEATHER)) want.weather = WX_AS_IT_WAS;
    fix_look(want);
    SceneValues none{0, 0, -1, WX_AS_IT_WAS, 0, 0, want.leave}; // nothing held: what the game has on opening
    const int failed = apply_diff(none, want);
    set_keep_scene(want.leave == 1);
    g_v = want;
    if (failed >= 0) refused(failed);
    log_scene("the kept rows are applied");
}

void scene_enter(const Frame& f) {
    (void)f;
    refresh_now();
}

void scene_frame(const Frame& f, TabOut& out) {
    refresh_now();
    out           = TabOut{};
    out.hold_mask = bit(BTN_R3) | bit(BTN_Y); // hold R3: back to the car (SPEC 5.3); hold Y: Action (1.0)
    const Buttons& b = f.in.b;
    if (b.pressed & bit(BTN_UP)) g_sel = clampi(g_sel - 1, 0, ROW_COUNT - 1);
    if (b.pressed & bit(BTN_DOWN)) g_sel = clampi(g_sel + 1, 0, ROW_COUNT - 1);
    const uint32_t lr = b.pressed | b.repeat; // held left or right keeps changing (SPEC 5.2)
    if (lr & bit(BTN_LEFT)) change(g_sel, -1);
    else if (lr & bit(BTN_RIGHT)) change(g_sel, +1);
    if ((b.held & bit(BTN_Y)) || f.in.action) out.action = true; // 1.0: Action, then back here
    else if ((b.pressed | b.tapped) & bit(BTN_Y)) out.play_scene = true; // SHOT's playing screen, then back here
    if (b.pressed & bit(BTN_B)) out.leave = true;      // the session shows a hidden bar first (SPEC 6.2)
    // The camera, as on SHOT (SPEC 5.3): R3 Follow car, hold R3 back to the car (it says "Back at your car"
    // itself), L3 round the speeds, - and = a step down or up without wrapping (camera.cpp's -1 and +2), the sticks.
    if (b.held & bit(BTN_R3)) cam_back_to_car(f.car);
    else if (b.tapped & bit(BTN_R3)) cam_set_follow(!cam().follow, f.car);
    if ((b.pressed | b.tapped) & bit(BTN_L3)) cam_cycle_speed(+1); // a tap: L3 held opens the card
    if (f.in.speed_step < 0) cam_cycle_speed(-1);
    else if (f.in.speed_step > 0) cam_cycle_speed(+2);
    cam_fly(f);
}

void scene_set(const SceneValues& v, const char* why) {
    SceneValues to   = sanitized(v);
    const int failed = apply_diff(g_v, to);
    g_v              = to;
    if (failed >= 0) refused(failed);
    log_scene(why);
}

void scene_restore(const SceneValues& v) { scene_set(v, "undone"); }

void scene_closed() {
    // The ledger has given the levers back (or kept them, for Keep this scene); the rows stay for next time, and
    // GAME SPEED is Frozen when the mode opens again.
    g_v.speed = 0;
}

int scene_selected() { return g_sel; }

bool scene_row_dim(int row) {
    if (row < 0 || row >= ROW_COUNT) return false;
    if (!lever_ok(row)) return true;
    return row == ROW_SPEED && moving();
}

const SceneNow& scene_now() { return g_now; }

} // namespace dm
