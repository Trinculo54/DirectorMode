// Director Mode: stand-ins for the functions ui.cpp and scene.cpp call in other parts (they record the calls).
// Owner: screens (SPEC.txt section 17). What it does: SPEC.txt section 15 (b). The UI test links ui.cpp and scene.cpp
// with these alone: the HUD layer's calls are recorded in order (with a deep copy of every state set), the levers'
// calls too, and the settings, progress, features and the game's scene are the test's to set.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "director.hpp"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace {

// The layer's calls. kind: 1 set_hud_state, 2 show_hud_layer, 3 set_hud_value, 4 play_ui_sound, 5 pulse_hud.
struct HudCall {
    int kind;
    uint32_t arg; // show: the parts; value: which; sound: the sound
    float value;  // value: the value
    int state;    // set: the index of its copy in g_states
};
std::mutex g_mu; // the timer thread of ui_refuse_off calls the layer too
std::vector<HudCall> g_hud;
std::deque<FH2HudState> g_states;
std::deque<std::string> g_strings;
bool g_present        = true;
uint32_t g_bits       = FH2_HUD_AVAILABLE | FH2_HUD_ON_SCREEN;
uint32_t g_shown_now  = 0; // the parts the layer was last told to show (kept across hud_clear)

// The levers' calls. kind: 1 take_lever, 2 release_lever, 3 change_speed, 4 set_keep_scene.
struct LeverCall {
    int kind;
    int hold;
    float value;
    int choice;
};
std::vector<LeverCall> g_levers;
bool g_take_ok[dm::HOLD_COUNT];
bool g_feature[dm::HOLD_COUNT];
bool g_speed_ok  = true;
int g_keep_scene = -1;

struct UndoCall {
    int what;
    dm::SceneValues before;
};
std::vector<UndoCall> g_undo;

dm::SceneNow g_scene_now{};
bool g_scene_ok = true;
int g_cam[4]; // cam_fly, cam_set_follow, cam_back_to_car, cam_cycle_speed
int g_cam_speed_last = 0;
dm::CamState g_cam_state{};

dm::Settings g_settings{};
dm::Progress g_progress{};
std::atomic<int> g_feel{dm::FEEL_SMOOTH};
std::atomic<int> g_tips{1};
std::atomic<uint64_t> g_now{1000};
std::vector<std::string> g_logs;

const char* keep(const char* s) {
    if (!s) return nullptr;
    g_strings.emplace_back(s);
    return g_strings.back().c_str();
}

FH2HudPrompt keep_prompt(const FH2HudPrompt& p) {
    FH2HudPrompt o = p;
    o.key          = keep(p.key);
    o.label        = keep(p.label);
    return o;
}

// A deep copy: every text pointer points into g_strings, so it outlives the frame that was set.
int copy_state(const FH2HudState& s) {
    FH2HudState c = s;
    for (auto& t : c.tabs) t = keep(t);
    for (auto& t : c.tab_keys) t = keep(t);
    c.line1       = keep(s.line1);
    c.line1_after = keep(s.line1_after);
    c.line2       = keep(s.line2);
    c.strip_left  = keep(s.strip_left);
    c.strip_right = keep(s.strip_right);
    c.strip_after = keep(s.strip_after);
    for (auto& p : c.prompts) p = keep_prompt(p);
    for (auto& ch : c.chips) ch.text = keep(ch.text);
    c.corner.text     = keep(s.corner.text);
    c.tip_before      = keep(s.tip_before);
    c.tip_button      = keep_prompt(s.tip_button);
    c.tip_after       = keep(s.tip_after);
    for (auto& r : c.rows) {
        r.label = keep(r.label);
        r.value = keep(r.value);
    }
    c.panel_footer    = keep(s.panel_footer);
    c.countdown_label = keep(s.countdown_label);
    g_states.push_back(c);
    return static_cast<int>(g_states.size()) - 1;
}

void record(int kind, uint32_t arg, float value, int state) {
    std::lock_guard<std::mutex> l(g_mu);
    g_hud.push_back(HudCall{kind, arg, value, state});
}

