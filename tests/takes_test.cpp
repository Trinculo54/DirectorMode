// Director Mode: tests for takes.cpp: the recorder, a take from start to end, the probe's keys (Probe=1), and the
// TAKES tab (0.3.0): its list, keeping and deleting takes with undo and redo, playing, pausing, both skips, stopping,
// the end, every refusal, the camera while a take plays, the kept takes' files, and the ini's switches. All against a
// fake game: the car drives a straight road on a game clock; the fake cinematic reads back the .fcx and take.xml that
// takes.cpp wrote through set_file, and drives the car along the file's own packets (decoded), so a take that plays
// right here put the right file in the right place. The store's files are kept in memory.
//   takes_test [-v] [a folder for a copy of one kept take's file]
#include "director.hpp"

#include <windows.h>

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace dm {
void takes_test_keys(bool (*fn)(int));
void takes_test_restart();
} // namespace dm
using namespace dm;

namespace {

int g_fail, g_n;
bool g_echo;
void check(bool ok, const char* what) {
    ++g_n;
    if (!ok) ++g_fail;
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
}

// ---- the fake game ------------------------------------------------------------------------------------------------------

struct Fake {
    uint64_t wall = 1000;
    double clock  = 100.0;
    int mode      = MODE_IDLE;
    float speed   = 1.0f; // the game speed (Director Mode's while open)
    bool relaxed  = false;
    bool paused   = false;
    double x = 0, z = 0, v = 0; // the car, along +x
    double lift = 0;            // ... and how far above its height (0.3.9: over a road that isn't loaded yet)
    uint32_t track = kTrackMainland;
    // the cinematic
    bool busy = false, playing = false;
    bool other = false;               // another cinematic sits on the test scene
    bool sees  = true;                // the game sees the take's files
    int ready_in = 0;
    float cin_t = 0, dur = 0;
    double start = 0;
    std::vector<float> ft;            // the .fcx's pose times and positions (decoded)
    std::vector<double> fx, fz;
    std::string fcx, xml;
    int set_files = 0, loads = 0, plays = 0, ends = 0, settimes = 0, sounds = 0, pulses = 0;
    int take_cam = -1;                // ops_take_camera's last style
    std::vector<std::string> logs;
};
Fake F;

Settings g_set = [] {
    Settings x{};
    x.trace       = 1;
    x.takes       = 1;
    x.take_pause  = 1;
    x.take_skip   = TSKIP_RELOAD;
    x.take_camera = 1;
    x.take_far_m  = 2000;
    x.probe       = 1;
    return x;
}();
Progress g_progress = [] {
    Progress p{};
    p.tour = 5;
    return p;
}();

// What the tab asked of the screens, the camera, the undo ring and the store.
struct Tip {
    int id, a, b;
};
std::vector<Tip> g_tips;
std::vector<UndoEntry> g_undo, g_redo;
std::map<std::wstring, std::string> g_files; // the store's files
int g_writes;
Shot g_shot;
int g_shot_play = PLAY_NONE;
CamState g_cam;
int g_puts, g_cuts, g_flies;
Pose g_last_put;

std::vector<int> g_down; // the keys held this tick
bool key_fn(int vk) {
    for (int k : g_down)
        if (k == vk) return true;
    return false;
}

double attr(const std::string& s, const char* name) {
    const std::size_t p = s.find(name);
    return p == std::string::npos ? -1 : std::atof(s.c_str() + p + std::strlen(name));
}

void parse_fcx() {
    F.ft.clear();
    F.fx.clear();
    F.fz.clear();
    const RecBounds b = {RB_DEFAULTS, {-16000, -16000, -16000, 0}, {16000, 16000, 16000, 0}};
    std::size_t at    = 13;
    while (at + 5 <= F.fcx.size()) {
        float t = 0;
        std::memcpy(&t, F.fcx.data() + at, 4);
        const uint8_t hd = static_cast<uint8_t>(F.fcx[at + 4]);
        const std::size_t len = hd == 0x01 ? 55 : hd == 0x02 ? 23 : hd == 0x72 ? 18 : 0;
        if (!len) break;
        if (hd == 0x02) {
            double p[3];
            take_decode_pos(reinterpret_cast<const uint8_t*>(F.fcx.data() + at + 7), b, p);
            F.ft.push_back(t);
            F.fx.push_back(p[0]);
            F.fz.push_back(p[2]);
        }
        at += 5 + len + 4;
    }
}

// Where the file puts the car at recording time `tt`.
void file_at(double tt, double& x, double& z, double& v) {
    const std::size_t n = F.ft.size();
    if (!n) return;
    std::size_t i = 0;
    while (i + 1 < n && F.ft[i + 1] < tt) ++i;
    if (i + 1 >= n) {
        x = F.fx[n - 1], z = F.fz[n - 1];
        v = n >= 2 && F.ft[n - 1] > F.ft[n - 2] ? (F.fx[n - 1] - F.fx[n - 2]) / (F.ft[n - 1] - F.ft[n - 2]) : 0;
        return;
    }
    const double span = F.ft[i + 1] - F.ft[i];
    double u          = span > 0 ? (tt - F.ft[i]) / span : 0;
    u                 = u < 0 ? 0 : u > 1 ? 1 : u;
    x = F.fx[i] + (F.fx[i + 1] - F.fx[i]) * u;
    z = F.fz[i] + (F.fz[i + 1] - F.fz[i]) * u;
    v = span > 0 ? (F.fx[i + 1] - F.fx[i]) / span : 0;
}

class FakeOps : public GameOps {
public:
    bool prepare(Features&) override { return true; }
    bool read_world(World& w) override {
        w       = World{};
        w.valid = true;
        w.gate  = REFUSE_NONE;
        w.render = 3;
        w.clock = F.clock;
        w.track = F.track;
        return true;
    }
    Op take(Hold, const Take&, Record&) override { return OP_OK; }
    Op give_back(Hold, Record&) override { return OP_OK; }
    Op check(Hold, const Record&) override { return OP_OK; }
    Op give_back_plain(Hold, Record&) override { return OP_OK; }
    uint64_t heartbeat(HookId) override { return 0; }
    bool hook_working(HookId) override { return true; }
    Op keep(Hold, Record&) override { return OP_REFUSED; }
};
FakeOps g_ops;

int fake_set_file(FH2Mod*, const char* path, const void* data, size_t size) {
    ++F.set_files;
    const std::string s(static_cast<const char*>(data), size);
    if (std::strstr(path, ".fcx")) {
        F.fcx = s;
        parse_fcx();
    } else F.xml = s;
    return 1;
}

// One tick of the game and of takes.cpp. With the tab on (the session's TAKES tab is the one showing) the tab's frame
// runs first, with this tick's buttons, as the session runs it before takes_tick.
uint64_t g_n_tick;
bool g_tab_on;
Buttons g_btn;
TabOut g_out;
CarPose g_last_car;
void tick(int n = 1) {
    for (int k = 0; k < n; ++k) {
        F.wall += 16;
        const double dt = 0.016;
        const bool open = F.mode == MODE_OPEN || F.mode == MODE_OPENING || F.mode == MODE_LEAVING;
        const double s  = F.paused ? 0 : open ? F.speed : 1.0;
        F.clock += dt * s;
        if (F.busy && F.ready_in > 0) --F.ready_in;
        if (F.playing && s > 0) {
            F.cin_t += static_cast<float>(dt * s);
            if (F.cin_t <= F.dur) file_at(F.start + F.cin_t, F.x, F.z, F.v); // the cinematic drives the car
        } else if (s > 0) F.x += F.v * dt * s;
        Frame f{};
        f.n             = ++g_n_tick;
        f.now_ms        = F.wall;
        f.dt            = dt;
        f.hud           = FH2_HUD_ON_SCREEN;
        f.car.valid     = true;
        f.car.pos       = V3{F.x, 120 + F.lift, F.z};
        f.car.row[0]    = V3{0, 0, -1};
        f.car.row[1]    = V3{0, 1, 0};
        f.car.row[2]    = V3{1, 0, 0};
        f.car.vel       = V3{F.v, 0, 0};
        f.car.speed_mps = std::fabs(F.v);
        make_level_frame(f.car);
        f.in.b          = g_btn;
        f.in.tab_jump   = -1;
        g_btn           = Buttons{};
        g_last_car      = f.car;
        if (g_tab_on && F.mode == MODE_OPEN) takes_frame(f, g_out);
        takes_tick(f, F.mode, true);
        g_down.clear();
        Sleep(0);
    }
}
// Ticks until `cond` (the writer thread is a real thread), at most `max`.
template <class C> bool until(C cond, int max = 6000) {
    for (int i = 0; i < max; ++i) {
        if (cond()) return true;
        tick();
        if (i % 50 == 0) Sleep(1);
    }
    return cond();
}
void press(std::initializer_list<int> keys) {
    g_down = keys;
    tick();
}
// The pad on the tab: a press (a button with no hold), or a hold reaching its time.
void pad(Btn b) {
    g_btn         = Buttons{};
    g_btn.down    = bit(b);
    g_btn.pressed = bit(b);
    tick();
}
void pad_held(Btn b) {
    g_btn      = Buttons{};
    g_btn.down = bit(b);
    g_btn.held = bit(b);
    tick();
}
bool logged(const char* text) {
    for (const std::string& s : F.logs)
        if (s.find(text) != std::string::npos) return true;
    return false;
}
int count_logged(const char* text) {
    int n = 0;
    for (const std::string& s : F.logs) n += s.find(text) != std::string::npos ? 1 : 0;
    return n;
}
std::string last_with(const char* text) {
    for (auto it = F.logs.rbegin(); it != F.logs.rend(); ++it)
        if (it->find(text) != std::string::npos) return *it;
    return "";
}
double number_after(const std::string& s, const char* what) {
    const std::size_t p = s.find(what);
    return p == std::string::npos ? -1 : std::atof(s.c_str() + p + std::strlen(what));
}
bool last_tip(int id, int a) { return !g_tips.empty() && g_tips.back().id == id && g_tips.back().a == a; }
UiInput ui() {
    UiInput u{};
    takes_fill_ui(u);
    return u;
}
bool has_file(const wchar_t* name) {
    for (const auto& f : g_files)
        if (f.first.find(name) != std::wstring::npos) return true;
    return false;
}
// The session's undo and redo (main.cpp's open_frame), for UNDO_TAKE entries.
bool undo() {
    if (g_undo.empty()) return false;
    const UndoEntry e = g_undo.back();
    g_undo.pop_back();
    UndoEntry now = e;
    takes_snapshot(e.slot, now);
    g_redo.push_back(now);
    takes_apply(e);
    return true;
}
bool redo() {
    if (g_redo.empty()) return false;
    const UndoEntry e = g_redo.back();
    g_redo.pop_back();
    UndoEntry now = e;
    takes_snapshot(e.slot, now);
    g_undo.push_back(now);
    takes_apply(e);
    return true;
}
// A drive of `secs` at `mps` with Director Mode closed, then stopped (or not), then Director Mode open.
void drive(double secs, double mps, bool stop) {
    F.mode = MODE_IDLE;
    F.v    = mps;
    tick(static_cast<int>(secs / 0.016 + 0.5));
    if (stop) {
        F.v = 0;
        tick(30);
    }
    F.mode  = MODE_OPEN;
    F.speed = 0;
    tick(3);
}

} // namespace

