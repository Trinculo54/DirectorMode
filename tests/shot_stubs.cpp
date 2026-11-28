// Director Mode: stand-ins for the functions camera.cpp, shot.cpp and recipes.cpp call outside their own.
// Owner: camera (SPEC.txt section 17). What it does: SPEC.txt section 15 (c).
//
// settings() and live_feel() are store.cpp's, log_line/log_own, hud_pulse/hud_sound and vista_find/vista_shot the
// adapter's, tip_post and tour_event ui.cpp's. Here they record what they were asked, so shot_test.cpp can check the
// tips, sounds and tour events each action makes, and what Vista is told. The dm::stub functions are the test's handle
// on them (declared again in shot_test.cpp).
#include "director.hpp"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace dm {
namespace {

struct TipCall {
    int id, a, b;
};

std::vector<TipCall> g_tips;
std::vector<int> g_tours;
std::vector<uint32_t> g_sounds;
std::vector<std::string> g_logs;
int g_pulses = 0;
bool g_echo  = false;

// 0.2.3: every call of Vista's shot(), and how often Vista was looked for.
struct VistaCall {
    uint32_t id;
    bool named;
    std::string name;
    float at, length;
    uint32_t flags;
};
std::vector<VistaCall> g_vista;
int g_vista_finds = 0;

Settings defaults() {
    Settings s{};
    s.trace         = 0;
    s.feel          = FEEL_SMOOTH;
    s.tips          = 1;
    s.invert_look   = 0;
    s.look_speed    = 1.0;
    s.start_tab     = TAB_RECIPES;
    s.resume_ease   = 1;
    s.when_leave    = 0;
    s.countdown_kmh = 30;
    s.far_warning_m = 500;
    s.far_limit_m   = 3000;
    s.mouse_look    = 1;
    s.target_height = 0.6;
    s.open_vk       = 114;
    s.open_mods     = 0;
    s.open_pad      = 17152;
    s.back_vk       = 8;
    s.back_mods     = 1;
    s.pad_read = s.camera_fix = s.traffic = s.weather = s.time_of_day = s.speed_rows = 1;
    s.emergency_any_thread = 0;
    return s;
}

Settings g_settings = defaults();
std::atomic<int> g_feel{FEEL_SMOOTH};
std::atomic<int> g_tips_live{1};

void vlog(const char* fmt, va_list ap) {
    char buf[1024];
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    g_logs.emplace_back(buf);
    if (g_echo) std::printf("    log: %s\n", buf);
}

} // namespace

// ---- the stand-ins ------------------------------------------------------------------------------------------------------

const Settings& settings() { return g_settings; }
std::atomic<int>& live_feel() { return g_feel; }
std::atomic<int>& live_tips() { return g_tips_live; }
// lens.cpp's FOCUS and APERTURE rows ask the ledger: the depth of field is there, and the game takes it.
bool feature(Hold) { return true; }
bool focus_refused() { return false; }

void tip_post(TipId id, int a, int b) { g_tips.push_back(TipCall{static_cast<int>(id), a, b}); }
void tour_event(TourEvent e) { g_tours.push_back(static_cast<int>(e)); }

void log_line(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlog(fmt, ap);
    va_end(ap);
}
void log_own(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlog(fmt, ap);
    va_end(ap);
}

bool hud_pulse() {
    ++g_pulses;
    return true;
}
bool hud_sound(uint32_t sound) {
    g_sounds.push_back(sound);
    return true;
}

void vista_find() { ++g_vista_finds; }
void vista_shot(uint32_t id, const char* name, float at, float length, uint32_t flags) {
    g_vista.push_back(VistaCall{id, name != nullptr, name ? name : "", at, length, flags});
}

// ---- the test's handle ----------------------------------------------------------------------------------------------------

namespace stub {

void reset() {
    g_tips.clear();
    g_tours.clear();
    g_sounds.clear();
    g_logs.clear();
    g_vista.clear();
    g_vista_finds = 0;
    g_pulses   = 0;
    g_settings = defaults();
    g_feel.store(FEEL_SNAPPY);
}

Settings& settings_rw() { return g_settings; }
void set_feel(int feel) { g_feel.store(feel); }
void set_echo(bool on) { g_echo = on; }

int tip_count(int id) {
    int n = 0;
    for (const TipCall& t : g_tips) n += t.id == id;
    return n;
}
int tip_last_a(int id) {
    for (auto it = g_tips.rbegin(); it != g_tips.rend(); ++it)
        if (it->id == id) return it->a;
    return -9999;
}
int tips_total() { return static_cast<int>(g_tips.size()); }
int tour_count(int e) {
    int n = 0;
    for (int t : g_tours) n += t == e;
    return n;
}
int sound_count(uint32_t s) {
    int n = 0;
    for (uint32_t x : g_sounds) n += x == s;
    return n;
}
int pulse_count() { return g_pulses; }
int log_count(const char* needle) {
    int n = 0;
    for (const std::string& l : g_logs) n += l.find(needle) != std::string::npos;
    return n;
}
int vista_finds() { return g_vista_finds; }
int vista_count() { return static_cast<int>(g_vista.size()); }
// Call i (a negative i counts from the newest: -1 is the last). False if there's no such call.
bool vista_call(int i, uint32_t& id, bool& named, std::string& name, float& at, float& length,
                uint32_t& flags) {
    const int n = static_cast<int>(g_vista.size());
    if (i < 0) i += n;
    if (i < 0 || i >= n) return false;
    const VistaCall& c = g_vista[i];
    id     = c.id;
    named  = c.named;
    name   = c.name;
    at     = c.at;
    length = c.length;
    flags  = c.flags;
    return true;
}

} // namespace stub
// 1.0: the session notes stay off in the shot's tests.
void notes_event(const char*, ...) {}
void notes_count(NoteCount) {}
void notes_change(int, int) {}

} // namespace dm