const dm::Recipe kRecipes[dm::GROUP_COUNT][dm::kRecipesPerGroup] = {
    {{"HERO", "Front corner, low \xC2\xB7 a still", dm::GROUP_STILLS, 1, {}},
     {"REAR QUARTER", "Rear corner, eye level \xC2\xB7 a still", dm::GROUP_STILLS, 1, {}},
     {"PROFILE", "Side on, long lens \xC2\xB7 a still", dm::GROUP_STILLS, 1, {}},
     {"HEAD ON", "Straight ahead, low \xC2\xB7 a still", dm::GROUP_STILLS, 1, {}},
     {"OVERHEAD", "High above, looking down \xC2\xB7 a still", dm::GROUP_STILLS, 1, {}},
     {"LOW REAR", "Behind, at ground level \xC2\xB7 a still", dm::GROUP_STILLS, 1, {}}},
    {{"ORBIT", "Half circle, clockwise \xC2\xB7 8 s \xC2\xB7 makes 3 keys", dm::GROUP_MOVES, 3, {}},
     {"PUSH IN", "Slowly closer from the front \xC2\xB7 6 s \xC2\xB7 makes 2 keys", dm::GROUP_MOVES, 2, {}},
     {"PULL BACK", "Rise and pull away \xC2\xB7 8 s \xC2\xB7 makes 2 keys", dm::GROUP_MOVES, 2, {}},
     {"CRANE UP", "Straight up beside the car \xC2\xB7 6 s \xC2\xB7 makes 2 keys", dm::GROUP_MOVES, 2, {}},
     {"SLIDE BY", "Along the side, front to back \xC2\xB7 8 s \xC2\xB7 makes 2 keys", dm::GROUP_MOVES, 2, {}},
     {"REVEAL", "Turn from the road to the car \xC2\xB7 6 s \xC2\xB7 makes 2 keys", dm::GROUP_MOVES, 2, {}}},
};

void log_v(const char* fmt, va_list ap) {
    char buf[1024];
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    std::lock_guard<std::mutex> l(g_mu);
    g_logs.emplace_back(buf);
}

} // namespace

// ---- what the test sets and reads ------------------------------------------------------------------------------------
namespace uistub {

void reset() {
    std::lock_guard<std::mutex> l(g_mu);
    g_hud.clear();
    g_states.clear();
    g_strings.clear();
    g_present   = true;
    g_bits      = FH2_HUD_AVAILABLE | FH2_HUD_ON_SCREEN;
    g_shown_now = 0;
    g_levers.clear();
    for (int h = 0; h < dm::HOLD_COUNT; ++h) {
        g_take_ok[h] = true;
        g_feature[h] = true;
    }
    g_speed_ok   = true;
    g_keep_scene = -1;
    g_undo.clear();
    g_scene_now = dm::SceneNow{true, 14 * 3600.0f + 5 * 60.0f + 12.0f, false, 1, true, 0.0f, 0.0};
    g_scene_ok  = true;
    std::memset(g_cam, 0, sizeof g_cam);
    g_cam_speed_last = 0;
    g_cam_state      = dm::CamState{};
    g_settings       = dm::Settings{};
    g_settings.feel = dm::FEEL_SMOOTH, g_settings.tips = 1, g_settings.look_speed = 1.0;
    g_settings.traffic = g_settings.weather = g_settings.time_of_day = g_settings.speed_rows = 1;
    g_settings.pad_read = g_settings.camera_fix = 1;
    g_settings.target_height = 0.6;
    g_progress               = dm::Progress{};
    g_tips.store(1);
    g_now.store(1000);
    g_logs.clear();
}
dm::Settings& settings_rw() { return g_settings; }
void set_feature(int h, bool on) { g_feature[h] = on; }
void set_take_ok(int h, bool ok) { g_take_ok[h] = ok; }
void set_speed_ok(bool ok) { g_speed_ok = ok; }
void set_scene_now(const dm::SceneNow& n, bool ok) {
    g_scene_now = n;
    g_scene_ok  = ok;
}
void set_hud_bits(uint32_t b) { g_bits = b; }
void set_hud_present(bool on) { g_present = on; }
void set_now(uint64_t ms) { g_now.store(ms); }
void set_follow(bool on) { g_cam_state.follow = on; }

int hud_calls() {
    std::lock_guard<std::mutex> l(g_mu);
    return static_cast<int>(g_hud.size());
}
int hud_kind(int i) {
    std::lock_guard<std::mutex> l(g_mu);
    return i >= 0 && i < static_cast<int>(g_hud.size()) ? g_hud[i].kind : 0;
}
uint32_t hud_arg(int i) {
    std::lock_guard<std::mutex> l(g_mu);
    return i >= 0 && i < static_cast<int>(g_hud.size()) ? g_hud[i].arg : 0;
}
float hud_val(int i) {
    std::lock_guard<std::mutex> l(g_mu);
    return i >= 0 && i < static_cast<int>(g_hud.size()) ? g_hud[i].value : 0.0f;
}
const FH2HudState* hud_state(int i) {
    std::lock_guard<std::mutex> l(g_mu);
    if (i < 0 || i >= static_cast<int>(g_hud.size()) || g_hud[i].kind != 1) return nullptr;
    return &g_states[g_hud[i].state];
}
void hud_clear() {
    std::lock_guard<std::mutex> l(g_mu);
    g_hud.clear();
}
// What the layer has now, whatever was cleared from the call record since.
uint32_t shown_now() {
    std::lock_guard<std::mutex> l(g_mu);
    return g_shown_now;
}
const FH2HudState* last_state() {
    std::lock_guard<std::mutex> l(g_mu);
    return g_states.empty() ? nullptr : &g_states.back();
}

int lever_calls() { return static_cast<int>(g_levers.size()); }
int lever_kind(int i) { return g_levers[i].kind; }
int lever_hold(int i) { return g_levers[i].hold; }
float lever_value(int i) { return g_levers[i].value; }
int lever_choice(int i) { return g_levers[i].choice; }
void lever_clear() { g_levers.clear(); }
int keep_scene() { return g_keep_scene; }

int undo_count() { return static_cast<int>(g_undo.size()); }
int undo_what(int i) { return g_undo[i].what; }
dm::SceneValues undo_before(int i) { return g_undo[i].before; }

int cam_count(int which) { return g_cam[which]; }
int cam_speed_last() { return g_cam_speed_last; }

int log_count() {
    std::lock_guard<std::mutex> l(g_mu);
    return static_cast<int>(g_logs.size());
}
bool log_has(const char* part) {
    std::lock_guard<std::mutex> l(g_mu);
    for (const std::string& s : g_logs)
        if (s.find(part) != std::string::npos) return true;
    return false;
}

} // namespace uistub