// ---- stand-ins for what takes.cpp calls outside itself ------------------------------------------------------------

namespace dm {
const Settings& settings() { return g_set; }
Progress& progress() { return g_progress; }
uint64_t now_ms() { return F.wall; }
static void add_log(const char* fmt, va_list ap) {
    char buf[1200];
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    F.logs.push_back(buf);
    if (g_echo) std::printf("    | %s\n", buf);
}
void log_line(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    add_log(fmt, ap);
    va_end(ap);
}
void log_own(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    add_log(fmt, ap);
    va_end(ap);
}
void notes_event(const char*, ...) {}
bool hud_sound(uint32_t) {
    ++F.sounds;
    return true;
}
bool hud_pulse() {
    ++F.pulses;
    return true;
}
void tip_post(TipId id, int a, int b) {
    g_tips.push_back(Tip{id, a, b});
    if (g_echo) std::printf("    | (tip %d, %d, %d)\n", id, a, b);
}
void undo_push_change(const UndoEntry& e) {
    g_undo.push_back(e);
    g_redo.clear();
}
GameOps* game_ops() { return &g_ops; }
int mode() { return F.mode; }
bool take_speed(float v) {
    if (F.mode != MODE_OPEN) return false;
    F.speed = v;
    return true;
}
void set_take_relax(bool on) { F.relaxed = on; }
bool take_relaxed() { return F.relaxed; }

// The shot and the camera (shot.cpp, camera.cpp).
const Shot& shot_get() { return g_shot; }
int shot_play_state() { return g_shot_play; }
Pose shot_eval(const Shot&, const CarPose& car, double t) { // a pose only this stand-in makes: 3 m up, t m ahead
    return look_at(car.pos + V3{t, 3, 0}, car.pos, fov_from_mm(50));
}
const CamState& cam() { return g_cam; }
V3 g_fly_car; // the car the last cam_fly was given
void cam_fly(const Frame& f) {
    ++g_flies;
    g_fly_car = f.car.pos;
}
void cam_put(const Pose& p) { // as the camera's: a put takes the pose's lens with it (SPEC 26)
    ++g_puts;
    g_last_put = g_cam.pose = p;
    g_cam.focus_m  = p.focus;
    g_cam.aperture = p.aperture;
}
void cam_glide(const Pose& p, double seconds) {
    if (seconds <= 0) ++g_cuts;
    g_last_put = g_cam.pose = p;
    g_cam.focus_m  = p.focus;
    g_cam.aperture = p.aperture;
}
void cam_back_to_car(const CarPose&) {}
void cam_set_follow(bool on, const CarPose&) {
    g_cam.follow = on;
}
void cam_cycle_speed(int) {}

// The store (store.cpp): its files in memory.
const wchar_t* store_dir() { return L"X:\\fh2-mods\\DirectorMode"; }
void store_write_file(const wchar_t* path, const char* text) {
    g_files[path] = text;
    ++g_writes;
}
void store_move_file(const wchar_t* from, const wchar_t* to) {
    const auto it = g_files.find(from);
    if (it == g_files.end()) return;
    g_files[to] = it->second;
    g_files.erase(it);
}
bool store_read_text(const wchar_t* path, char* out, std::size_t n, std::size_t& got) {
    const auto it = g_files.find(path);
    if (it == g_files.end() || it->second.size() + 1 > n) return false;
    std::memcpy(out, it->second.c_str(), it->second.size() + 1);
    got = it->second.size();
    return true;
}

bool ops_takes_checked(bool& r, bool& t) {
    r = t = true;
    return true;
}
bool ops_rec_tick(RecTick& o) {
    o           = RecTick{};
    o.ok        = true;
    o.clock     = F.clock;
    o.gm        = reinterpret_cast<void*>(1);
    o.sim       = reinterpret_cast<void*>(2);
    o.car       = reinterpret_cast<void*>(3);
    o.dyn       = reinterpret_cast<void*>(4);
    o.pw        = reinterpret_cast<void*>(5);
    o.paused    = F.paused;
    o.pos[0]    = static_cast<float>(F.x);
    o.pos[1]    = 120;
    o.pos[2]    = static_cast<float>(F.z);
    o.speed_mps = static_cast<float>(std::fabs(F.v));
    return true;
}
bool ops_rec_bounds(void*, RecBounds& b) {
    b = {RB_DEFAULTS, {-16000, -16000, -16000, 0}, {16000, 16000, 16000, 0}};
    return true;
}
bool ops_rec_sample(RecSample& s, const char**) {
    s        = RecSample{};
    s.t      = F.clock;
    s.pos[0] = static_cast<float>(F.x);
    s.pos[1] = 120;
    s.pos[2] = static_cast<float>(F.z);
    s.rows[0][2] = -1; // facing +x: right (0,0,-1), up (0,1,0), forward (1,0,0)
    s.rows[1][1] = 1;
    s.rows[2][0] = 1;
    s.vel[0]  = static_cast<float>(F.v);
    s.in[0]   = F.v > 0 ? 0.5f : 0.0f;
    s.gear    = 3;
    s.engine  = 500;
    s.redline = 900;
    ops_rec_bounds(nullptr, s.b);
    take_encode(s, s.b, s.game);
    s.game_ok = true;
    return true;
}
int ops_game_sees(const char* p) { return std::strstr(p, ".req") ? 0 : F.sees && F.set_files > 0 ? 1 : 0; }
int ops_cin_other() { return F.other ? 1 : 0; }
bool ops_cin_load(const char*, char*, std::size_t) {
    ++F.loads;
    F.busy     = true;
    F.ready_in = 3;
    F.playing  = false;
    F.cin_t    = 0;
    F.dur      = static_cast<float>(attr(F.xml, "<Timeline duration=\""));
    F.start    = attr(F.xml, "StartTime=\"");
    return true;
}
bool ops_cin_poll(CinPoll& p) {
    p = CinPoll{};
    if (!F.busy) return false;
    p.ok    = true;
    p.state = F.ready_in ? 3 : 4;
    p.ready = F.ready_in == 0;
    if (!p.ready) return true;
    p.duration = F.dur;
    p.t        = F.cin_t;
    p.playing  = F.playing && F.cin_t <= F.dur;
    p.finished = F.playing && F.cin_t > F.dur;
    return true;
}
bool ops_cin_play() {
    ++F.plays;
    F.playing = true;
    F.cin_t   = 0;
    return true;
}
bool ops_cin_set_time(float t) {
    ++F.settimes;
    F.cin_t = t;
    return true;
}
void ops_cin_end(char* note, std::size_t n) {
    note[0] = 0;
    if (!F.busy) return;
    ++F.ends;
    F.busy = F.playing = false;
    std::snprintf(note, n, "unloaded (the fake)");
}
bool ops_cin_busy() { return F.busy; }
bool ops_car_flags(uint8_t out[4]) {
    std::memset(out, 0, 4);
    return true;
}
void ops_take_camera(int style) { F.take_cam = style; }
void ops_post_stats(PostStats& o, bool) { o = PostStats{}; }
} // namespace dm

