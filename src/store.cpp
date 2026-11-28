// Director Mode: DirectorMode.ini and the kept work. Owner: spine (SPEC.txt section 17). What it does: SPEC.txt
// sections 8 and 12.1-12.2: the ini read once in fh2mod_init (written with its comments when missing; a missing key
// takes its default, a bad value its default with a log line), the Mods page's rows and the hotkeys' rebinds written
// back one key at a time, and the kept work (the shot, the scene and the progress) in fh2-mods\DirectorMode\work.txt,
// written to work.tmp and renamed over it (M28: TerminateProcess can't leave half a file).
//
// Threads: store_load on fh2mod_init's thread; store_save_work on the game thread (it only copies, then queues);
// store_save_key on any thread (queued); the writer thread does every file write. No __try in this file.
#include "director.hpp"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>

namespace dm {
namespace {

Settings g_set;
Progress g_progress;
std::atomic<int> g_live_feel{FEEL_SMOOTH};
std::atomic<int> g_live_tips{1};
std::atomic<int> g_live_tools{0};
std::atomic<int> g_live_look{0};

wchar_t g_ini[MAX_PATH];
wchar_t g_work_dir[MAX_PATH];
wchar_t g_work[MAX_PATH];
wchar_t g_work_tmp[MAX_PATH];
wchar_t g_work_bad[MAX_PATH];

// ---- the writer thread's queue ---------------------------------------------------------------------------------------

struct KeyJob {
    char section[32], key[32], value[64];
};
CRITICAL_SECTION g_q_cs;
bool g_q_init;
HANDLE g_q_event; // set when there's something to write
HANDLE g_writer;
KeyJob g_keys[64];
int g_key_count;
char* g_work_text;   // the newest kept work to write (only the newest matters)
bool g_busy;         // the writer is writing
std::atomic<long> g_pending{0};
// 1.0: the mod's other files (SAVED's slots), in the order asked.
struct FileJob {
    bool move;              // a rename; else a write of `text` to `a`
    wchar_t a[MAX_PATH], b[MAX_PATH];
    char* text;             // owned
};
FileJob g_files[32];
int g_file_count;

const char* const kIniText =
    "; Director Mode's settings. Every key has a line above it saying what it does; a key that's missing takes its\r\n"
    "; default. Settings > MODS changes Camera feel and Tips, and the hotkeys' rows change the keys.\r\n"
    "[DirectorMode]\r\n"
    "; 1 writes every change of the free-roam check's reads to DirectorMode.log (the dry run turns it on).\r\n"
    "Trace=0\r\n"
    "; Smooth, Normal or Snappy: how the camera eases into your stick moves. Also on the Mods page.\r\n"
    "CameraFeel=Smooth\r\n"
    "; 1 shows the tour and the tips, each once. 0 hides them. Also on the Mods page.\r\n"
    "Tips=1\r\n"
    "; 1 turns the right stick's and the mouse's up and down round. Also on the Mods page (Look).\r\n"
    "InvertLook=0\r\n"
    "; Basic or Advanced. Advanced adds the LENS tab (zoom and roll) and the keys [ ] and \\ to roll and level. Also on\r\n"
    "; the Mods page.\r\n"
    "Tools=Basic\r\n"
    "; 1 writes what you do in Director Mode to DirectorMode\\session-notes.txt, with times but no names or places,\r\n"
    "; for testers' reports. Nothing is sent anywhere. Also on the Mods page.\r\n"
    "SessionNotes=0\r\n"
    "; How fast the right stick and the mouse turn the camera, 0.25 to 4.\r\n"
    "LookSpeed=1.0\r\n"
    "; Recipes or Shot: the tab Director Mode opens on.\r\n"
    "StartIn=Recipes\r\n"
    "; Ease brings the world back up to speed over a second when you leave; Instant does it at once.\r\n"
    "Resume=Ease\r\n"
    "; PutBack or KeepScene: what SCENE's WHEN YOU LEAVE row starts on the first time.\r\n"
    "WhenYouLeave=PutBack\r\n"
    "; Leaving faster than this (km/h) shows 3-2-1 first. 0 always shows it, -1 never.\r\n"
    "CountdownKmh=30\r\n"
    "; Metres from your car at which the bar turns amber.\r\n"
    "FarWarningM=500\r\n"
    "; Metres from your car the camera can't go beyond.\r\n"
    "FarLimitM=3000\r\n"
    "; 1: hold the right mouse button and move the mouse to look.\r\n"
    "MouseLook=1\r\n"
    "; Metres above the car's position that Follow car looks at.\r\n"
    "TargetHeight=0.6\r\n"
    "; How many slots SAVED shows, 1 to 20. A change shows after a restart.\r\n"
    "SlotCount=10\r\n"
    "\r\n"
    "[Keys]\r\n"
    "; The key that opens and leaves Director Mode, as a Windows key code (114 is F3); 0 for none. The Mods page sets it.\r\n"
    "OpenKey=114\r\n"
    "; Ctrl 1, Shift 2, Alt 4, added together, held with OpenKey.\r\n"
    "OpenKeyMods=0\r\n"
    "; The controller chord, as XInput bits added together (LB 256, RB 512, X 16384: 17152); 0 for none.\r\n"
    "OpenPad=17152\r\n"
    "; The key that puts everything back from anywhere, as a Windows key code (8 is Backspace). The Mods page sets it.\r\n"
    "PutBackKey=8\r\n"
    "; Ctrl 1, Shift 2, Alt 4, added together, held with PutBackKey (1 is Ctrl).\r\n"
    "PutBackKeyMods=1\r\n"
    "\r\n"
    "[Off switches]\r\n"
    "; Each part of Director Mode that reads or changes the game can be turned off here (0) if it misbehaves.\r\n"
    "; The game's own pad read (off: the controller's copy is read instead).\r\n"
    "PadRead=1\r\n"
    "; Putting back the car camera the chord's RB changed, and a chase camera underneath while open, so the game\r\n"
    "; draws the whole car when you come from the cockpit, hood or bumper camera.\r\n"
    "CameraFix=1\r\n"
    "; SCENE's traffic row.\r\n"
    "Traffic=1\r\n"
    "; SCENE's weather row.\r\n"
    "Weather=1\r\n"
    "; SCENE's time of day and clock rows.\r\n"
    "TimeOfDay=1\r\n"
    "; SCENE's game speed row (off: the world stays frozen).\r\n"
    "SpeedRows=1\r\n"
    "; Hiding the drivatars' name tags while Director Mode is open.\r\n"
    "NameTags=1\r\n"
    "; Hiding the racing line while Director Mode is open.\r\n"
    "RacingLine=1\r\n"
    "; LENS's focus and aperture rows (the game's own depth of field; nothing is touched while the aperture is Off).\r\n"
    "Focus=1\r\n"
    "; The full-detail car while Director Mode is open: photo mode's render settings, which let the game use the\r\n"
    "; car's top model, with sharper shadows and textures. 0 keeps the car's driving detail.\r\n"
    "CarDetail=1\r\n"
    "; Drawing what is close to the camera when it is in the car or riding on it (a cabin shot, a wheel close-up):\r\n"
    "; the driver, the roof lining, the bodywork. 0 leaves it to the game's own camera, which cuts them away.\r\n"
    "NearClip=1\r\n"
    "\r\n"
    "[Advanced]\r\n"
    "; Never set this to 1 in a test build: it lets other threads write the game's memory if the game's own frame stops.\r\n"
    "EmergencyAnyThread=0\r\n"
    "\r\n"
    "[Takes]\r\n"
    "; 1 records your last drive as you go and shows the TAKES tab, where it plays back. 0 turns all of that off.\r\n"
    "Takes=1\r\n"
    "; 1: A pauses a take while it plays, and carries on. 0: A does nothing then.\r\n"
    "TakePause=1\r\n"
    "; Reload, SetTime or Off: how left and right skip 5 s while a take plays. Reload loads the take again from the new\r\n"
    "; moment; SetTime asks the game to jump there; Off takes the skip away.\r\n"
    "TakeSkip=Reload\r\n"
    "; Post or Tick: Post places a take's camera again after the game has moved the car each frame, so it doesn't\r\n"
    "; shake at speed; Tick places it once, before.\r\n"
    "TakeCamera=Post\r\n"
    "; A take that starts further than this many metres from your car isn't played. The mainland is about 10 km\r\n"
    "; across, so 20000 plays every take from anywhere on it; lower it to have far takes refused.\r\n"
    "TakeFarM=20000\r\n"
    "; 1: a take is loaded twice: first only to bring the car to its start, with the picture held where it is (the bar\r\n"
    "; says LOADING: a third of a second, or a few seconds when the take starts far away), then to play, once the car\r\n"
    "; stands on the road. 0: it plays at once, and the car can hang above the road as the take begins.\r\n"
    "TakeWait=1\r\n"
    "; 1 turns on the test keys of the TAKES probe (Ctrl+F5 and others). Leave it at 0.\r\n"
    "Probe=0\r\n";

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
    s.open_vk       = VK_F3;
    s.open_mods     = 0;
    s.open_pad      = 0x0100 | 0x0200 | 0x4000; // LB + RB + X
    s.back_vk       = VK_BACK;
    s.back_mods     = 1;                        // Ctrl
    s.pad_read = s.camera_fix = s.traffic = s.weather = s.time_of_day = s.speed_rows = 1;
    s.emergency_any_thread = 0;
    s.name_tags = s.racing_line = 1;
    s.slot_count = kDefaultSlots;
    s.tools      = 0;
    s.session_notes = 0;
    s.focus      = 1;
    s.car_detail = 1;
    s.near_clip  = 1;
    s.takes       = 1;
    s.take_pause  = 1;
    s.take_skip   = TSKIP_RELOAD;
    s.take_camera = 1;
    s.take_far_m  = 20000; // 0.3.8: past the mainland's width (8000 refused a take 8.4 km off; 7.4 to 7.7 km played)
    s.take_wait   = 1; // 0.3.10: every take (0.3.9 waited only beyond 600 m; takes played again from their start hung too)
    s.probe       = 0;
    return s;
}

// ---- reading the ini --------------------------------------------------------------------------------------------------

bool ini_raw(const char* section, const char* key, char* out, std::size_t n) {
    wchar_t ws[64], wk[64], wv[128];
    MultiByteToWideChar(CP_UTF8, 0, section, -1, ws, 64);
    MultiByteToWideChar(CP_UTF8, 0, key, -1, wk, 64);
    const DWORD k = GetPrivateProfileStringW(ws, wk, L"\x01", wv, 128, g_ini);
    if (k == 1 && wv[0] == 1) return false; // missing
    WideCharToMultiByte(CP_UTF8, 0, wv, -1, out, static_cast<int>(n), nullptr, nullptr);
    // Trim spaces and a trailing ; comment.
    char* c = std::strchr(out, ';');
    if (c) *c = 0;
    std::size_t len = std::strlen(out);
    while (len && (out[len - 1] == ' ' || out[len - 1] == '\t')) out[--len] = 0;
    char* s = out;
    while (*s == ' ' || *s == '\t') ++s;
    if (s != out) std::memmove(out, s, std::strlen(s) + 1);
    return true;
}

void bad(const char* section, const char* key, const char* value, const char* want) {
    log_line("DirectorMode.ini: [%s] %s=%s isn't %s, so Director Mode uses its default.", section, key, value, want);
}

int ini_int(const char* sec, const char* key, int def, int lo, int hi) {
    char v[64];
    if (!ini_raw(sec, key, v, sizeof v)) return def;
    char* end       = nullptr;
    const long x    = std::strtol(v, &end, 0);
    if (!v[0] || *end || x < lo || x > hi) {
        char want[64];
        std::snprintf(want, sizeof want, "a whole number from %d to %d", lo, hi);
        bad(sec, key, v, want);
        return def;
    }
    return static_cast<int>(x);
}
double ini_num(const char* sec, const char* key, double def, double lo, double hi) {
    char v[64];
    if (!ini_raw(sec, key, v, sizeof v)) return def;
    char* end      = nullptr;
    const double x = std::strtod(v, &end);
    if (!v[0] || *end || !std::isfinite(x) || x < lo || x > hi) {
        char want[64];
        std::snprintf(want, sizeof want, "a number from %g to %g", lo, hi);
        bad(sec, key, v, want);
        return def;
    }
    return x;
}
int ini_word(const char* sec, const char* key, int def, const char* const* words, int count, const char* want) {
    char v[64];
    if (!ini_raw(sec, key, v, sizeof v)) return def;
    for (int i = 0; i < count; ++i)
        if (_stricmp(v, words[i]) == 0) return i;
    bad(sec, key, v, want);
    return def;
}

bool file_exists(const wchar_t* p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

bool write_file(const wchar_t* path, const char* text, std::size_t n) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    const BOOL ok = WriteFile(h, text, static_cast<DWORD>(n), &wrote, nullptr) && wrote == n && FlushFileBuffers(h);
    CloseHandle(h);
    return ok;
}

// ---- the kept work's text (SPEC 12.2) -------------------------------------------------------------------------------

struct Work {
    Shot shot;
    SceneValues scene;
    Progress progress;
};

SceneValues scene_defaults() {
    SceneValues v{};
    v.look     = 0;
    v.traffic  = 0;
    v.time_min = -1;
    v.weather  = WX_AS_IT_WAS;
    v.clock    = 0;
    v.speed    = 0;
    v.leave    = g_set.when_leave;
    return v;
}

// The Scene and Key lines of work.txt (and of SAVED's slot files, 1.0).
int shot_lines(const Shot& shot, const SceneValues& s, char* out, std::size_t n) {
    std::size_t k = 0;
    auto put = [&](const char* fmt, auto... a) {
        if (k >= n) return;
        const int r = std::snprintf(out + k, n - k, fmt, a...);
        if (r > 0) k += static_cast<std::size_t>(r);
        if (k > n) k = n;
    };
    put("Scene=%d,%d,%d,%d,%d,%d,%d\r\n", s.look, s.traffic, s.time_min, s.weather, s.clock, s.speed, s.leave);
    const uint32_t count = shot.count <= kMaxKeys ? shot.count : kMaxKeys;
    put("Keys=%u\r\n", count);
    for (uint32_t i = 0; i < count; ++i) {
        const Key& q = shot.keys[i];
        // 1.0 appends the roll as a 14th number; 0.1.x reads the first 13 and ignores it. 0.2.4 appends the motion
        // (a KeyMotion) as a 15th; 0.2.0 to 0.2.3 read the first 14 and ignore it, so they play the shot Smooth.
        // SPEC 26 appends the focus (metres, 0 on the car) and the aperture (an f-number, 0 off) as a 16th and 17th;
        // 0.2.4 reads the first 15 and ignores them, so it plays the shot sharp all through.
        put("Key%u=%.4f,%u,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%d,%.4f,%.4f\r\n", i + 1, q.t,
            static_cast<unsigned>(q.kind), q.mm, q.azimuth, q.radius, q.height, q.frame_yaw, q.frame_pitch, q.ex, q.ey,
            q.ez, q.yaw, q.pitch, q.roll, key_motion(q), lens_focus(q.focus), lens_aperture(q.aperture));
    }
    return static_cast<int>(k < n ? k : n);
}

int work_text(const Work& w, char* out, std::size_t n) {
    std::size_t k = 0;
    auto put = [&](const char* fmt, auto... a) {
        if (k >= n) return;
        const int r = std::snprintf(out + k, n - k, fmt, a...);
        if (r > 0) k += static_cast<std::size_t>(r);
        if (k > n) k = n;
    };
    put("%s", "; Director Mode's kept work: your shot, your scene and the tour's progress. Delete this file to start "
              "afresh.\r\n");
    put("%s", "Version=1\r\n");
    put("Tour=%d\r\n", w.progress.tour);
    put("TipsSeen=0x%08X\r\n", w.progress.tips_seen);
    put("TipsSeenHi=0x%08X\r\n", w.progress.tips_seen_hi);
    put("Opens=%d\r\n", w.progress.opens);
    put("CleanHints=%d\r\n", w.progress.clean_hints);
    put("FirstLaunchDone=%d\r\n", w.progress.first_launch_done);
    if (k < n) k += static_cast<std::size_t>(shot_lines(w.shot, w.scene, out + k, n - k));
    return static_cast<int>(k < n ? k : n);
}

bool fin(float f) { return std::isfinite(f); }

// Parses work.txt's text. False with `why` if it's bad or newer than this build knows.
bool parse_work(char* text, Work& w, const char*& why) {
    w            = Work{};
    w.scene      = scene_defaults();
    why          = nullptr;
    int version  = 0;
    int keys     = -1;
    bool have[kMaxKeys] = {};
    for (char* line = std::strtok(text, "\r\n"); line; line = std::strtok(nullptr, "\r\n")) {
        while (*line == ' ') ++line;
        if (!*line || *line == ';') continue;
        char* eq = std::strchr(line, '=');
        if (!eq) continue;
        *eq             = 0;
        const char* key = line;
        const char* val = eq + 1;
        if (!std::strcmp(key, "Version")) version = std::atoi(val);
        else if (!std::strcmp(key, "Tour")) w.progress.tour = std::atoi(val);
        else if (!std::strcmp(key, "TipsSeen")) w.progress.tips_seen = static_cast<uint32_t>(std::strtoul(val, nullptr, 0));
        else if (!std::strcmp(key, "TipsSeenHi"))
            w.progress.tips_seen_hi = static_cast<uint32_t>(std::strtoul(val, nullptr, 0));
        else if (!std::strcmp(key, "Opens")) w.progress.opens = std::atoi(val);
        else if (!std::strcmp(key, "CleanHints")) w.progress.clean_hints = std::atoi(val);
        else if (!std::strcmp(key, "FirstLaunchDone")) w.progress.first_launch_done = std::atoi(val) ? 1 : 0;
        else if (!std::strcmp(key, "Scene")) {
            SceneValues s{};
            if (std::sscanf(val, "%d,%d,%d,%d,%d,%d,%d", &s.look, &s.traffic, &s.time_min, &s.weather, &s.clock,
                            &s.speed, &s.leave) != 7)
                return why = "its scene line can't be read", false;
            const bool ok = s.look >= -1 && s.look <= 7 && s.traffic >= 0 && s.traffic <= 1 &&
                            (s.time_min == -1 || (s.time_min >= 0 && s.time_min <= 1425 && s.time_min % 15 == 0)) &&
                            s.weather >= 0 && s.weather < WX_COUNT && s.clock >= 0 && s.clock <= 1 && s.speed >= 0 &&
                            s.speed <= 4 && s.leave >= 0 && s.leave <= 1;
            if (!ok) return why = "its scene has a value out of range", false;
            s.speed = 0; // GAME SPEED always comes back as Frozen (SPEC 8)
            w.scene = s;
        } else if (!std::strcmp(key, "Keys")) {
            keys = std::atoi(val);
            if (keys < 0 || keys > kMaxKeys) return why = "it has more keys than a shot holds", false;
        } else if (!std::strncmp(key, "Key", 3)) {
            const int i = std::atoi(key + 3) - 1;
            if (i < 0 || i >= kMaxKeys) return why = "a key's number is out of range", false;
            Key q{};
            unsigned kind = 0;
            int motion    = 0;
            float focus = 0.0f, aperture = 0.0f;
            const int got = std::sscanf(val, "%f,%u,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%d,%f,%f", &q.t, &kind, &q.mm,
                                        &q.azimuth, &q.radius, &q.height, &q.frame_yaw, &q.frame_pitch, &q.ex, &q.ey,
                                        &q.ez, &q.yaw, &q.pitch, &q.roll, &motion, &focus, &aperture);
            if (got < 13 || got > 17) return why = "a key can't be read", false;
            if (got == 13) q.roll = 0.0f; // written before 1.0: level
            // Written before 0.2.4 (no 15th number), or a motion this build doesn't know: Smooth.
            q.motion   = got >= 15 && motion > 0 && motion < MOTION_COUNT ? static_cast<uint8_t>(motion) : MOTION_SMOOTH;
            // SPEC 26: a line without the 16th and 17th numbers is on the car and off; so is anything that isn't a
            // distance or an f-number.
            q.focus    = got >= 16 ? static_cast<float>(lens_focus(focus)) : 0.0f;
            q.aperture = got >= 17 ? static_cast<float>(lens_aperture(aperture)) : 0.0f;
            q.kind     = static_cast<uint8_t>(kind);
            w.shot.keys[i] = q;
            have[i]    = true;
        }
    }
    if (version != 1) return why = version > 1 ? "it was written by a newer Director Mode" : "it has no version", false;
    if (keys < 0) keys = 0;
    w.shot.count = static_cast<uint32_t>(keys);
    for (int i = 0; i < keys; ++i) {
        const Key& q = w.shot.keys[i];
        const bool ok = have[i] && q.kind <= KEY_FOLLOW && fin(q.t) && fin(q.mm) && fin(q.azimuth) && fin(q.radius) &&
                        fin(q.height) && fin(q.frame_yaw) && fin(q.frame_pitch) && fin(q.ex) && fin(q.ey) && fin(q.ez) &&
                        fin(q.yaw) && fin(q.pitch) && fin(q.roll) && q.roll >= -90.0f && q.roll <= 90.0f &&
                        q.mm >= kMinMm && q.mm <= kMaxMm &&
                        (q.kind != KEY_FOLLOW || (q.radius >= 1.0f && q.radius <= 3000.0f)) &&
                        (i == 0 ? q.t == 0.0f : q.t > w.shot.keys[i - 1].t);
        if (!ok) {
            w.shot = Shot{}; // a bad key empties the shot (logged), the rest is kept
            log_line("Director Mode's kept shot had a bad key (key %d), so the shot starts empty.", i + 1);
            break;
        }
    }
    if (w.progress.tour < 0 || w.progress.tour > 5) w.progress.tour = 0;
    if (w.progress.clean_hints < 0 || w.progress.clean_hints > 3) w.progress.clean_hints = 3;
    if (w.progress.opens < 0) w.progress.opens = 0;
    return true;
}

bool read_text(const wchar_t* path, char* out, std::size_t n, std::size_t& got) {
    got      = 0;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD r       = 0;
    const BOOL ok = ReadFile(h, out, static_cast<DWORD>(n - 1), &r, nullptr);
    CloseHandle(h);
    if (!ok) return false;
    got      = r;
    out[got] = 0;
    return true;
}

// ---- the writer thread -----------------------------------------------------------------------------------------------

void write_work_now(const char* text) {
    if (!write_file(g_work_tmp, text, std::strlen(text))) {
        log_line("Director Mode couldn't write its kept work (work.tmp), so the last change isn't kept yet.");
        return;
    }
    if (!MoveFileExW(g_work_tmp, g_work, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        log_line("Director Mode couldn't rename work.tmp over work.txt (error %lu), so the last change isn't kept yet.",
                 GetLastError());
}

void write_key_now(const KeyJob& j) {
    wchar_t s[32], k[32], v[64];
    MultiByteToWideChar(CP_UTF8, 0, j.section, -1, s, 32);
    MultiByteToWideChar(CP_UTF8, 0, j.key, -1, k, 32);
    MultiByteToWideChar(CP_UTF8, 0, j.value, -1, v, 64);
    if (!WritePrivateProfileStringW(s, k, v, g_ini))
        log_line("Director Mode couldn't write [%s] %s=%s to DirectorMode.ini (error %lu).", j.section, j.key, j.value,
                 GetLastError());
}

void file_job_now(FileJob& j) {
    if (j.move) {
        if (GetFileAttributesW(j.a) == INVALID_FILE_ATTRIBUTES) return; // nothing there: nothing to move
        if (!MoveFileExW(j.a, j.b, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            log_line("Director Mode couldn't rename one of its files (error %lu).", GetLastError());
        return;
    }
    wchar_t tmp[MAX_PATH + 8];
    std::swprintf(tmp, sizeof tmp / sizeof tmp[0], L"%ls.tmp", j.a);
    if (!j.text || !write_file(tmp, j.text, std::strlen(j.text)) ||
        !MoveFileExW(tmp, j.a, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        log_line("Director Mode couldn't write one of its files (error %lu), so that change isn't kept yet.",
                 GetLastError());
    std::free(j.text);
    j.text = nullptr;
}

DWORD WINAPI writer_main(LPVOID) {
    for (;;) {
        WaitForSingleObject(g_q_event, INFINITE);
        for (;;) {
            KeyJob jobs[64];
            static FileJob files[32];
            int n      = 0;
            int nf     = 0;
            char* text = nullptr;
            EnterCriticalSection(&g_q_cs);
            n = g_key_count;
            for (int i = 0; i < n; ++i) jobs[i] = g_keys[i];
            g_key_count = 0;
            nf          = g_file_count;
            for (int i = 0; i < nf; ++i) files[i] = g_files[i];
            g_file_count = 0;
            text        = g_work_text;
            g_work_text = nullptr;
            g_busy      = n || nf || text;
            LeaveCriticalSection(&g_q_cs);
            if (!n && !nf && !text) break;
            for (int i = 0; i < n; ++i) write_key_now(jobs[i]);
            for (int i = 0; i < nf; ++i) file_job_now(files[i]);
            if (text) {
                write_work_now(text);
                std::free(text);
            }
            EnterCriticalSection(&g_q_cs);
            g_busy = false;
            g_pending.store(g_key_count + g_file_count + (g_work_text ? 1 : 0));
            LeaveCriticalSection(&g_q_cs);
        }
    }
}

void queue_file(FileJob& j) { // takes j.text
    if (!g_writer) {
        file_job_now(j);
        return;
    }
    for (int tries = 0;; ++tries) {
        EnterCriticalSection(&g_q_cs);
        if (g_file_count < 32) {
            g_files[g_file_count++] = j;
            g_pending.fetch_add(1);
            LeaveCriticalSection(&g_q_cs);
            SetEvent(g_q_event);
            return;
        }
        LeaveCriticalSection(&g_q_cs);
        SetEvent(g_q_event);
        if (tries >= 200) { // 2 s behind: write it here rather than lose it
            file_job_now(j);
            return;
        }
        Sleep(10);
    }
}

void queue_init() {
    if (g_q_init) return;
    InitializeCriticalSection(&g_q_cs);
    g_q_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_q_init  = true;
    g_writer  = CreateThread(nullptr, 0, writer_main, nullptr, 0, nullptr);
    if (!g_writer) log_line("Director Mode's file writer couldn't start, so it writes its files on the spot instead.");
}

void queue_work(char* text) { // takes ownership
    if (!g_writer) {
        write_work_now(text);
        std::free(text);
        return;
    }
    EnterCriticalSection(&g_q_cs);
    std::free(g_work_text);
    g_work_text = text;
    g_pending.fetch_add(1);
    LeaveCriticalSection(&g_q_cs);
    SetEvent(g_q_event);
}

void join(wchar_t* out, const wchar_t* dir, const wchar_t* name) {
    std::swprintf(out, MAX_PATH, L"%ls\\%ls", dir, name);
}

} // namespace

// ---- public ----------------------------------------------------------------------------------------------------------

const Settings& settings() { return g_set; }
const wchar_t* store_dir() { return g_work_dir; }

void store_write_file(const wchar_t* path, const char* text) {
    if (!path || !text) return;
    FileJob j{};
    std::swprintf(j.a, MAX_PATH, L"%ls", path);
    const std::size_t n = std::strlen(text);
    j.text              = static_cast<char*>(std::malloc(n + 1));
    if (!j.text) return;
    std::memcpy(j.text, text, n + 1);
    queue_file(j);
}

void store_move_file(const wchar_t* from, const wchar_t* to) {
    if (!from || !to) return;
    FileJob j{};
    j.move = true;
    std::swprintf(j.a, MAX_PATH, L"%ls", from);
    std::swprintf(j.b, MAX_PATH, L"%ls", to);
    queue_file(j);
}

bool store_read_text(const wchar_t* path, char* out, std::size_t n, std::size_t& got) {
    return read_text(path, out, n, got);
}

int store_shot_lines(const Shot& s, const SceneValues& v, char* out, std::size_t n) { return shot_lines(s, v, out, n); }

bool store_parse_shot(char* text, Shot& s, SceneValues& v, const char*& why) {
    Work w{};
    if (!parse_work(text, w, why)) return false;
    s = w.shot;
    v = w.scene;
    return true;
}
std::atomic<int>& live_feel() { return g_live_feel; }
std::atomic<int>& live_tips() { return g_live_tips; }
std::atomic<int>& live_tools() { return g_live_tools; }
std::atomic<int>& live_look() { return g_live_look; }
Progress& progress() { return g_progress; }

bool store_load(const wchar_t* fh2mods_dir) {
    g_set = defaults();
    if (!fh2mods_dir || !fh2mods_dir[0]) return false;
    join(g_ini, fh2mods_dir, L"DirectorMode.ini");
    join(g_work_dir, fh2mods_dir, L"DirectorMode");
    join(g_work, g_work_dir, L"work.txt");
    join(g_work_tmp, g_work_dir, L"work.tmp");
    join(g_work_bad, g_work_dir, L"work.bad.txt");
    queue_init();

    // DirectorMode.ini (SPEC 12.1).
    if (!file_exists(g_ini)) {
        if (write_file(g_ini, kIniText, std::strlen(kIniText)))
            log_line("Director Mode wrote DirectorMode.ini with its defaults (every key has a comment saying what it "
                     "does).");
        else log_line("Director Mode couldn't write DirectorMode.ini, so it uses its defaults.");
    }
    static const char* const kFeel[]  = {"Smooth", "Normal", "Snappy"};
    static const char* const kStart[] = {"Recipes", "Shot"};
    static const char* const kResume[] = {"Instant", "Ease"};
    static const char* const kLeave[] = {"PutBack", "KeepScene"};
    Settings& s     = g_set;
    const char* D   = "DirectorMode";
    s.trace         = ini_int(D, "Trace", s.trace, 0, 1);
    s.feel          = ini_word(D, "CameraFeel", s.feel, kFeel, 3, "Smooth, Normal or Snappy");
    s.tips          = ini_int(D, "Tips", s.tips, 0, 1);
    s.invert_look   = ini_int(D, "InvertLook", s.invert_look, 0, 1);
    s.look_speed    = ini_num(D, "LookSpeed", s.look_speed, 0.25, 4.0);
    s.slot_count    = ini_int(D, "SlotCount", s.slot_count, 1, kMaxSlots);
    static const char* const kTools[] = {"Basic", "Advanced"};
    s.tools         = ini_word(D, "Tools", s.tools, kTools, 2, "Basic or Advanced");
    s.session_notes = ini_int(D, "SessionNotes", s.session_notes, 0, 1);
    s.start_tab     = ini_word(D, "StartIn", 0, kStart, 2, "Recipes or Shot") ? TAB_SHOT : TAB_RECIPES;
    s.resume_ease   = ini_word(D, "Resume", s.resume_ease, kResume, 2, "Ease or Instant");
    s.when_leave    = ini_word(D, "WhenYouLeave", s.when_leave, kLeave, 2, "PutBack or KeepScene");
    s.countdown_kmh = ini_num(D, "CountdownKmh", s.countdown_kmh, -1.0, 400.0);
    s.far_warning_m = ini_num(D, "FarWarningM", s.far_warning_m, 50.0, 5000.0);
    s.far_limit_m   = ini_num(D, "FarLimitM", s.far_limit_m, 100.0, 10000.0);
    if (s.far_limit_m < s.far_warning_m) {
        log_line("DirectorMode.ini: FarLimitM is less than FarWarningM, so Director Mode uses both defaults.");
        s.far_warning_m = 500;
        s.far_limit_m   = 3000;
    }
    s.mouse_look    = ini_int(D, "MouseLook", s.mouse_look, 0, 1);
    s.target_height = ini_num(D, "TargetHeight", s.target_height, -1.0, 5.0);
    const char* K   = "Keys";
    s.open_vk       = static_cast<uint32_t>(ini_int(K, "OpenKey", static_cast<int>(s.open_vk), 0, 255));
    s.open_mods     = static_cast<uint32_t>(ini_int(K, "OpenKeyMods", static_cast<int>(s.open_mods), 0, 7));
    s.open_pad      = static_cast<uint32_t>(ini_int(K, "OpenPad", static_cast<int>(s.open_pad), 0, 0xFFFF));
    s.back_vk       = static_cast<uint32_t>(ini_int(K, "PutBackKey", static_cast<int>(s.back_vk), 0, 255));
    s.back_mods     = static_cast<uint32_t>(ini_int(K, "PutBackKeyMods", static_cast<int>(s.back_mods), 0, 7));
    const char* O   = "Off switches";
    s.pad_read      = ini_int(O, "PadRead", 1, 0, 1);
    s.camera_fix    = ini_int(O, "CameraFix", 1, 0, 1);
    s.traffic       = ini_int(O, "Traffic", 1, 0, 1);
    s.weather       = ini_int(O, "Weather", 1, 0, 1);
    s.time_of_day   = ini_int(O, "TimeOfDay", 1, 0, 1);
    s.speed_rows    = ini_int(O, "SpeedRows", 1, 0, 1);
    s.name_tags     = ini_int(O, "NameTags", 1, 0, 1);
    s.racing_line   = ini_int(O, "RacingLine", 1, 0, 1);
    s.focus         = ini_int(O, "Focus", 1, 0, 1);
    s.car_detail    = ini_int(O, "CarDetail", 1, 0, 1);
    s.near_clip     = ini_int(O, "NearClip", 1, 0, 1);
    s.emergency_any_thread = ini_int("Advanced", "EmergencyAnyThread", 0, 0, 1);
    if (s.emergency_any_thread)
        log_line("DirectorMode.ini: EmergencyAnyThread=1, so other threads may write the game's memory if its frame "
                 "stops for 10 s. That path has never run in game; set it back to 0 for a test build.");
    // 0.3.0: the TAKES tab's switches (takes.cpp logs a line whenever one changes what happens).
    static const char* const kSkip[]   = {"Off", "Reload", "SetTime"};
    static const char* const kTakeCam[] = {"Tick", "Post"};
    const char* T   = "Takes";
    s.takes         = ini_int(T, "Takes", s.takes, 0, 1);
    s.take_pause    = ini_int(T, "TakePause", s.take_pause, 0, 1);
    s.take_skip     = ini_word(T, "TakeSkip", s.take_skip, kSkip, 3, "Reload, SetTime or Off");
    s.take_camera   = ini_word(T, "TakeCamera", s.take_camera, kTakeCam, 2, "Post or Tick");
    s.take_far_m    = ini_num(T, "TakeFarM", s.take_far_m, 10.0, 20000.0);
    s.take_wait     = ini_int(T, "TakeWait", s.take_wait, 0, 1);
    s.probe         = ini_int(T, "Probe", s.probe, 0, 1);
    g_live_feel.store(s.feel);
    g_live_tips.store(s.tips);
    g_live_tools.store(s.tools);
    g_live_look.store(s.invert_look);

    // The kept work (SPEC 12.2).
    CreateDirectoryW(g_work_dir, nullptr);
    Work w{};
    w.scene = scene_defaults();
    static char text[16384];
    std::size_t got = 0;
    if (read_text(g_work, text, sizeof text, got)) {
        const char* why = nullptr;
        Work parsed{};
        if (parse_work(text, parsed, why)) {
            w = parsed;
            log_line("Director Mode's kept work: a shot of %u keys, the scene and the tour's progress.", w.shot.count);
        } else {
            MoveFileExW(g_work, g_work_bad, MOVEFILE_REPLACE_EXISTING);
            log_line("Director Mode's kept work couldn't be used (%s), so it was renamed work.bad.txt and the work "
                     "starts afresh.",
                     why ? why : "?");
        }
    } else log_line("Director Mode has no kept work yet, so the shot starts empty.");
    g_progress = w.progress;
    shot_load(w.shot);
    scene_load(w.scene);
    return true;
}

void store_save_work() {
    if (!g_work[0]) return;
    Work w{};
    w.shot     = shot_get();
    w.scene    = scene_get();
    w.progress = g_progress;
    char* text = static_cast<char*>(std::malloc(8192));
    if (!text) return;
    work_text(w, text, 8192);
    queue_work(text);
}

void store_save_key(const char* section, const char* key, const char* value) {
    if (!g_ini[0] || !section || !key || !value) return;
    KeyJob j{};
    std::snprintf(j.section, sizeof j.section, "%s", section);
    std::snprintf(j.key, sizeof j.key, "%s", key);
    std::snprintf(j.value, sizeof j.value, "%s", value);
    if (!g_writer) {
        write_key_now(j);
        return;
    }
    EnterCriticalSection(&g_q_cs);
    if (g_key_count < 64) g_keys[g_key_count++] = j;
    else log_line("Director Mode's file writer is behind, so [%s] %s isn't saved this time.", section, key);
    g_pending.fetch_add(1);
    LeaveCriticalSection(&g_q_cs);
    SetEvent(g_q_event);
}

void store_flush() {
    if (!g_writer) return;
    for (int i = 0; i < 500; ++i) { // at most 5 s
        EnterCriticalSection(&g_q_cs);
        const bool idle = !g_busy && !g_key_count && !g_file_count && !g_work_text;
        LeaveCriticalSection(&g_q_cs);
        if (idle) return;
        Sleep(10);
    }
}

} // namespace dm

#if DIRECTOR_TEST_EXPORTS
// The exe harness only (SPEC 15 (d)), never in a drop: 0 writes the kept work now and waits for it (1 if work.txt is
// there); 1 reads work.txt back and compares it with what's kept now (1 if they're the same).
extern "C" __declspec(dllexport) int director_test_work(int op) {
    using namespace dm;
    if (op == 0) {
        store_save_work();
        store_flush();
        return file_exists(g_work) ? 1 : 0;
    }
    static char text[16384];
    std::size_t got = 0;
    if (!read_text(g_work, text, sizeof text, got)) return 0;
    Work w{};
    const char* why = nullptr;
    if (!parse_work(text, w, why)) return 0;
    const Shot& s = shot_get();
    if (w.shot.count != s.count) return 0;
    for (uint32_t i = 0; i < s.count; ++i)
        if (std::fabs(w.shot.keys[i].t - s.keys[i].t) > 1e-3f || std::fabs(w.shot.keys[i].mm - s.keys[i].mm) > 1e-3f)
            return 0;
    return w.progress.tour == g_progress.tour && w.progress.tips_seen == g_progress.tips_seen &&
                   w.progress.first_launch_done == g_progress.first_launch_done
               ? 1
               : 0;
}
#endif