// ---- the stand-ins ---------------------------------------------------------------------------------------------------
namespace dm {

const Recipe& recipe(int group, int index) {
    if (group < 0 || group >= GROUP_COUNT) group = 0;
    if (index < 0 || index >= kRecipesPerGroup) index = 0;
    return kRecipes[group][index];
}

const Settings& settings() { return g_settings; }
std::atomic<int>& live_feel() { return g_feel; }
std::atomic<int>& live_tips() { return g_tips; }
Progress& progress() { return g_progress; }

uint64_t now_ms() { return g_now.load(); }
void log_line(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    log_v(fmt, ap);
    va_end(ap);
}
void log_own(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    log_v(fmt, ap);
    va_end(ap);
}

bool hud_present() { return g_present; }
uint32_t hud_bits() { return g_bits; }
uint32_t hud_status_seen() { return g_bits; }
bool hud_set(const FH2HudState& s) {
    std::lock_guard<std::mutex> l(g_mu);
    g_hud.push_back(HudCall{1, 0, 0.0f, copy_state(s)});
    return true;
}
bool hud_show(uint32_t parts) {
    record(2, parts, 0.0f, -1);
    std::lock_guard<std::mutex> l(g_mu);
    g_shown_now = parts;
    return true;
}
bool hud_value(int which, float v) {
    record(3, static_cast<uint32_t>(which), v, -1);
    return true;
}
bool hud_pulse() {
    record(5, 0, 0.0f, -1);
    return true;
}
bool hud_sound(uint32_t sound) {
    record(4, sound, 0.0f, -1);
    return true;
}

bool take_lever(Hold h, const Take& t) {
    g_levers.push_back(LeverCall{1, h, t.value, t.choice});
    return g_take_ok[h];
}
bool release_lever(Hold h) {
    g_levers.push_back(LeverCall{2, h, 0.0f, 0});
    return true;
}
bool change_speed(float v) {
    g_levers.push_back(LeverCall{3, HOLD_SPEED, v, 0});
    return g_speed_ok;
}
void set_keep_scene(bool keep_it) {
    g_levers.push_back(LeverCall{4, -1, 0.0f, keep_it ? 1 : 0});
    g_keep_scene = keep_it ? 1 : 0;
}
bool feature(Hold h) { return h >= 0 && h < HOLD_COUNT && g_feature[h]; }

bool ops_scene_now(SceneNow& out) {
    out = g_scene_now;
    return g_scene_ok;
}

void undo_push_scene(const SceneValues& before, int what) { g_undo.push_back(UndoCall{what, before}); }

const CamState& cam() { return g_cam_state; }
void cam_fly(const Frame&) { ++g_cam[0]; }
void cam_set_follow(bool on, const CarPose&) {
    ++g_cam[1];
    g_cam_state.follow = on;
}
void cam_back_to_car(const CarPose&) { ++g_cam[2]; }
void cam_cycle_speed(int dir) {
    ++g_cam[3];
    g_cam_speed_last = dir;
}

// 1.0: the session notes stay off in the screens' tests.
bool notes_on() { return false; }
void notes_event(const char*, ...) {}
void notes_count(NoteCount) {}

// 1.0: the bar's tabs as the session shows them in this build (main.cpp's).
int tabs_shown(int out[TAB_COUNT]) {
    out[0] = TAB_RECIPES;
    out[1] = TAB_SHOT;
    out[2] = TAB_SCENE;
    out[3] = TAB_SAVED;
    return 4;
}

} // namespace dm