namespace {

FH2ModApi g_api_fake{};
FH2Mod* g_mod_fake = reinterpret_cast<FH2Mod*>(&g_api_fake);

// ---- 0.2.2's cases: the recorder, a take from end to end and every probe key (Probe=1) ---------------------------------

void probe_cases() {
    takes_init(&g_api_fake, g_mod_fake);
    check(F.set_files == 2 && logged("claimed at start-up, as placeholders") && F.fcx.size() == 122,
          "fh2mod_init claims both files with placeholders");

    // 1. The recorder: 4 s at rest, 30 s at 20 m/s, then standing still.
    tick(250);
    F.v = 20;
    tick(1875); // 30 s
    F.v = 0;
    tick(500); // 8 s at rest: the drive has ended
    check(logged("The recorder: drive 1 starts."), "a drive starts when the car moves");

    // 2. Open, Ctrl+F5: the last drive plays and the world freezes again at its end.
    F.mode  = MODE_OPEN;
    F.speed = 0;
    tick(10);
    const double x_rest = F.x;
    press({VK_CONTROL, VK_F5});
    check(F.set_files == 2 || F.set_files == 4, "Ctrl+F5 queues the take's files");
    check(until([] { return F.plays == 1; }), "the take is written, loaded and played");
    tick(5);
    const std::string start = last_with("take 1: the last drive");
    const double samples    = number_after(start, "the last drive, ");
    check(samples >= 148 && samples <= 155, "the take holds the drive's 30 s and no more than 0.4 s of standing still");
    check(logged("the game read this take's file"), "the cinematic read back this take's own length");
    check(F.speed == 1.0f && F.relaxed, "the world runs at speed 1 and the ledger is relaxed while it plays");
    check(std::fabs(F.x - 0) < 25, "the car was placed at the drive's start");
    check(until([] { return !F.busy; }, 4000) && logged("take 1 ended (it ended by itself)"), "the take ends by itself");
    check(F.speed == 0.0f && !F.relaxed, "the world is frozen again and the ledger no longer relaxed");
    const std::string end = last_with("take 1 ended");
    check(number_after(end, "handed back at ") < 5 && number_after(end, "km/h, ") < 1.0,
          "a drive ends standing still, so the car is handed back at rest within a metre of its recorded end");
    check(std::fabs(F.x - x_rest) < 3, "the car ends where the drive ended");

    // 3. PR3 and PR4 in a second take: speed 0 for 3 s, quarter speed for 5 s, a seek, a skip by reloading.
    F.v = 0;
    press({VK_CONTROL, VK_F5});
    check(until([] { return F.plays == 2; }), "a second take plays");
    tick(120);
    press({VK_CONTROL, VK_F6});
    check(F.speed == 0.0f && logged("the world stopped for 3 s"), "Ctrl+F6 stops the world for 3 s");
    tick(200);
    check(F.speed == 1.0f && logged("back to speed 1 after 3.0 s at 0.00: the cinematic moved 0.00 s"),
          "speed 1 comes back after 3 s, the cinematic having stood still");
    press({VK_CONTROL, VK_SHIFT, VK_F6});
    check(F.speed == 0.25f && logged("quarter speed for 5 s"), "Ctrl+Shift+F6: quarter speed for 5 s");
    tick(320);
    check(F.speed == 1.0f && logged("(0.25 a second)"), "the cinematic ran at a quarter speed meanwhile");
    const float before = F.cin_t;
    press({VK_CONTROL, VK_F7});
    check(F.settimes == 1 && F.cin_t > before + 4.9f && logged("by Cinematic::SetTime"), "Ctrl+F7 seeks 5 s on");
    tick(70);
    check(logged("1 s after the seek"), "a line a second after the seek");
    const std::size_t whole = F.ft.size();
    const double first_x    = F.fx.empty() ? 0 : F.fx.front();
    press({VK_CONTROL, VK_SHIFT, VK_F7});
    check(logged("skip by reloading"), "Ctrl+Shift+F7 stops the cinematic to reload it");
    check(until([] { return F.plays == 3; }) && logged("plays on from"), "the reload plays on from 5 s later");
    // In the game a recording started at a later StartTime left the car standing; a recording of its own doesn't.
    check(F.start == 0 && F.ft.size() >= 2 && F.ft.size() < whole && F.ft.front() == 0 && F.fx.front() > first_x + 1,
          "the reloaded take is a recording of its own from 5 s later on, started at StartTime 0 as a whole take is");
    check(F.relaxed && F.speed == 1.0f, "the world stays at speed 1 through the reload");
    check(until([] { return !F.busy; }, 4000) && logged("take 2 ended (it ended by itself)"), "the second take ends");

    // 4. The game pauses during a take: it stops, and the world is frozen once the game carries on.
    press({VK_CONTROL, VK_F5});
    check(until([] { return F.plays == 4; }), "a third take plays");
    tick(60);
    F.mode = MODE_AWAY;
    tick(2);
    check(!F.busy && logged("take 3 ended (the game paused)"), "the game's pause stops the take");
    F.speed = 1.0f; // the ledger takes the speed again with the take's value
    F.mode  = MODE_OPEN;
    tick(2);
    check(F.speed == 0.0f && logged("frozen again"), "Director Mode freezes the world once the game carries on");

    // 5. PR6: keep the drive as the far take, drive 3 km on, play it, and the put-back.
    F.mode = MODE_IDLE;
    F.v    = 0;
    tick(10);
    F.mode  = MODE_OPEN;
    F.speed = 0;
    press({VK_CONTROL, VK_F11});
    check(logged("is kept as the far take"), "Ctrl+F11 keeps the last drive as the far take");
    F.mode = MODE_IDLE;
    tick(250);
    F.v = 50;
    tick(3750); // 3 km in 60 s
    F.v = 0;
    tick(500);
    const double home = F.x;
    F.mode            = MODE_OPEN;
    F.speed           = 0;
    tick(5);
    press({VK_CONTROL, VK_SHIFT, VK_F11});
    check(until([] { return F.plays == 5; }), "the far take plays");
    tick(5);
    check(F.x < home - 2000, "the far take places the car kilometres away");
    check(until([] { return logged("the put-back plays in 1 s"); }, 4000), "the far take ends and the put-back is due");
    check(until([] { return logged("the put-back: the car is"); }, 4000), "the put-back plays and ends");
    check(std::fabs(F.x - home) < 0.5, "the put-back leaves the car where it was before the far take");

    // 6. Refusals: no take while moving, none without a drive at all, F6 without a take.
    const int s0 = F.sounds;
    F.v          = 10;
    press({VK_CONTROL, VK_F5});
    check(F.sounds == s0 + 1 && logged("a take starts from a car at rest"), "no take while the car moves");
    F.v = 0;
    press({VK_CONTROL, VK_F6});
    check(F.sounds == s0 + 2 && logged("work while a take plays"), "Ctrl+F6 without a take is refused");
}

// ---- 0.3.0: the TAKES tab ---------------------------------------------------------------------------------------------

void tab_cases() {
    // 7. The list. After the probe's cases: the 60 s drive of 3 km is the last one, the 30 s drive the one before.
    g_tab_on = true;
    g_set.probe = 0;
    tick(2);
    UiInput u = ui();
    check(takes_tab(), "the tab shows with Takes=1 and both start-up checks passed");
    check(u.take_count == 2 && u.take_rows[0].kind == TAKE_ROW_LAST && u.take_rows[1].kind == TAKE_ROW_BEFORE,
          "the list: LAST DRIVE, then DRIVE BEFORE");
    check(u.take_rows[0].length > 55 && u.take_rows[0].length <= 60.01f && std::fabs(u.take_rows[1].length - 30) < 1,
          "each with its length, without the standing still at its end (a minute at most)");
    check(u.take_sel == 0 && u.take_style == TSTYLE_CHASE && u.take_play == TAKE_IDLE && u.take_can_pause && u.take_can_skip,
          "it opens on LAST DRIVE with the Chase camera, nothing playing");
    const int logs_probe = static_cast<int>(F.logs.size());
    press({VK_CONTROL, VK_F5});
    check(static_cast<int>(F.logs.size()) == logs_probe && !F.busy, "with Probe=0 the probe's keys do nothing at all");

    // 8. Refusals before anything is written: each is a card (the ERROR sound comes with it) and a line in the log.
    const int loads0 = F.loads, files0 = F.set_files;
    pad(BTN_Y);
    check(last_tip(TIP_TAKE_REFUSED, TR_TOO_FAR) && g_tips.back().b >= 25 && g_tips.back().b <= 32 &&
              logged("TakeFarM in DirectorMode.ini is 2000"),
          "Y on a drive that starts 3 km away: refused with its distance (TakeFarM=2000)");
    g_set.take_far_m = 5000;
    F.track          = kTrackStorm;
    pad(BTN_Y);
    check(last_tip(TIP_TAKE_REFUSED, TR_OTHER_MAP) && logged("was recorded on the mainland (map 542) and you're on map 549"),
          "a drive of the mainland isn't played on Storm Island");
    F.track = kTrackMainland;
    F.other = true;
    pad(BTN_Y);
    check(last_tip(TIP_TAKE_REFUSED, TR_CINEMATIC), "another cinematic on the test scene: refused, not unloaded");
    F.other     = false;
    g_shot_play = PLAY_PLAYING;
    pad(BTN_Y);
    check(last_tip(TIP_TAKE_REFUSED, TR_SHOT_PLAYING), "a shot, a saved slot or Action playing: refused");
    g_shot_play = PLAY_NONE;
    check(F.loads == loads0 && F.set_files == files0 && !takes_playing() && F.speed == 0.0f,
          "none of those wrote a file, loaded anything or let the world run");
    F.sees = false;
    pad(BTN_Y);
    check(until([] { return last_tip(TIP_TAKE_REFUSED, TR_FILES); }) && logged("the game sees game:") && !F.busy,
          "the game not seeing the take's files (PR1): refused after they're written, nothing loaded");
    check(F.speed == 0.0f && !F.relaxed && ui().take_play == TAKE_IDLE, "... and the world never ran");
    F.sees = true;

    // 9. Playing the last drive: Chase, posed from the car each tick, re-posed after the game's update (TakeCamera=Post).
    const int plays0 = F.plays, cuts0 = g_cuts;
    g_tips.clear();
    pad(BTN_Y);
    check(g_out.busy && takes_playing(), "Y plays: the tab is busy from that tick (B and X are its own, no tab change)");
    check(until([plays0] { return F.plays == plays0 + 1; }), "the take is written, loaded and played");
    tick(40);
    u = ui();
    check(u.take_play == TAKE_PLAYING && u.take_now.kind == TAKE_ROW_LAST && u.take_now.length > 55 && u.take_t > 0.3 &&
              u.take_t < 2.0,
          "the screens are told: playing, the last drive, its length, how far in");
    check(F.speed == 1.0f && F.relaxed && F.take_cam == TCAM_POST, "the world runs, relaxed; the camera is posed again in PostUpdate");
    check(g_cuts > cuts0 && g_puts > 20, "the camera cuts to the car where the take starts, then follows every tick");
    const V3 back = g_last_car.pos - g_last_put.eye;
    check(back.x > 6.4 && back.x < 8.6 && std::fabs(back.z) < 0.5 && std::fabs(back.y + 2.0) < 0.01,
          "Chase: 6.5 to 8.5 m behind the car and 2 m above it");
    check(logged(": the last drive, ") && logged("camera: the same posed again in PostUpdate"),
          "the take's line names the drive and the camera's mode");
    g_cam.aperture = 2.8; // LENS: f/2.8, focused 12.5 m away
    g_cam.focus_m  = 12.5;
    tick(3);
    check(g_last_put.aperture == 2.8 && g_last_put.focus == 12.5 && g_cam.aperture == 2.8,
          "a rig camera keeps the focus and aperture LENS left on the camera (its own pose has none)");

    // The camera while it plays: up and down go round the six, YOUR SHOT passed over without 2 keys.
    const int cuts1 = g_cuts;
    pad(BTN_DOWN);
    check(ui().take_style == TSTYLE_LOW_CHASE && g_cuts == cuts1 + 1, "down: Low chase, with a cut");
    tick(3);
    check(std::fabs((g_last_car.pos - g_last_put.eye).y + 0.55) < 0.01, "Low chase is 0.55 m above the car");
    pad(BTN_DOWN);
    pad(BTN_DOWN);
    check(ui().take_style == TSTYLE_ORBIT, "Helicopter, then Orbit");
    tick(2);
    const V3 orb = g_last_put.eye - g_last_car.pos;
    check(std::fabs(std::sqrt(orb.x * orb.x + orb.z * orb.z) - 7.5) < 0.01 && std::fabs(orb.y - 1.2) < 0.01,
          "Orbit: 7.5 m from the car at eye height");
    pad(BTN_DOWN);
    check(ui().take_style == TSTYLE_FREE && F.take_cam == TCAM_TICK, "down again: Free (YOUR SHOT has no 2 keys), posed in the tick");
    const int flies0 = g_flies, puts0 = g_puts;
    tick(10);
    check(g_flies == flies0 + 10 && g_puts == puts0, "Free: the sticks fly the camera, nothing is put");
    g_btn.tapped = bit(BTN_R3);
    tick();
    check(g_cam.follow && g_out.hold_mask == bit(BTN_R3), "Free: R3 still turns Follow car on (the one hold while a take plays)");
    g_btn.tapped = bit(BTN_R3);
    tick();
    pad(BTN_UP);
    check(ui().take_style == TSTYLE_ORBIT && F.take_cam == TCAM_POST, "up: back to Orbit, past YOUR SHOT again");
    g_shot.count = 2;
    pad(BTN_DOWN);
    tick(2);
    check(ui().take_style == TSTYLE_YOUR_SHOT && std::fabs((g_last_put.eye - g_last_car.pos).y - 3.0) < 1e-9 &&
              std::fabs((g_last_put.eye - g_last_car.pos).x - ui().take_t) < 0.05,
          "with 2 keys YOUR SHOT is offered: the evaluator round the car at the take's time");
    check(g_last_put.aperture == 0 && g_cam.aperture == 0, "... with its keys' own focus and aperture, not the camera's");
    g_shot.count = 0;
    tick(2);
    check(ui().take_style == TSTYLE_CHASE, "the shot's keys gone: back to Chase");

    // Pause (TakePause=1): A stops the world and carries on; a long pause doesn't end the take.
    pad(BTN_A);
    const float t_pause = F.cin_t;
    check(F.speed == 0.0f && ui().take_play == TAKE_PAUSED && logged("paused at"), "A pauses: the world is stopped");
    tick(900); // 14 s
    check(F.cin_t == t_pause && takes_playing() && F.relaxed, "the take stands still, and isn't given up on, for as long as it's paused");
    pad(BTN_A);
    check(F.speed == 1.0f && ui().take_play == TAKE_PLAYING && logged("carries on from"), "A again carries on");
    tick(40);
    check(F.cin_t > t_pause + 0.5f && logged("0.5 s after speed 1 came back"), "it plays on, with the line half a second later");
    g_set.take_pause = 0;
    pad(BTN_A);
    pad(BTN_A);
    check(F.speed == 1.0f && ui().take_play == TAKE_PLAYING && !ui().take_can_pause &&
              count_logged("TakePause=0 in DirectorMode.ini: A does nothing") == 1,
          "TakePause=0: A does nothing, the prompt goes, one line says so");
    g_set.take_pause = 1;

    // Skip by reloading (TakeSkip=Reload): the take's files written again from the skip's place on, and loaded again.
    const int plays1 = F.plays, loads1 = F.loads, seeks0 = count_logged("1 s after the seek");
    const double tt1 = ui().take_t;
    const std::size_t whole1 = F.ft.size();
    pad(BTN_RIGHT);
    check(logged("by reloading (TakeSkip=Reload)") && std::fabs(ui().take_t - (tt1 + 5)) < 0.1 &&
              ui().take_play == TAKE_PLAYING,
          "right: 5 s on, the screens already there while it reloads");
    check(until([plays1] { return F.plays == plays1 + 1; }) && F.loads == loads1 + 1 && F.start == 0 && F.ft.size() < whole1 &&
              F.ft.front() == 0 && std::fabs(ui().take_t - (tt1 + 5)) < 0.4,
          "the take loads again as a recording from 5 s later on (StartTime 0) and plays on from there");
    check(F.relaxed && F.speed == 1.0f && logged("plays on from"), "the world stays at speed 1 through it");
    tick(60);
    const double tt2 = ui().take_t;
    const std::size_t part = F.ft.size();
    pad(BTN_LEFT);
    check(until([plays1] { return F.plays == plays1 + 2; }) && F.start == 0 && F.ft.size() > part && std::fabs(ui().take_t - (tt2 - 5)) < 0.4,
          "left: 5 s back, the same way");
    tick(30);
    pad(BTN_A);
    pad(BTN_RIGHT);
    check(until([plays1] { return F.plays == plays1 + 3; }) && F.speed == 1.0f && ui().take_play == TAKE_PLAYING,
          "a skip while paused carries on first (nothing loads in a stopped world)");
    // Stopping: Y, the world frozen again, the car left moving, the tip.
    tick(60);
    g_tips.clear();
    pad(BTN_Y);
    check(!F.busy && F.speed == 0.0f && !F.relaxed && ui().take_play == TAKE_IDLE && logged("ended (you stopped it)"),
          "Y stops it: the cinematic unloaded, the world frozen again");
    check(g_last_car.speed_mps > 40 && last_tip(TIP_TAKE_ENDED, 0),
          "the car is where the take left it, still moving, and the card says so");
    check(F.take_cam == TCAM_TICK, "the camera is the tick's alone again");

    // From a car left moving the next take plays all the same; B stops it.
    const int plays2 = F.plays;
    pad(BTN_Y);
    check(until([plays2] { return F.plays == plays2 + 1; }), "Y again: a take plays from the car left moving in the frozen world");
    tick(30);
    pad(BTN_B);
    check(!F.busy && F.speed == 0.0f && !g_out.leave, "B stops it too, and doesn't leave on that press");
    // The last skip's line was still due (1.5 s after it) when Y stopped that take: it mustn't turn up in this one.
    check(count_logged("1 s after the seek") == seeks0, "a skip's line still due when its take stopped doesn't fire in the next take");

    // Skip by Cinematic::SetTime (TakeSkip=SetTime), and Off.
    g_set.take_skip = TSKIP_SETTIME;
    const int plays3 = F.plays, set0 = F.settimes;
    pad(BTN_Y);
    until([plays3] { return F.plays == plays3 + 1; });
    tick(400);
    const float c0 = F.cin_t;
    pad(BTN_RIGHT);
    check(F.settimes == set0 + 1 && std::fabs(F.cin_t - (c0 + 5)) < 0.1 && F.plays == plays3 + 1 &&
              logged("by Cinematic::SetTime (TakeSkip=SetTime)"),
          "TakeSkip=SetTime: right seeks 5 s on, nothing is loaded again");
    pad(BTN_LEFT);
    check(F.settimes == set0 + 2 && std::fabs(F.cin_t - c0) < 0.1, "... and left seeks 5 s back");
    tick(70);
    check(logged("1 s after the seek"), "a line a second after the seek");
    g_set.take_skip = TSKIP_OFF;
    const float c1 = F.cin_t;
    pad(BTN_RIGHT);
    pad(BTN_LEFT);
    check(F.settimes == set0 + 2 && F.plays == plays3 + 1 && std::fabs(F.cin_t - c1) < 0.1 && !ui().take_can_skip &&
              count_logged("TakeSkip=Off in DirectorMode.ini: left and right do nothing") == 1,
          "TakeSkip=Off: left and right do nothing, the prompt goes, one line says so");
    g_set.take_skip = TSKIP_RELOAD;
    // Near the end a skip on has nowhere to go: the ERROR sound alone.
    until([] { return ui().take_t > ui().take_now.length - 1.2 || !F.busy; }, 4000);
    const int snd0 = F.sounds, loads2 = F.loads;
    pad(BTN_RIGHT);
    check(F.sounds == snd0 + 1 && F.loads == loads2 && F.busy, "a skip on with under a second left: the ERROR sound, nothing else");
    // The end by itself.
    g_tips.clear();
    check(until([] { return !F.busy; }, 400) && logged("ended (it ended by itself)") && F.speed == 0.0f && !F.relaxed &&
              last_tip(TIP_TAKE_ENDED, 0),
          "the take ends by itself: the world frozen again, the card");

    // 0.3.9, the car brought first (TakeWait, every take since 0.3.10): the first load only brings the car to its start,
    // the picture held where it was, and the take starts once the car stands on the road. The car is at the drive's
    // end here, 3 km from its start.
    {
    g_set.take_wait = 1;
    F.lift            = 0.4; // the road at the take's start isn't loaded yet: the car hangs above its line
    const int plays7 = F.plays, loads7 = F.loads, puts7 = g_puts;
    const V3 was     = V3{F.x, 120 + F.lift, F.z}; // the car as Y finds it
    pad(BTN_Y);
    check(until([plays7] { return F.plays == plays7 + 1; }) && logged("the first load only brings the car to its start"),
          "Y on a take that starts 3 km away: it is loaded and played, and a line says the car is brought first");
    tick(60);
    check(std::fabs(F.x - was.x) > 2000 && ui().take_play == TAKE_LOADING && ui().take_t == 0 && F.loads == loads7 + 1,
          "while the car hangs over its line the screens are told LOADING, at the take's start");
    check(takes_hold_car() && len(takes_hold_car()->pos - was) < 0.01 && len(g_fly_car - was) < 0.01 && g_puts == puts7 &&
              F.take_cam == TCAM_TICK,
          "... and the camera stays with where the car was: nothing put, not posed round the car");
    pad(BTN_A);
    pad(BTN_RIGHT);
    check(F.speed == 1.0f && F.loads == loads7 + 1 && ui().take_play == TAKE_LOADING, "A and the skips wait for the take");
    F.lift = 0; // the road is there: the car comes down
    check(until([plays7] { return F.plays == plays7 + 2; }, 200) && logged("its car stands on the road"),
          "once the car stands on the road the take is loaded again, from 0");
    tick(40);
    u = ui();
    check(u.take_play == TAKE_PLAYING && u.take_t > 0.3 && u.take_t < 2.0 && !takes_hold_car() && F.take_cam == TCAM_POST &&
              g_puts > puts7 + 20,
          "... and plays from its start, the camera on the take's car");
    pad(BTN_Y);
    // A road that never comes: the take starts anyway after 5 s.
    F.x    = was.x;
    F.lift = 0.4;
    const int plays8 = F.plays;
    pad(BTN_Y);
    until([plays8] { return F.plays == plays8 + 1; });
    tick(275);
    check(F.plays == plays8 + 1 && ui().take_play == TAKE_LOADING, "a car still hanging 4.4 s on: still waiting");
    check(until([plays8] { return F.plays == plays8 + 2; }, 200) && logged("the take starts anyway"),
          "after 5 s the take starts anyway, and a line says the car wasn't on the road");
    tick(5);
    check(ui().take_play == TAKE_PLAYING && !takes_hold_car(), "... as a take playing");
    pad(BTN_Y);
    // 0.3.10: 21 November. Y during LOADING calls the take off with the car at its start, still hanging; played again
    // from there at once, 0.3.9 didn't wait (it was near) and the car hung. Every take waits now.
    F.x    = was.x;
    const int plays9 = F.plays;
    pad(BTN_Y);
    until([plays9] { return F.plays == plays9 + 1; });
    tick(30);
    pad(BTN_Y);
    tick(2);
    check(!F.busy && F.speed == 0.0f && ui().take_play == TAKE_IDLE && std::fabs(F.x - F.fx.front()) < 50.0 &&
              std::fabs(F.x - was.x) > 2000 &&
              F.plays == plays9 + 1,
          "Y during LOADING calls the take off: the car at the take's start, the world frozen, nothing loaded again");
    const int plays10 = F.plays, said10 = count_logged("the first load only brings the car to its start");
    pad(BTN_Y);
    until([plays10] { return F.plays == plays10 + 1; });
    tick(60);
    check(count_logged("the first load only brings the car to its start") == said10 + 1 && F.plays == plays10 + 1 &&
              ui().take_play == TAKE_LOADING,
          "played again at once from the take's own start, the hanging car is waited for too");
    F.lift = 0;
    check(until([plays10] { return F.plays == plays10 + 2; }, 200), "... and the take starts once it is down");
    pad(BTN_Y);
    // Near, the road there: the wait is over in a third of a second.
    const int plays11 = F.plays;
    pad(BTN_Y);
    until([plays11] { return F.plays == plays11 + 1; });
    const bool started = until([plays11] { return F.plays == plays11 + 2; }, 200);
    double after = -1;
    for (const std::string& s : F.logs)
        if (const char* at = std::strstr(s.c_str(), "its car stands on the road ")) after = std::atof(at + 27);
    check(started && after > 0.2 && after < 0.4,
          "a take whose car stands on the road at once starts after the quarter second it is checked for");
    pad(BTN_Y);
    g_set.take_wait = 0;
    }

    // TakeCamera=Tick: one line, and the camera stays the tick's.
    g_set.take_camera = 0;
    const int plays4  = F.plays;
    pad(BTN_Y);
    until([plays4] { return F.plays == plays4 + 1; });
    tick(5);
    check(F.take_cam == TCAM_TICK && logged("TakeCamera=Tick in DirectorMode.ini"), "TakeCamera=Tick: posed in the tick only, and a line says so");
    g_set.take_camera = 1;
    // Leaving during a take: the session stops it first, so leaving starts from the frozen world.
    takes_stop("Director Mode is leaving");
    check(!F.busy && F.speed == 0.0f && !F.relaxed && logged("ended (Director Mode is leaving)"),
          "leaving: the take ends first, the world frozen again");
    // A pause of the game, and the mode closing under a take.
    const int plays5 = F.plays;
    pad(BTN_Y);
    until([plays5] { return F.plays == plays5 + 1; });
    tick(30);
    F.mode = MODE_AWAY;
    tick(2);
    check(!F.busy && !F.relaxed && ui().take_play == TAKE_IDLE, "the game's pause stops a take of the tab's");
    F.speed = 1.0f;
    F.mode  = MODE_OPEN;
    tick(2);
    check(F.speed == 0.0f, "... and the world is frozen once the game carries on");
    const int plays6 = F.plays;
    pad(BTN_Y);
    until([plays6] { return F.plays == plays6 + 1; });
    tick(30);
    F.mode = MODE_IDLE; // a put-back from anywhere: a world change, the key, a fault
    tick(2);
    check(!F.busy && !F.relaxed && !takes_playing(), "the mode closing under a take: the cinematic is unloaded, nothing left relaxed");
    F.v     = 0;
    F.mode  = MODE_OPEN;
    F.speed = 0;
    tick(3);

    // 10. Keeping, deleting, undo and redo.
    g_tips.clear();
    g_undo.clear();
    const int pulses0 = F.pulses, writes0 = g_writes;
    pad(BTN_A);
    check(last_tip(TIP_TAKE_KEPT, 1) && F.pulses == pulses0 + 1 && g_writes == writes0 + 1 && has_file(L"\\takes\\take-01.txt"),
          "A keeps the last drive as take 1: the shutter, the card, its file");
    check(g_undo.size() == 1 && g_undo[0].kind == UNDO_TAKE && g_undo[0].what == UNDO_TAKE_KEPT && g_undo[0].a == 1,
          "... and an undo entry");
    u = ui();
    check(u.take_count == 3 && u.take_rows[2].kind == TAKE_ROW_KEPT && u.take_rows[2].number == 1 &&
              std::strlen(u.take_rows[2].when) == 5 && u.take_rows[2].when[2] == ':' &&
              std::fabs(u.take_rows[2].length - u.take_rows[0].length) < 0.01,
          "the list gains TAKE 1 with its length and the time it was kept");
    pad(BTN_A);
    check(g_writes == writes0 + 1 && g_undo.size() == 1 && g_tips.size() == 2 && last_tip(TIP_TAKE_KEPT, 1),
          "A again on the same drive keeps nothing twice: the card says where it is");
    pad(BTN_DOWN);
    pad(BTN_A);
    check(last_tip(TIP_TAKE_KEPT, 2) && has_file(L"take-02.txt") && ui().take_count == 4, "the drive before becomes take 2");
    u = ui();
    check(u.take_rows[2].number == 2 && u.take_rows[3].number == 1, "kept takes are listed newest first");
    check(!(g_out.hold_mask & bit(BTN_X)), "on a drive X has no hold (its press is the session's undo)");
    pad(BTN_DOWN); // TAKE 2
    check(ui().take_sel == 2 && (g_out.hold_mask & bit(BTN_X)), "on a kept take X has a hold");
    const int snd1 = F.sounds;
    pad(BTN_A);
    check(F.sounds == snd1 + 1 && ui().take_count == 4, "A on a kept take: the ERROR sound, nothing kept");
    pad_held(BTN_X);
    check(last_tip(TIP_TAKE_DELETED, 2) && ui().take_count == 3 && !has_file(L"take-02.txt") && has_file(L"take-02.bak.txt"),
          "X held deletes take 2: the card, and its file kept as take-02.bak.txt");
    check(g_undo.size() == 3 && g_undo.back().what == UNDO_TAKE_DELETED && g_undo.back().a == 2, "... with its undo entry");
    check(undo() && ui().take_count == 4 && ui().take_rows[2].number == 2 && has_file(L"take-02.txt") && logged("take 2 is back"),
          "undo brings take 2 back, its file too");
    check(redo() && ui().take_count == 3 && !has_file(L"take-02.txt"), "redo deletes it again");
    check(undo() && ui().take_count == 4, "undo once more: back");
    check(undo() && ui().take_count == 3 && ui().take_rows[2].number == 1 && logged("take 2 is deleted again"),
          "undoing the keep itself takes take 2 away");
    check(redo() && ui().take_count == 4 && ui().take_rows[2].number == 2, "and redo keeps it again");
    // A kept take plays like a drive, from its own start.
    const int plays7 = F.plays;
    pad(BTN_Y);
    check(until([plays7] { return F.plays == plays7 + 1; }) && ui().take_now.kind == TAKE_ROW_KEPT && ui().take_now.number == 2 &&
              logged(": take 2, "),
          "Y on TAKE 2 plays it");
    tick(20);
    check(std::fabs(F.x) < 30, "... the 30 s drive, from where it began");
    pad(BTN_Y);

    // The limit: eight kept takes; a ninth is refused with the card that says to delete one.
    for (int i = 0; i < 6; ++i) {
        drive(3.2, 20, true);
        while (ui().take_sel != 0) pad(BTN_UP); // onto LAST DRIVE
        pad(BTN_A);
    }
    u = ui();
    int kept = 0;
    for (int i = 0; i < u.take_count; ++i) kept += u.take_rows[i].kind == TAKE_ROW_KEPT ? 1 : 0;
    check(kept == 8 && u.take_count == 10 && has_file(L"take-08.txt"), "eight takes kept: ten rows in the list");
    drive(3.2, 20, true);
    while (ui().take_sel != 0) pad(BTN_UP);
    g_tips.clear();
    const int writes1 = g_writes;
    pad(BTN_A);
    check(last_tip(TIP_TAKE_REFUSED, TR_FULL) && g_writes == writes1 && logged("8 takes are kept already"),
          "a ninth is refused: the card says to delete one, nothing is written");
    // Up and down wrap round the ten rows.
    pad(BTN_UP);
    check(ui().take_sel == 9, "up from the first row goes to the last");
    pad(BTN_DOWN);
    check(ui().take_sel == 0, "and down from the last to the first");
    // B at the top of the tab leaves; left and right choose the camera.
    pad(BTN_RIGHT);
    check(ui().take_style == TSTYLE_LOW_CHASE, "right: the next camera");
    pad(BTN_LEFT);
    pad(BTN_LEFT);
    check(ui().take_style == TSTYLE_FREE, "left twice: round to Free");
    pad(BTN_RIGHT);
    pad(BTN_B);
    check(g_out.leave, "B with nothing playing leaves");

    // 11. The files, at the next launch: read back, a damaged one left out and left alone.
    std::string one;
    for (const auto& f : g_files)
        if (f.first.find(L"take-03.txt") != std::wstring::npos) one = f.second;
    check(one.find("Version=1\r\nKept=20") != std::string::npos && one.find("\r\nMap=542\r\nBounds=2 -16000 -16000 16000 16000\r\nCount=") !=
              std::string::npos && one.find("\r\nChecksum=") != std::string::npos,
          "a kept take's file: version, when, the map, the bounds, the count, a checksum");
    for (auto& f : g_files)
        if (f.first.find(L"take-05.txt") != std::wstring::npos) f.second[f.second.size() / 2] ^= 1; // one bit
    const std::size_t files_before = g_files.size();
    const float len2               = [] {
        const UiInput v = ui();
        for (int i = 0; i < v.take_count; ++i)
            if (v.take_rows[i].kind == TAKE_ROW_KEPT && v.take_rows[i].number == 2) return v.take_rows[i].length;
        return -1.0f;
    }();
    takes_test_restart();
    F.mode = MODE_IDLE;
    takes_init(&g_api_fake, g_mod_fake);
    u    = ui();
    kept = 0;
    bool five = false;
    float len2b = -2;
    for (int i = 0; i < u.take_count; ++i) {
        kept += u.take_rows[i].kind == TAKE_ROW_KEPT ? 1 : 0;
        five = five || u.take_rows[i].number == 5;
        if (u.take_rows[i].number == 2) len2b = u.take_rows[i].length;
    }
    check(kept == 7 && u.take_count == 7 && !five && logged("7 kept takes read from"),
          "after a restart the kept takes are there, without the drives and without the damaged one");
    check(logged("kept take 5 (take-05.txt) can't be used (its checksum doesn't match") && g_files.size() == files_before &&
              has_file(L"take-05.txt"),
          "the damaged file is named in one line and left as it is");
    check(len2b == len2, "a take read back is as long as the take kept");
    F.mode  = MODE_OPEN;
    F.speed = 0;
    F.v     = 0;
    tick(3);
    // TAKE 2 (the 30 s drive from x = 0) read back from its file plays from the same place, on the game's own packets.
    while (!(ui().take_rows[ui().take_sel].kind == TAKE_ROW_KEPT && ui().take_rows[ui().take_sel].number == 2)) pad(BTN_DOWN);
    const int plays8 = F.plays, enc0 = count_logged("packets encoded by Director Mode");
    pad(BTN_Y);
    check(until([plays8] { return F.plays == plays8 + 1; }) && count_logged("packets encoded by Director Mode") == enc0,
          "a take read from its file plays, its packets the game's own as kept");
    tick(20);
    check(std::fabs(F.x) < 30 && F.fx.size() >= 148 && F.fx.size() <= 155, "... the same 30 s from the same start");
    pad(BTN_Y);
    // No drive yet this launch: Y and A on an empty list say so.
    takes_test_restart();
    g_files.clear();
    takes_init(&g_api_fake, g_mod_fake);
    tick(2);
    g_tips.clear();
    check(ui().take_count == 0, "a launch with no drive and no kept take: the list is empty");
    pad(BTN_Y);
    check(last_tip(TIP_TAKE_REFUSED, TR_NO_DRIVE), "Y with no drive of 2 s or more: refused");
    pad(BTN_A);
    check(g_tips.size() == 2 && last_tip(TIP_TAKE_REFUSED, TR_NO_DRIVE), "A with no drive: refused too");

    // 12. A drive ends when Director Mode opens, and the next starts once it has closed.
    g_tips.clear();
    drive(12.0, 20, false); // opened at 72 km/h
    check(logged("ended (Director Mode opened)"), "opening Director Mode at speed ends the drive there");
    u = ui();
    check(u.take_count == 1 && std::fabs(u.take_rows[0].length - 12.0) < 0.45, "LAST DRIVE is the 12 s driven up to the opening");
    takes_opened();
    takes_opened();
    check(g_tips.size() == 1 && last_tip(TIP_JUST_DROVE, 0), "after a drive of 10 s: \"You just drove\", once a launch");
    tick(200); // open for a while: nothing is recorded
    drive(5.0, 20, false);
    u = ui();
    check(u.take_count == 2 && std::fabs(u.take_rows[0].length - 5.0) < 0.45 && std::fabs(u.take_rows[1].length - 12.0) < 0.45,
          "after leaving at speed a new drive starts: it is LAST DRIVE, the 12 s one DRIVE BEFORE");
    drive(1.0, 20, false);
    check(ui().take_count == 2 && std::fabs(ui().take_rows[0].length - 5.0) < 0.45, "a drive of under 2 s leaves the list as it was");

    // 13. Takes=0: no recorder, no takes, no tab.
    takes_test_restart();
    g_set.takes = 0;
    const int files1 = F.set_files;
    takes_init(&g_api_fake, g_mod_fake);
    check(!takes_tab() && F.set_files == files1 && logged("Takes=0 in DirectorMode.ini"), "Takes=0: no tab, no files claimed, one line");
    drive(10.0, 20, true);
    check(ui().take_count == 0, "... and nothing is recorded");
    g_set.takes = 1;
}

} // namespace

int main(int argc, char** argv) {
    const char* out_dir = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "-v") == 0) g_echo = true;
        else out_dir = argv[i];
    }
    takes_test_keys(key_fn);
    g_api_fake.api_version = 9;
    g_api_fake.set_file    = fake_set_file;
    probe_cases();
    tab_cases();
    if (out_dir) { // one more keep, only to leave a kept take's file there for the eye
        takes_test_restart();
        takes_init(&g_api_fake, g_mod_fake);
        drive(4.0, 20, true);
        pad(BTN_A);
        for (const auto& f : g_files)
            if (f.first.find(L"take-01.txt") != std::wstring::npos) {
                const std::string path = std::string(out_dir) + "\\take-01.txt";
                if (FILE* fp = std::fopen(path.c_str(), "wb")) {
                    std::fwrite(f.second.data(), 1, f.second.size(), fp);
                    std::fclose(fp);
                }
            }
    }
    std::printf("%d of %d passed\n", g_n - g_fail, g_n);
    return g_fail ? 1 : 0;
}
