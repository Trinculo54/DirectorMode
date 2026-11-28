// Director Mode: TAKES, the recorder, playing a drive back, the TAKES tab and the kept takes (0.3.0; SPEC 27), and the
// probe's keys (Probe=1 in DirectorMode.ini). Owner: takes. RELEASE-PLAN.txt phases 1e, 2 and 3; the design is
// FEASIBILITY.txt sections 1-3 and takesprobe\PHASE3-BRIEF.txt. The game side is ops.cpp's hooks\takes.inc, the files
// takefile.cpp, the cameras takecam.cpp.
//
// The recorder (always on with Takes=1, while Director Mode is closed): every 0.2 s of game time in plain free roam it
// samples the player's car with the game's own packet builder and keeps the raw state beside it, in a ring of 60 s. A
// drive starts when the car moves; standing still (under 1 m/s) for 3 s of game time ends its samples, and the car
// moving off again starts the next. A rewind, a jump of the game clock, another world, a replay, leaving plain free
// roam or Director Mode opening ends the drive. The last two finished drives are kept in memory: LAST DRIVE and DRIVE
// BEFORE. Nothing is written to disk while driving.
//
// A take: the drive's packets (the builder's, or re-encoded with this moment's bounds) go into dm_take.fcx and the
// cinematic take.xml, written through set_file by a writer thread (the names were claimed in fh2mod_init: names made
// later aren't seen by the game, CamProbe Session 6). The game's file check must see both before Load. Director Mode
// stays open: the world runs at speed 1.0 for the take (the ledger relaxed: set_take_relax), the camera override on
// top, and the world is frozen again when the take ends or is stopped, the car still moving if it was (no 'false' key:
// CamProbe's version E). The take's car is a ghost to traffic (version D).
//
// The tab (takes_frame): a list of the two drives and up to eight kept takes, a camera for the playback (takecam.cpp),
// Y plays, A keeps a drive as a take (a text file of its own, takefile.cpp's take_text, through the store's writer
// thread), X held deletes a kept one (its file moved to take-NN.bak.txt; undo brings it back). While one plays: A
// pauses, left and right skip 5 s, up and down change the camera, Y or B stops. Nothing of this has run in the game
// yet, so each guess has its switch in DirectorMode.ini's [Takes] (TakePause, TakeSkip, TakeCamera, TakeFarM), and a
// line in the log whenever a switch changes what happens.
//
// The probe's keys, with Probe=1, while Director Mode is open (Ctrl, and Ctrl+Shift for the variant):
//   Ctrl+F5   play the last drive (UseLOD0 true)        Ctrl+Shift+F5   the same with UseLOD0 false (PR12)
//   Ctrl+F6   during a take: speed 0 for 3 s (PR3)      Ctrl+Shift+F6   during a take: quarter speed for 5 s (PR3)
//   Ctrl+F7   during a take: skip 5 s by SetTime (PR4)  Ctrl+Shift+F7   skip 5 s by reloading from 5 s on (PR4)
//   Ctrl+F10  the take's camera: tick, PostUpdate, the game's own (PR5)
//   Ctrl+F11  keep the last drive as the far take       Ctrl+Shift+F11  play the far take, then put the car back (PR6)
// Threads: takes_init on fh2mod_init's; everything else on the game thread; the writer thread only calls set_file.
#include "director.hpp"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

namespace dm {
namespace {

constexpr int kRing          = kTakeMaxSamples; // 60 s at 5 a second
constexpr double kStep       = 0.2;   // the game's own rate for car poses (0x140224CB0, 0.2f)
constexpr double kRestS      = 3.0;   // a drive starts when the car moves after this long at rest
constexpr float kRestMps     = 1.0f;
constexpr double kClockJump  = 0.25;  // the game clock moving further than this in one tick ends the drive
constexpr int kMinSamples    = 10;    // a drive is playable from 2 s
constexpr double kLoadTimeout = 10.0; // seconds from Load to ready
constexpr double kPlayExtra  = 10.0;  // seconds a take may stand still, or run past its length, before it's stopped
constexpr double kSkipS      = 5.0;   // left and right while a take plays
// 0.3.9: the car brought first. On 12 November every take started 1 km or more from the car had the car 0.4 m above
// its line through its first second (and 1.9 m above it on a descent at speed), and the same take started again once
// the car had stood at its start for a while had it on the road at once (0.05 m). So a take is loaded twice: the
// first load only brings the car to its start, the picture held where it was, and the take starts once the car stands
// on the road. 0.3.10: every take (TakeWait), not only far ones: on 21 November takes played again from their own
// start, 2 s after the car had been brought there, still had it 0.48 m up at 1 s. Where the road is ready the wait is
// over in a third of a second.
constexpr double kWaitDownM = 0.15; // "on the road": within this of the line's height (0.05 to 0.07 m seen) ...
constexpr double kWaitNearM = 3.0;  // ... this near the line (the game has placed it) ...
constexpr double kWaitDownS = 0.25; // ... for this long
constexpr double kWaitMaxS  = 5.0;  // the take starts anyway after this (was 3 s; a car brought 10 km was up 3 s after)
constexpr double kMilestoneS = 10.0;  // "You just drove": after a drive this long

const char kFcxMedia[] = "Cinematics/CarRecordings/dm_take.fcx";
const char kFcxName[]  = "dm_take.fcx";
const char kFcxGame[]  = "game:\\media\\Cinematics\\CarRecordings\\dm_take.fcx";
const char kXmlMedia[] = "Cinematics/Global/DirectorMode/take.xml";
const char kXmlFile[]  = "DirectorMode\\take.xml"; // the test scene's FileName, relative to Cinematics\Global
const char kXmlGame[]  = "GAME:\\Media\\Cinematics\\Global\\DirectorMode\\take.xml";
const char kXmlReq[]   = "GAME:\\Media\\Cinematics\\Global\\DirectorMode\\take.req";

const FH2ModApi* g_api;
FH2Mod* g_mod;
bool g_claimed; // both files were set_file'd in fh2mod_init

int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// ---- the recorder ------------------------------------------------------------------------------------------------------

struct Drive {
    RecSample s[kRing];
    int head, n;      // a ring: s[(head + i) % kRing] is the i-th oldest
    int number;       // the drives recorded this launch
    void* gm;         // the world it was recorded in
    void* car;
    double ticks;     // game ticks while it was recorded, and the game seconds they took (its tick rate, PR12)
    double secs;
    int from_game;    // samples the game's builder made
    uint32_t track;   // the map it was driven on: 542 the mainland, 549 Storm Island (0 not known)
    int kept_serial;  // the kept take made from it (0 none): A twice doesn't keep it twice
    const RecSample& at(int i) const { return s[(head + i) % kRing]; }
    void push(const RecSample& x) {
        if (n < kRing) s[(head + n++) % kRing] = x;
        else {
            s[head] = x;
            head    = (head + 1) % kRing;
        }
    }
    double length() const { return n ? at(n - 1).t - at(0).t : 0; }
};
// The drive now, the last two finished (LAST DRIVE, DRIVE BEFORE), the probe's far take, the take playing.
Drive g_cur, g_done[2], g_far, g_play;

struct Recorder {
    bool on;            // its checks passed
    bool said_off;
    double last_clock;  // the last tick's game clock (0: none yet)
    void* gm;
    void* car;
    void* dyn;
    double rest;        // game seconds at rest so far
    double next_t;      // the next sample's game time
    int drives;
    // PR11: once a minute
    uint64_t minute_ms;
    uint32_t samples, built, faults;
    double cost_sum_us, cost_max_us;
    uint32_t cost_n;
    const char* last_cut;
};
Recorder g_rec;

// A drive's samples without the standing still at its end (the 3 s that ended it): up to 0.4 s after its last moving
// sample.
int trimmed(const Drive& d) {
    int last = -1;
    for (int i = 0; i < d.n; ++i) {
        const RecSample& s = d.at(i);
        if (s.vel[0] * s.vel[0] + s.vel[1] * s.vel[1] + s.vel[2] * s.vel[2] >= kRestMps * kRestMps) last = i;
    }
    return last >= 0 && last + 3 < d.n ? last + 3 : d.n;
}

// The drive now ends. With 2 s or more of driving in it (not counting the standing still at its end) it becomes LAST
// DRIVE, and the one that was becomes DRIVE BEFORE.
void drive_cut(const char* why) {
    g_rec.rest   = 0;
    g_rec.next_t = 0;
    if (!g_cur.n) return;
    if (trimmed(g_cur) >= kMinSamples) {
        if (settings().trace)
            log_own("The recorder: drive %d ended (%s): %.1f s, %d samples.", g_cur.number, why, g_cur.length(), g_cur.n);
        g_done[1] = g_done[0];
        g_done[0] = g_cur;
    } else if (settings().trace)
        log_own("The recorder: a %.1f s start of a drive is dropped (%s).", g_cur.length(), why);
    g_cur.n = g_cur.head = 0;
    g_rec.last_cut       = why;
}

// `dm_open`: Director Mode is opening, open, away or leaving. A drive ends there, so LAST DRIVE is what was driven up
// to the moment it opened and never runs on after leaving; nothing is sampled until it has closed.
void recorder_tick(bool take_busy, bool dm_open) {
    RecTick rt{};
    if (!ops_rec_tick(rt)) {
        if (g_cur.n) drive_cut("the car can't be read (a menu, loading or another car)");
        g_rec.last_clock = 0;
        return;
    }
    if (g_cur.n && (rt.gm != g_rec.gm || rt.car != g_rec.car || rt.dyn != g_rec.dyn))
        drive_cut("another world or another car");
    g_rec.gm  = rt.gm;
    g_rec.car = rt.car;
    g_rec.dyn = rt.dyn;
    double dc = 0;
    if (g_rec.last_clock > 0) {
        dc = rt.clock - g_rec.last_clock;
        if (dc < -0.001) drive_cut("the game clock went back (a rewind)");
        else if (dc > kClockJump) drive_cut("the game clock jumped");
    }
    g_rec.last_clock = rt.clock;
    if (dm_open) {
        drive_cut("Director Mode opened");
        return;
    }
    if (rt.paused || dc <= 0) return; // the clock holds while paused
    if (dc > kClockJump) return;
    if (rt.replay) {
        drive_cut("a replay or rewind plays");
        return;
    }
    if (take_busy) {
        drive_cut("a take plays");
        return;
    }
    if (g_cur.n) {
        g_cur.ticks += 1;
        g_cur.secs += dc;
    }
    if (rt.speed_mps < kRestMps) g_rec.rest += dc;
    else {
        if (g_rec.rest >= kRestS && g_cur.n) drive_cut("the car moved off after standing still");
        g_rec.rest = 0;
    }
    if (rt.clock + 1e-6 < g_rec.next_t) return;
    g_rec.next_t = (g_rec.next_t <= 0 || rt.clock - g_rec.next_t > 1.0) ? rt.clock + kStep : g_rec.next_t + kStep;
    if (!g_cur.n && rt.speed_mps < kRestMps) return; // a drive starts when the car moves
    if (g_rec.rest >= kRestS) return;                // ... and has ended once it has stood still for 3 s
    // Plain free roam at each sample (the gate's per-tick subset): an event or a menu world ends the drive.
    World w{};
    if (!game_ops()->read_world(w) || w.gate != REFUSE_NONE) {
        drive_cut("not plain free roam");
        return;
    }
    RecSample s{};
    const char* why = nullptr;
    if (!ops_rec_sample(s, &why)) {
        ++g_rec.faults;
        drive_cut(why ? why : "the car couldn't be sampled");
        return;
    }
    if (!g_cur.n) {
        g_cur.number = ++g_rec.drives;
        g_cur.gm     = rt.gm;
        g_cur.car    = rt.car;
        g_cur.ticks = g_cur.secs = 0;
        g_cur.from_game          = 0;
        g_cur.track              = w.track;
        g_cur.kept_serial        = 0;
        if (settings().trace) log_own("The recorder: drive %d starts.", g_cur.number);
    }
    g_cur.push(s);
    ++g_rec.samples;
    if (s.game_ok) {
        ++g_rec.built;
        ++g_cur.from_game;
    }
}

double trimmed_length(const Drive& d) {
    const int n = trimmed(d);
    return n > 1 ? d.at(n - 1).t - d.at(0).t : 0;
}

// The probe's drive to play: the one now if it's long enough, else the last finished one.
const Drive* last_drive() {
    if (g_cur.n >= kMinSamples) return &g_cur;
    if (g_done[0].n >= kMinSamples) return &g_done[0];
    return nullptr;
}

// ---- the writer thread (set_file) ------------------------------------------------------------------------------------

struct Job {
    std::atomic<int> state{0}; // 0 idle, 1 queued (the thread owns the strings), 2 done
    std::string fcx, xml;
    bool write_fcx;
    int fcx_ok, xml_ok;
    uint64_t ms;               // how long the two set_file calls took
};
Job g_job;
HANDLE g_job_event;

DWORD WINAPI writer(LPVOID) {
    for (;;) {
        WaitForSingleObject(g_job_event, INFINITE);
        if (g_job.state.load(std::memory_order_acquire) != 1) continue;
        const uint64_t t0 = now_ms();
        g_job.fcx_ok = g_job.write_fcx ? g_api->set_file(g_mod, kFcxMedia, g_job.fcx.data(), g_job.fcx.size()) : 1;
        g_job.xml_ok = g_api->set_file(g_mod, kXmlMedia, g_job.xml.data(), g_job.xml.size());
        g_job.ms     = now_ms() - t0;
        g_job.state.store(2, std::memory_order_release);
    }
}

bool queue_job() {
    if (!g_job_event) {
        g_job_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!g_job_event) return false;
        HANDLE t = CreateThread(nullptr, 0, writer, nullptr, 0, nullptr);
        if (!t) return false;
        CloseHandle(t);
    }
    g_job.state.store(1, std::memory_order_release);
    SetEvent(g_job_event);
    return true;
}

// ---- a take ----------------------------------------------------------------------------------------------------------

enum TakeState { TS_IDLE, TS_WRITING, TS_LOADING, TS_PLAYING };
enum TakeKind { TK_DRIVE, TK_FAR, TK_BACK };
const char* const kKindName[] = {"the last drive", "the far take", "the put-back"};
const char* const kCamName[]  = {"Director Mode's camera posed in the tick", "the same posed again in PostUpdate",
                                 "the game's own camera"};

struct Speed { // a probe's speed change in the middle of a take (PR3), and the tab's carry-on after a pause
    bool on;
    float v;
    uint64_t until_ms;
    double cin0, wall0; // where the cinematic was, and when
    float car0;         // the car's speed then
    bool after_said;
};

struct TakeRun {
    std::atomic<int> state{TS_IDLE};
    int kind, number;
    bool lod0;
    double start;          // where on the drive this load of the take begins: take time = start + the cinematic's time
    double length;         // its last sample's time (plus the unique tag)
    double expect;         // the duration the game should read back
    uint64_t t_write, t_load, t_play;
    double load_wall;
    float home[3];         // where the car was before a far take (PR6's put-back)
    bool home_ok, back_due;
    uint64_t back_ms;
    bool reload;           // a skip by reloading: the take goes on from `start`
    // the second's line and the summary
    uint64_t next_line_ms, line_n;
    double furthest_m;
    double ticks0, ticks_sum, secs_sum; // DM ticks while it plays
    uint64_t sec_ticks0, sec_ms0;
    int32_t gate_last, render_last;
    uint32_t hud_last;
    bool gate_said;
    Speed sp;
    bool seek_due;
    uint64_t seek_ms;
    double seek_to;
    int cam;
    // 0.3.0
    bool from_tab;         // the TAKES tab started it: its refusals and its end go to the tip card
    char name[24];         // "the last drive", "take 3": for the log
    float last_pt;         // the cinematic's time the last tick, and how long it has stood still since (not paused)
    double stall_s;
    uint64_t pause_ms;     // the tab's pauses, so "after N s" is the time it played
    double cost_sum_us;    // Director Mode's own tick while it played (PR12)
    uint32_t cost_n;
    bool wait;             // 0.3.9: this load only brings the take's car to its start (kWaitDownM)
    double wait_s, wait_top; // how long the car has stood on the road, and the most it was above its line
};
TakeRun g_t;
int g_takes;         // takes played this launch
bool g_freeze_due;  // a take ended while away in the pause menu: freeze once Director Mode is open again
bool g_refuse_tip;  // take_refuse posts the tab's "couldn't play" card instead of the probe's bare ERROR sound

// The tab's own state.
struct TabState {
    int sel;             // the selected row
    int style;           // the camera: a TakeStyle
    TakeCamState cs;
    bool paused;         // A stopped the world in the middle of the take
    double tt;           // seconds into the take, as the last tick saw the cinematic
    double shown_tt;     // ... and where the camera was last put (YOUR SHOT's Cut keys)
    bool cut;            // the next pose is a jump: a new take, a skip, another camera, the car placed
    bool have_car;
    V3 car;              // the car's position the last playing tick
    CarPose hold_car;    // 0.3.9: the car as Y found it: the camera stays with it while the take's car is brought
    bool said_pause_off, said_skip_off; // each switch's line once a take
    TakeRow now;         // the take playing
};
TabState g_tab;
CarPose g_car;          // the car as the last frame or tick saw it (takes_stop has no frame)
bool g_said_drove;      // TIP_JUST_DROVE, once a launch

// PR12: Director Mode's own tick and the game's tick rate over each minute of takes playing (Trace=1).
struct Minute {
    double play_s, sum_us, max_us;
    uint32_t n;
};
Minute g_min;

// Where the recorded car was at take time `tt` (seconds from the take's first sample), linear between samples.
bool recorded_at(const Drive& d, double tt, float out[3], float* kmh) {
    if (d.n < 2) return false;
    const double t0 = d.at(0).t;
    int i           = 0;
    while (i + 1 < d.n && d.at(i + 1).t - t0 < tt) ++i;
    if (i + 1 >= d.n) i = d.n - 2;
    const RecSample &a = d.at(i), &b = d.at(i + 1);
    const double span  = b.t - a.t;
    double u           = span > 1e-6 ? (tt - (a.t - t0)) / span : 0;
    if (u < 0) u = 0;
    if (u > 1) u = 1;
    for (int k = 0; k < 3; ++k) out[k] = static_cast<float>(a.pos[k] + (b.pos[k] - a.pos[k]) * u);
    if (kmh) {
        float dx = b.pos[0] - a.pos[0], dy = b.pos[1] - a.pos[1], dz = b.pos[2] - a.pos[2];
        *kmh     = span > 1e-6 ? static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz) / span * 3.6) : 0.0f;
    }
    return true;
}
double dist3(const float* a, const float* b) {
    const double x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return std::sqrt(x * x + y * y + z * z);
}

// The take's files from `g_play`, for this world's bounds, played from `start` seconds into the drive (0, or a skip's
// place: it comes back as the time of the sample the files begin at). False with `why` when it can't be made.
bool build_files(double& start, bool lod0, char* why, std::size_t n) {
    RecTick rt{};
    RecBounds b{};
    if (!ops_rec_tick(rt) || !ops_rec_bounds(rt.pw, b) || !rec_bounds_known(b)) {
        std::snprintf(why, n, "the world's bounds aren't known yet, so the take can't be encoded safely");
        return false;
    }
    const Drive& d = g_play;
    static float t[kRing];
    static uint8_t pk[kRing][21];
    int reenc = 0;
    for (int i = 0; i < d.n; ++i) {
        const RecSample& s = d.at(i);
        t[i]               = static_cast<float>(s.t - d.at(0).t);
        if (s.game_ok && rec_bounds_same(s.b, b)) std::memcpy(pk[i], s.game, 21);
        else {
            take_encode(s, b, pk[i]);
            ++reenc;
        }
    }
    if (reenc && settings().trace)
        log_own("TAKES: %d of %d packets encoded by Director Mode (the game's builder hadn't made them, or the bounds "
                "changed since).",
                reenc, d.n);
    int si = 0;
    while (si + 1 < d.n && t[si + 1] <= start) ++si;
    if (si > d.n - 2) si = d.n - 2; // a recording has two samples at least
    // A take played from part-way (a skip by reloading) is a recording of its own that begins at that sample, with
    // StartTime 0, so the game starts it exactly as it starts a whole take. In the game (10 Nov: the whole recording
    // with a later StartTime) the car was placed and then left standing for at least 0.9 s, 38 m behind its line; a
    // whole take has it on its line within half a second.
    start = t[si];
    for (int i = si; i < d.n; ++i) t[i] -= static_cast<float>(start);
    take_fcx(g_job.fcx, t + si, pk + si, d.n - si, true);
    char note[160];
    std::snprintf(note, sizeof note, "take %d, %s, played from %.2f s (a local file, rewritten before each take)",
                  g_t.number, g_t.name, start);
    TakeXml x{};
    x.recording = kFcxName;
    x.start     = 0;
    x.length    = t[d.n - 1] + 0.001 * (g_t.number % 50); // unique per take: the log shows the game read this file
    x.pos       = d.at(si).pos;
    x.lod0      = lod0;
    x.note      = note;
    take_xml(g_job.xml, x);
    g_t.length = x.length;
    g_t.expect = take_xml_duration(x);
    g_job.write_fcx = true;
    return true;
}

void take_line(const char* fmt, ...) DM_PRINTF(1, 2);
void take_line(const char* fmt, ...) {
    char buf[900];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    log_line("TAKES: %s", buf);
}

bool take_refuse(const char* fmt, ...) DM_PRINTF(1, 2);
bool take_refuse(const char* fmt, ...) {
    char buf[600];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    log_line("TAKES: no take: %s.", buf);
    if (g_refuse_tip) tip_post(TIP_TAKE_REFUSED, TR_FAILED); // the card brings the ERROR sound with it
    else hud_sound(FH2_SOUND_ERROR);
    return false;
}

// The tab's refusals: the card (with the ERROR sound) and a plain line in the log.
bool tab_refuse(int tr, int b, const char* fmt, ...) DM_PRINTF(3, 4);
bool tab_refuse(int tr, int b, const char* fmt, ...) {
    char buf[600];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    log_line("TAKES: refused: %s.", buf);
    tip_post(TIP_TAKE_REFUSED, tr, b);
    return false;
}

// How a take starts: a new one (its checks, `src` copied into g_play), a skip by reloading the one playing (its files
// are written again from the skip's place on), or the put-back (g_play already holds its still take).
enum TakeStart { TSTART_NEW, TSTART_RELOAD, TSTART_BACK };

// `tab_name`: the TAKES tab starts it ("the last drive", "take 3"); null for the probe's keys, which also want the car
// at rest (the tab plays from wherever the last take left the car, still moving in the frozen world or not).
bool take_start(const Drive& src, int kind, bool lod0, double start, int how, const CarPose& car,
                const char* tab_name = nullptr) {
    const bool reload = how == TSTART_RELOAD;
    if (how == TSTART_NEW) {
        if (mode() != MODE_OPEN) return take_refuse("Director Mode isn't open");
        if (g_t.state.load() != TS_IDLE) return take_refuse("a take is already on its way");
        if (!g_claimed) return take_refuse("the take's files weren't claimed at start-up (the log's first lines say why)");
        if (ops_cin_busy()) return take_refuse("the test scene still has a take loaded");
        if (!tab_name && car.speed_mps > kRestMps && kind != TK_BACK)
            return take_refuse("the car is moving (%.0f km/h); a take starts from a car at rest", car.speed_mps * 3.6);
        if (src.n < 2) return take_refuse("there's no drive to play");
        g_play       = src;
        g_play.n     = trimmed(g_play);
        g_play.from_game = 0;
        for (int i = 0; i < g_play.n; ++i) g_play.from_game += g_play.at(i).game_ok ? 1 : 0;
        g_t.kind     = kind;
        g_t.number   = ++g_takes;
        g_t.lod0     = lod0;
        g_t.home_ok  = false;
        g_t.back_due = false;
        g_t.from_tab = tab_name != nullptr;
        g_t.wait     = false; // tab_play sets it (TakeWait)
        g_t.pause_ms = 0;
        g_t.cost_sum_us = 0;
        g_t.cost_n      = 0;
        std::snprintf(g_t.name, sizeof g_t.name, "%s", tab_name ? tab_name : kKindName[kind]);
        if (kind == TK_FAR && car.valid) {
            g_t.home[0] = static_cast<float>(car.pos.x);
            g_t.home[1] = static_cast<float>(car.pos.y);
            g_t.home[2] = static_cast<float>(car.pos.z);
            g_t.home_ok = true;
        }
    }
    // The writer thread owns the job's strings while it writes: a take whose start was called off may still be there.
    if (g_job.state.load(std::memory_order_acquire) == 1) return take_refuse("the last take's files are still being written");
    g_job.state.store(0, std::memory_order_release); // a finished job nobody collected
    char why[200];
    if (!build_files(start, lod0, why, sizeof why)) return take_refuse("%s", why);
    g_t.start   = start;
    g_t.reload  = reload;
    g_t.t_write = now_ms();
    if (!queue_job()) return take_refuse("its writer thread couldn't start");
    g_t.state.store(TS_WRITING);
    if (how == TSTART_NEW) {
        float d0[3] = {static_cast<float>(car.pos.x), static_cast<float>(car.pos.y), static_cast<float>(car.pos.z)};
        take_line("take %d: %s, %d samples, %.1f s recorded in drive %d (%.0f game ticks a second while it was driven, "
                  "%d of its packets the game's own); the car is %.0f m from where it starts; UseLOD0 %s; camera: %s.",
                  g_t.number, g_t.name, g_play.n, g_play.length(), g_play.number,
                  g_play.secs > 0 ? g_play.ticks / g_play.secs : 0.0, g_play.from_game, dist3(d0, g_play.at(0).pos),
                  lod0 ? "true" : "false", kCamName[g_t.cam]);
    }
    return true;
}

// The take has ended (or couldn't start): the cinematic goes, the world freezes again. `tr`: a take of the tab's that
// stopped because something failed says so on the card (a TakeRefusal).
void take_end(const char* how, const CarPose& car, int tr = -1) {
    const int st = g_t.state.load();
    char note[300] = "";
    ops_cin_end(note, sizeof note);
    if (g_t.sp.on) g_t.sp.on = false;
    const bool open = mode() == MODE_OPEN;
    bool frozen     = false;
    if (open && take_relaxed()) frozen = take_speed(0.0f);
    // Away in the pause menu, the ledger takes the world frozen again when the game carries on (0.3.8: restore.cpp's
    // pause_hand_back; before, at the take's 1.0), and takes_tick says so once Director Mode is open again.
    else if (take_relaxed() && mode() == MODE_AWAY) g_freeze_due = true;
    set_take_relax(false);
    ops_take_camera(TCAM_TICK);
    g_t.state.store(TS_IDLE);
    g_t.wait     = false;
    g_t.seek_due = false; // the line due a second after a skip is this take's alone: it mustn't fire in the next one
    const bool played = st == TS_PLAYING || g_t.reload; // a skip by reloading is in the middle of a take
    if (st == TS_PLAYING) {
        float end[3]   = {};
        float here[3]  = {static_cast<float>(car.pos.x), static_cast<float>(car.pos.y), static_cast<float>(car.pos.z)};
        const bool rec = recorded_at(g_play, g_play.length(), end, nullptr);
        const double played_s = (now_ms() - g_t.t_play - g_t.pause_ms) / 1000.0;
        uint8_t fl[4]       = {};
        const bool flags    = ops_car_flags(fl);
        PostStats ps{};
        ops_post_stats(ps, true);
        char post[120] = "";
        if (ps.frames)
            std::snprintf(post, sizeof post, "; PostUpdate re-posed %u frames, its eye %.2f m from the tick's on average "
                          "(%.2f m at most)",
                          ps.frames, ps.sum_m / ps.frames, ps.max_m);
        take_line("take %d ended (%s) after %.1f s: the car handed back at %.0f km/h, %.2f m from the recorded end, at "
                  "most %.2f m from the recorded line on the way; Director Mode ran %.0f ticks a second while it played "
                  "(the drive was recorded at %.0f), its own tick %.3f ms on average; %s; the world %s; car flags now "
                  "%u %u %u %u%s%s.",
                  g_t.number, how, played_s, car.speed_mps * 3.6, rec ? dist3(here, end) : -1.0, g_t.furthest_m,
                  g_t.secs_sum > 0 ? g_t.ticks_sum / g_t.secs_sum : 0.0,
                  g_play.secs > 0 ? g_play.ticks / g_play.secs : 0.0,
                  g_t.cost_n ? g_t.cost_sum_us / g_t.cost_n / 1000.0 : 0.0, note[0] ? note : "nothing to unload",
                  frozen ? "is frozen again" : open ? "couldn't be frozen again" : "is Director Mode's no longer",
                  fl[0], fl[1], fl[2], fl[3], flags ? "" : " (couldn't be read)", post);
        if (g_t.kind == TK_FAR && g_t.home_ok && open) {
            g_t.back_due = true;
            g_t.back_ms  = now_ms() + 1000;
            take_line("the put-back plays in 1 s: a still take at where the car was (%.1f, %.1f, %.1f), %.0f m away.",
                      g_t.home[0], g_t.home[1], g_t.home[2], dist3(here, g_t.home));
        }
        if (g_t.kind == TK_BACK && g_t.home_ok)
            take_line("the put-back: the car is %.2f m from where it was before the far take.", dist3(here, g_t.home));
    } else take_line("take %d didn't play (%s)%s%s.", g_t.number, how, note[0] ? "; " : "", note);
    g_t.reload = false;
    if (!g_t.from_tab) return;
    g_t.from_tab = false;
    g_tab.paused = false;
    if (tr >= 0) tip_post(TIP_TAKE_REFUSED, tr); // it failed: the card says so, with the ERROR sound
    else if (played && open) tip_post(TIP_TAKE_ENDED); // the first time: "Your car is where the take ended."
    if (played) notes_event("The take stopped (%s); the car was at %.0f km/h.", how, car.speed_mps * 3.6);
}

// The put-back (PR6): a two-sample still take at `home`, its rows from the car now.
void play_back(const CarPose& car) {
    static Drive d;
    d               = Drive{};
    RecSample s{};
    const char* why = nullptr;
    if (!ops_rec_sample(s, &why)) {
        take_line("the put-back can't play: %s.", why ? why : "the car couldn't be read");
        return;
    }
    s.game_ok = false; // its position is home's, not the car's: always encoded here
    for (int k = 0; k < 3; ++k) s.pos[k] = g_t.home[k];
    s.vel[0] = s.vel[1] = s.vel[2] = 0;
    for (float& v : s.in) v = 0;
    s.engine = 0;
    d.push(s);
    s.t += kStep;
    d.push(s);
    d.number = 0;
    g_t.kind = TK_BACK;
    g_t.number = ++g_takes;
    g_play     = d;
    g_t.home_ok = true;
    g_t.from_tab = false;
    std::snprintf(g_t.name, sizeof g_t.name, "%s", kKindName[TK_BACK]);
    if (take_start(g_play, TK_BACK, g_t.lod0, 0, TSTART_BACK, car))
        take_line("take %d: the put-back, a still take at (%.1f, %.1f, %.1f).", g_t.number, g_t.home[0], g_t.home[1],
                  g_t.home[2]);
}

// ---- the take's state machine (game thread) -------------------------------------------------------------------------

void take_tick(const Frame& f, int m) {
    const int st = g_t.state.load();
    if (st == TS_IDLE) {
        if (g_t.back_due && f.now_ms >= g_t.back_ms) {
            g_t.back_due = false;
            if (m == MODE_OPEN) play_back(f.car);
        }
        return;
    }
    if (m != MODE_OPEN) {
        take_end(m == MODE_AWAY ? "the game paused" : "Director Mode closed", f.car);
        return;
    }
    if (st == TS_WRITING) {
        if (g_job.state.load(std::memory_order_acquire) != 2) return;
        g_job.state.store(0);
        if (!g_job.fcx_ok || !g_job.xml_ok) {
            take_end("the platform didn't write the take's files (its log says why)", f.car, TR_FILES);
            return;
        }
        const int a = ops_game_sees(kFcxGame), b = ops_game_sees(kXmlGame), r = ops_game_sees(kXmlReq);
        take_line("take %d's files written in %llu ms; the game sees %s: %s, %s: %s (PR1).", g_t.number,
                  static_cast<unsigned long long>(g_job.ms), kFcxGame, a > 0 ? "yes" : a == 0 ? "no" : "couldn't ask",
                  kXmlGame, b > 0 ? "yes" : b == 0 ? "no" : "couldn't ask");
        if (a <= 0 || b <= 0) {
            take_end("the game doesn't see the take's files, and playing a file it can't open would crash it", f.car,
                     TR_FILES);
            return;
        }
        if (r != 0) {
            take_end("there's a take.req next to take.xml (or it couldn't be checked); loading one can clear the "
                     "rewind buffer",
                     f.car, TR_FAILED);
            return;
        }
        char why[200];
        if (!ops_cin_load(kXmlFile, why, sizeof why)) {
            take_end(why, f.car, TR_FAILED);
            return;
        }
        g_t.t_load    = f.now_ms;
        g_t.load_wall = 0;
        g_t.state.store(TS_LOADING);
        return;
    }
    CinPoll p{};
    if (!ops_cin_poll(p)) {
        take_end("the test scene couldn't be asked (it went, or a call faulted)", f.car, TR_FAILED);
        return;
    }
    if (st == TS_LOADING) {
        if (p.failed) {
            take_end("the game couldn't read the take's file", f.car, TR_FILES);
            return;
        }
        if (!p.ready) {
            if (f.now_ms - g_t.t_load > static_cast<uint64_t>(kLoadTimeout * 1000))
                take_end("it wasn't ready within 10 s of Load", f.car, TR_FAILED);
            return;
        }
        take_line("take %d is ready %.2f s after Load: %.3f s long (the take's file says %.3f: %s).", g_t.number,
                  (f.now_ms - g_t.t_load) / 1000.0, p.duration, g_t.expect,
                  std::fabs(p.duration - g_t.expect) < 0.0005 ? "the game read this take's file"
                                                              : "the game read an older copy (PR1)");
        if (!g_t.reload || !take_relaxed()) {
            set_take_relax(true);
            if (!take_speed(1.0f)) {
                take_end("the world's speed couldn't be set to 1 for the take", f.car, TR_FAILED);
                return;
            }
        }
        if (!ops_cin_play()) {
            take_end("Play faulted (caught)", f.car, TR_FAILED);
            return;
        }
        const bool brought = g_t.reload && g_t.wait; // 0.3.9: the take's car is at its start: the take starts here
        if (!g_t.reload || brought) {
            g_t.t_play       = f.now_ms;
            g_t.furthest_m   = 0;
            g_t.ticks_sum    = g_t.secs_sum = 0;
            g_t.gate_last    = -2;
            g_t.render_last  = -2;
            g_t.hud_last     = 0xFFFFFFFF;
            g_t.gate_said    = false;
            g_t.wait_s = g_t.wait_top = 0;
            PostStats ps{};
            ops_post_stats(ps, true);
        } else take_line("take %d plays on from %.2f s (the skip by reloading).", g_t.number, g_t.start);
        if (brought) g_t.wait = false;
        g_t.reload       = false;
        g_t.next_line_ms = f.now_ms + 1000;
        g_t.sec_ticks0   = f.n;
        g_t.sec_ms0      = f.now_ms;
        g_t.last_pt      = -1.0f;
        g_t.stall_s      = 0;
        ops_take_camera(g_t.wait ? TCAM_TICK : g_t.cam); // the held picture isn't posed round the car
        g_t.state.store(TS_PLAYING);
        return;
    }
    // TS_PLAYING
    const double tt = g_t.start + p.t; // take time: where on the recording the cinematic is
    g_tab.tt        = g_t.wait ? 0 : tt; // the car being brought: the tab shows the take at its start
    float rec[3]    = {}, rec_kmh = 0;
    const bool have = recorded_at(g_play, tt, rec, &rec_kmh);
    float here[3] = {static_cast<float>(f.car.pos.x), static_cast<float>(f.car.pos.y), static_cast<float>(f.car.pos.z)};
    const double off = have ? dist3(here, rec) : 0;
    if (have && f.car.valid && p.t > 0.5 && off > g_t.furthest_m) g_t.furthest_m = off;
    // 0.3.9: a take's first load (kWaitDownM). Once the car stands on the road, or after kWaitMaxS (and before a
    // short take ends), the take is loaded again from 0, as a skip by reloading does, and that is its start.
    if (g_t.wait) {
        const bool at  = have && f.car.valid && off < kWaitNearM;
        const double up = at ? here[1] - rec[1] : 0;
        if (up > g_t.wait_top) g_t.wait_top = up;
        g_t.wait_s      = at && std::fabs(up) < kWaitDownM ? g_t.wait_s + f.dt : 0;
        const bool down = g_t.wait_s >= kWaitDownS;
        if (down || p.t > std::min(kWaitMaxS, p.duration - 0.3)) {
            char note[300] = "";
            ops_cin_end(note, sizeof note); // the world stays at speed 1 and relaxed, as in a skip by reloading
            if (down)
                take_line("take %d: its car stands on the road %.2f s after the first load played (%.2f m above its "
                          "line at most), so the take starts now.",
                          g_t.number, p.t, g_t.wait_top);
            else
                take_line("take %d: %.2f s after the first load played its car is %.2f m from its line (%.2f m above "
                          "it at most) and not standing on the road yet; the take starts anyway.",
                          g_t.number, p.t, off, g_t.wait_top);
            g_t.state.store(TS_IDLE);
            g_t.seek_due = true;
            g_t.seek_ms  = f.now_ms + 1500;
            g_t.seek_to  = 0;
            if (!take_start(g_play, g_t.kind, g_t.lod0, 0, TSTART_RELOAD, f.car)) {
                g_t.reload = true; // it was in the middle of a take
                take_end("the take couldn't be loaded again for its start", f.car, TR_FAILED);
            }
            return;
        }
    }
    // PR3: a speed change in the middle of the take, then 1.0 again.
    if (g_t.sp.on && f.now_ms >= g_t.sp.until_ms) {
        g_t.sp.on = false;
        const double wall = (f.now_ms - g_t.sp.wall0) / 1000.0;
        take_line("take %d: back to speed 1 after %.1f s at %.2f: the cinematic moved %.2f s meanwhile (%.2f a second); "
                  "the car was at %.0f km/h when it began, %.0f km/h now.",
                  g_t.number, wall, g_t.sp.v, p.t - g_t.sp.cin0, wall > 0 ? (p.t - g_t.sp.cin0) / wall : 0.0,
                  g_t.sp.car0, f.car.speed_mps * 3.6);
        take_speed(1.0f);
        g_t.sp.after_said = false;
        g_t.sp.until_ms   = f.now_ms + 500;
    } else if (!g_t.sp.on && !g_t.sp.after_said && g_t.sp.until_ms && f.now_ms >= g_t.sp.until_ms) {
        g_t.sp.after_said = true;
        g_t.sp.until_ms   = 0;
        take_line("take %d: 0.5 s after speed 1 came back the car is at %.0f km/h (the recording %.0f km/h), %.2f m from "
                  "the recorded line.",
                  g_t.number, f.car.speed_mps * 3.6, rec_kmh, off);
    }
    // PR4: 1 s after a seek or a reload.
    if (g_t.seek_due && f.now_ms >= g_t.seek_ms) {
        g_t.seek_due = false;
        take_line("take %d: 1 s after the seek to %.2f s the take is at %.2f s and the car %.2f m from the recorded "
                  "line (%.0f km/h).",
                  g_t.number, g_t.seek_to, tt, off, f.car.speed_mps * 3.6);
    }
    // What changed (both logs), and the second's line (DirectorMode.log, with Trace or Probe).
    World w{};
    const bool ww = game_ops()->read_world(w);
    if (ww && (w.gate != g_t.gate_last || w.render != g_t.render_last)) {
        if (g_t.gate_last != -2)
            take_line("take %d at %.2f s: the free-roam check says %d now (was %d), render mode %d (was %d) (PR2).",
                      g_t.number, p.t, static_cast<int>(w.gate), static_cast<int>(g_t.gate_last),
                      static_cast<int>(w.render), static_cast<int>(g_t.render_last));
        g_t.gate_last   = w.gate;
        g_t.render_last = w.render;
    }
    const uint32_t onscreen = f.hud & FH2_HUD_ON_SCREEN;
    if (onscreen != g_t.hud_last) {
        if (g_t.hud_last != 0xFFFFFFFF)
            take_line("take %d at %.2f s: Director Mode's bar is %s now (PR2).", g_t.number, p.t,
                      onscreen ? "on screen" : "off screen");
        g_t.hud_last = onscreen;
    }
    if (f.now_ms >= g_t.next_line_ms) {
        const double secs = (f.now_ms - g_t.sec_ms0) / 1000.0;
        const double tps  = secs > 0 ? (f.n - g_t.sec_ticks0) / secs : 0;
        if (p.t > 1.0 && !g_tab.paused) { // the first second loads and places the car
            g_t.ticks_sum += static_cast<double>(f.n - g_t.sec_ticks0);
            g_t.secs_sum += secs;
        }
        PostStats ps{};
        ops_post_stats(ps, false);
        if (settings().trace || settings().probe)
            log_own("Take %d: %.2f s of %.2f (%s), the car at (%.1f, %.1f, %.1f), %.0f km/h (recorded %.0f), %.2f m "
                    "from the recorded line; %.0f ticks a second; camera: %s%s.",
                    g_t.number, p.t, p.duration,
                    g_tab.paused ? "paused" : p.playing ? "playing" : p.finished ? "finished" : "not playing", here[0],
                    here[1], here[2], f.car.speed_mps * 3.6, rec_kmh, off, tps, kCamName[g_t.cam],
                    f.car.valid ? "" : "; the car read wasn't steady this tick");
        g_t.next_line_ms = f.now_ms + 1000;
        g_t.sec_ticks0   = f.n;
        g_t.sec_ms0      = f.now_ms;
    }
    // PR12: a minute of takes playing (Trace=1).
    if (!g_tab.paused) g_min.play_s += f.dt;
    if (g_min.play_s >= 60.0) {
        if (settings().trace && g_min.n)
            log_own("TAKES' minute (PR12): over the last minute of takes playing, Director Mode's own tick took %.3f ms "
                    "on average (%.3f ms at most) and the game ran %.0f ticks a second (this drive was recorded at "
                    "%.0f).",
                    g_min.sum_us / g_min.n / 1000.0, g_min.max_us / 1000.0, g_min.n / g_min.play_s,
                    g_play.secs > 0 ? g_play.ticks / g_play.secs : 0.0);
        g_min = Minute{};
    }
    if (p.finished) {
        take_end("it ended by itself", f.car);
        return;
    }
    // It should end by itself: stopped if the cinematic has stood still for 10 s of running world, or run 10 s past
    // its length.
    if (g_tab.paused || g_t.sp.on) {
        g_t.pause_ms += g_tab.paused ? static_cast<uint64_t>(f.dt * 1000.0) : 0;
        g_t.stall_s = 0;
    } else if (p.t != g_t.last_pt) g_t.stall_s = 0;
    else g_t.stall_s += f.dt;
    g_t.last_pt = p.t;
    if (g_t.stall_s > kPlayExtra || p.t > p.duration + kPlayExtra) {
        take_end("it didn't end by itself in time, so it's stopped", f.car);
        return;
    }
}

// ---- the kept takes (0.3.0) ------------------------------------------------------------------------------------------

struct Kept {
    bool used;
    int serial;     // this launch's own number for it: what an undo entry names
    int number;     // TAKE n, and its file take-0n.txt
    char when[20];  // "2026-11-10 18:30:05", local time: it sorts as text
    Drive d;        // head 0, already without the standing still at its end
};
Kept g_kept[kMaxKeptTakes];  // by number - 1
Kept g_trash[kMaxKeptTakes]; // deleted ones (and undone keeps) an undo or a redo can still bring back
uint32_t g_trash_seq[kMaxKeptTakes], g_trash_n;
int g_serial;
wchar_t g_dir[MAX_PATH];     // fh2-mods\DirectorMode\takes

void take_path(int i, const wchar_t* ext, wchar_t* out) {
    std::swprintf(out, MAX_PATH, L"%ls\\take-%02d%ls", g_dir, i + 1, ext);
}

void write_kept(int i) {
    if (!g_dir[0]) return;
    const Kept& k = g_kept[i];
    static RecSample lin[kRing];
    for (int j = 0; j < k.d.n; ++j) lin[j] = k.d.at(j);
    std::string text;
    take_text(text, k.number, k.when, k.d.track, lin, k.d.n);
    wchar_t path[MAX_PATH];
    take_path(i, L".txt", path);
    store_write_file(path, text.c_str());
}

// The take's file goes to its .bak (replacing an older backup); nothing is ever deleted.
void back_up_kept(int i) {
    if (!g_dir[0]) return;
    wchar_t from[MAX_PATH], to[MAX_PATH];
    take_path(i, L".txt", from);
    take_path(i, L".bak.txt", to);
    store_move_file(from, to);
}

int kept_find(int serial) {
    for (int i = 0; i < kMaxKeptTakes; ++i)
        if (g_kept[i].used && g_kept[i].serial == serial) return i;
    return -1;
}

void when_now(char* out, std::size_t n) {
    SYSTEMTIME t{};
    GetLocalTime(&t);
    std::snprintf(out, n, "%04u-%02u-%02u %02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
}

// A kept take's time for its row: "18:30" if it was kept today, else "9 Nov".
void when_short(const char* when, char* out, std::size_t n) {
    static const char* const kMon[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    unsigned y = 0, mo = 0, d = 0, h = 0, mi = 0;
    out[0] = 0;
    if (std::sscanf(when, "%u-%u-%u %u:%u", &y, &mo, &d, &h, &mi) != 5 || mo < 1 || mo > 12 || d < 1 || d > 31 ||
        h > 23 || mi > 59)
        return;
    SYSTEMTIME t{};
    GetLocalTime(&t);
    if (y == t.wYear && mo == t.wMonth && d == t.wDay) std::snprintf(out, n, "%02u:%02u", h, mi);
    else std::snprintf(out, n, "%u %s", d, kMon[mo - 1]);
}

// A take out of the list, kept where an undo or a redo finds it (the oldest of eight makes way).
void to_trash(int i) {
    int at = 0; // a free place, else the oldest
    for (int k = 0; k < kMaxKeptTakes && g_trash[at].used; ++k)
        if (!g_trash[k].used || g_trash_seq[k] < g_trash_seq[at]) at = k;
    g_trash[at]     = g_kept[i];
    g_trash_seq[at] = ++g_trash_n;
    back_up_kept(i);
    g_kept[i].used = false;
}

void kept_load() {
    for (Kept& k : g_kept) k = Kept{};
    for (Kept& k : g_trash) k = Kept{};
    g_dir[0] = 0;
    const wchar_t* dir = store_dir();
    if (!dir || !dir[0]) return;
    std::swprintf(g_dir, MAX_PATH, L"%ls\\takes", dir);
    CreateDirectoryW(g_dir, nullptr);
    static char text[262144];
    static RecSample lin[kRing];
    int used = 0, bad = 0;
    for (int i = 0; i < kMaxKeptTakes; ++i) {
        wchar_t path[MAX_PATH];
        take_path(i, L".txt", path);
        std::size_t got = 0;
        if (!store_read_text(path, text, sizeof text, got)) continue; // no such take
        Kept& k         = g_kept[i];
        const char* why = nullptr;
        int n           = 0;
        uint32_t map    = 0;
        if (!take_parse(text, k.when, map, lin, kRing, n, why)) {
            log_line("TAKES: kept take %d (take-%02d.txt) can't be used (%s), so the list leaves it out; the file is "
                     "left as it is.",
                     i + 1, i + 1, why ? why : "?");
            k = Kept{};
            ++bad;
            continue;
        }
        k.used   = true;
        k.serial = ++g_serial;
        k.number = i + 1;
        k.d      = Drive{};
        for (int j = 0; j < n; ++j) {
            k.d.s[j] = lin[j];
            k.d.from_game += lin[j].game_ok ? 1 : 0;
        }
        k.d.n     = n;
        k.d.track = map;
        ++used;
    }
    if (used || bad)
        log_line("TAKES: %d kept take%s read from fh2-mods\\DirectorMode\\takes%s.", used, used == 1 ? "" : "s",
                 bad ? "; the lines above say which files were left out" : "");
}

// ---- the tab's list and its buttons (0.3.0) --------------------------------------------------------------------------

struct Item {
    int kind; // a TakeRowKind
    int idx;  // g_done's, or g_kept's
};
const Drive& item_drive(const Item& it) { return it.kind == TAKE_ROW_KEPT ? g_kept[it.idx].d : g_done[it.idx]; }

// LAST DRIVE, DRIVE BEFORE, then the kept takes, newest first.
int list_items(Item out[kMaxTakeRows]) {
    int n = 0;
    if (g_done[0].n >= kMinSamples) out[n++] = Item{TAKE_ROW_LAST, 0};
    if (g_done[0].n >= kMinSamples && g_done[1].n >= kMinSamples) out[n++] = Item{TAKE_ROW_BEFORE, 1};
    const int first = n;
    for (int i = 0; i < kMaxKeptTakes; ++i) {
        if (!g_kept[i].used) continue;
        int at = n++;
        for (; at > first; --at) { // insertion: the newest kept first, and of two kept in one second the later made
            const Kept &a = g_kept[out[at - 1].idx], &b = g_kept[i];
            const int c   = std::strcmp(a.when, b.when);
            if (c > 0 || (c == 0 && a.serial > b.serial)) break;
            out[at] = out[at - 1];
        }
        out[at] = Item{TAKE_ROW_KEPT, i};
    }
    return n;
}

void fill_row(const Item& it, TakeRow& r) {
    r        = TakeRow{};
    r.kind   = static_cast<uint8_t>(it.kind);
    r.length = static_cast<float>(trimmed_length(item_drive(it)));
    if (it.kind == TAKE_ROW_KEPT) {
        r.number = static_cast<uint8_t>(g_kept[it.idx].number);
        when_short(g_kept[it.idx].when, r.when, sizeof r.when);
    }
}

void item_name(const Item& it, char* out, std::size_t n) {
    if (it.kind == TAKE_ROW_KEPT) std::snprintf(out, n, "take %d", g_kept[it.idx].number);
    else std::snprintf(out, n, "%s", it.kind == TAKE_ROW_LAST ? "the last drive" : "the drive before");
}

// Left and right (up and down while a take plays): the camera before or after, wrapping round; YOUR SHOT is passed
// over while the shot has fewer than 2 keys.
void step_style(int dir) {
    const bool shot_ok = shot_get().count >= 2;
    for (int k = 0; k < TSTYLE_COUNT; ++k) {
        g_tab.style = (g_tab.style + TSTYLE_COUNT + dir) % TSTYLE_COUNT;
        if (g_tab.style != TSTYLE_YOUR_SHOT || shot_ok) break;
    }
    g_tab.cs  = TakeCamState{};
    g_tab.cut = true;
}

// TakeCamera: Post poses the car's camera again after the game has moved the car (the tick's car is a step behind:
// 0.4 m at 50 m/s); FREE is the sticks', in the tick.
int cam_mode() { return settings().take_camera && g_tab.style != TSTYLE_FREE ? TCAM_POST : TCAM_TICK; }

void tab_play(const Item& it, const Frame& f) {
    const Drive& d = item_drive(it);
    char name[24];
    item_name(it, name, sizeof name);
    if (shot_play_state() != PLAY_NONE) {
        tab_refuse(TR_SHOT_PLAYING, 0, "a shot is playing, so %s doesn't", name);
        return;
    }
    if (g_t.state.load() != TS_IDLE || ops_cin_busy()) {
        tab_refuse(TR_FAILED, 0, "the last take hasn't gone from the game's test scene yet");
        return;
    }
    if (!g_claimed) {
        tab_refuse(TR_FILES, 0, "the take's files weren't claimed at start-up (the log's first lines say why), so the "
                                "game can't see them");
        return;
    }
    if (ops_cin_other() > 0) {
        tab_refuse(TR_CINEMATIC, 0, "another cinematic is on the game's test scene, and a take would unload it");
        return;
    }
    World w{};
    if (game_ops()->read_world(w) && d.track && w.track && d.track != w.track) {
        tab_refuse(TR_OTHER_MAP, 0, "%s was recorded on %s (map %u) and you're on map %u", name,
                   d.track == kTrackStorm ? "Storm Island" : "the mainland", d.track, w.track);
        return;
    }
    const float here[3] = {static_cast<float>(f.car.pos.x), static_cast<float>(f.car.pos.y),
                           static_cast<float>(f.car.pos.z)};
    const double far_m = dist3(here, d.at(0).pos);
    if (far_m > settings().take_far_m) {
        tab_refuse(TR_TOO_FAR, static_cast<int>(far_m / 100.0 + 0.5),
                   "%s starts %.0f m from the car, and TakeFarM in DirectorMode.ini is %.0f (raise it there to play "
                   "takes that far away)",
                   name, far_m, settings().take_far_m);
        return;
    }
    g_t.cam      = cam_mode();
    g_refuse_tip = true;
    const bool ok = take_start(d, TK_DRIVE, true, 0, TSTART_NEW, f.car, name);
    g_refuse_tip  = false;
    if (!ok) return;
    g_tab.paused = false;
    g_tab.tt = g_tab.shown_tt = 0;
    g_tab.cs       = TakeCamState{};
    g_tab.cut      = true;
    g_tab.car      = f.car.pos; // where the car is before the game places it at the take's start
    g_tab.have_car = true;
    g_tab.hold_car = f.car;
    g_t.wait       = settings().take_wait != 0;
    if (g_t.wait)
        take_line("take %d: the first load only brings the car to its start, %.0f m away, the picture held where it "
                  "is; the take starts once the car stands on the road (TakeWait=1).",
                  g_t.number, far_m);
    g_tab.said_pause_off = g_tab.said_skip_off = false;
    fill_row(it, g_tab.now);
    if (!settings().take_camera)
        take_line("TakeCamera=Tick in DirectorMode.ini: the take's camera is placed once a frame, from the car as it was "
                  "before the game moved it.");
    notes_event("Played %s (%.0f s) from the %s camera.", name, static_cast<double>(g_tab.now.length),
                kTakeStyleNames[g_tab.style]);
}

void tab_keep(const Item& it) {
    Drive& d = it.kind == TAKE_ROW_KEPT ? g_kept[it.idx].d : g_done[it.idx];
    if (it.kind == TAKE_ROW_KEPT) { // it is a take already
        hud_sound(FH2_SOUND_ERROR);
        return;
    }
    if (const int at = d.kept_serial ? kept_find(d.kept_serial) : -1; at >= 0) {
        tip_post(TIP_TAKE_KEPT, g_kept[at].number); // kept already: the card says where, and nothing is kept twice
        return;
    }
    int slot = -1;
    for (int i = 0; i < kMaxKeptTakes && slot < 0; ++i)
        if (!g_kept[i].used) slot = i;
    if (slot < 0) {
        tab_refuse(TR_FULL, 0, "%d takes are kept already, so no more can be", kMaxKeptTakes);
        return;
    }
    Kept& k  = g_kept[slot];
    k        = Kept{};
    k.used   = true;
    k.serial = ++g_serial;
    k.number = slot + 1;
    when_now(k.when, sizeof k.when);
    const int n = trimmed(d);
    for (int j = 0; j < n; ++j) k.d.s[j] = d.at(j);
    k.d.n         = n;
    k.d.number    = d.number;
    k.d.ticks     = d.ticks;
    k.d.secs      = d.secs;
    k.d.track     = d.track;
    d.kept_serial = k.serial;
    write_kept(slot);
    UndoEntry e{};
    e.kind      = UNDO_TAKE;
    e.what      = UNDO_TAKE_KEPT;
    e.a         = k.number;
    e.slot      = k.serial;
    e.slot_used = false;
    undo_push_change(e);
    hud_pulse();
    hud_sound(FH2_SOUND_SHUTTER);
    tip_post(TIP_TAKE_KEPT, k.number);
    take_line("%s is kept as take %d: %d samples, %.1f s, on map %u (take-%02d.txt).",
              it.kind == TAKE_ROW_LAST ? "the last drive" : "the drive before", k.number, n, k.d.length(), k.d.track,
              k.number);
}

void tab_delete(int i) {
    Kept& k = g_kept[i];
    UndoEntry e{};
    e.kind      = UNDO_TAKE;
    e.what      = UNDO_TAKE_DELETED;
    e.a         = k.number;
    e.slot      = k.serial;
    e.slot_used = true;
    undo_push_change(e);
    const int number = k.number;
    to_trash(i);
    tip_post(TIP_TAKE_DELETED, number);
    take_line("take %d deleted (its file is kept as take-%02d.bak.txt; undo brings it back).", number, number);
}

void tab_pause(const Frame& f) {
    if (!settings().take_pause) {
        if (!g_tab.said_pause_off)
            take_line("TakePause=0 in DirectorMode.ini: A does nothing while a take plays.");
        g_tab.said_pause_off = true;
        return;
    }
    CinPoll p{};
    ops_cin_poll(p);
    if (!g_tab.paused) {
        if (!take_speed(0.0f)) {
            hud_sound(FH2_SOUND_ERROR);
            take_line("take %d: the world couldn't be stopped for a pause.", g_t.number);
            return;
        }
        g_tab.paused = true;
        take_line("take %d paused at %.2f s (TakePause=1): the world is stopped; the car was at %.0f km/h (PR3).",
                  g_t.number, g_t.start + p.t, f.car.speed_mps * 3.6);
    } else {
        if (!take_speed(1.0f)) {
            hud_sound(FH2_SOUND_ERROR);
            take_line("take %d: the world couldn't be started again after the pause.", g_t.number);
            return;
        }
        g_tab.paused      = false;
        g_t.sp            = Speed{};
        g_t.sp.until_ms   = f.now_ms + 500; // the line half a second on: did the car lurch? (PR3)
        take_line("take %d carries on from %.2f s; the car is at %.0f km/h.", g_t.number, g_t.start + p.t,
                  f.car.speed_mps * 3.6);
    }
}

void tab_skip(int dir, const Frame& f) {
    const int how = settings().take_skip;
    if (how == TSKIP_OFF) {
        if (!g_tab.said_skip_off)
            take_line("TakeSkip=Off in DirectorMode.ini: left and right do nothing while a take plays.");
        g_tab.said_skip_off = true;
        return;
    }
    CinPoll p{};
    if (!ops_cin_poll(p) || !p.ready) return;
    const double tt = g_t.start + p.t, len = g_play.length();
    double to       = tt + kSkipS * dir;
    if (to > len - 1.0) to = len - 1.0; // a second of the take is always left to play
    if (to < 0) to = 0;
    if (dir > 0 && to < tt + 0.25) { // too near the end to skip on
        hud_sound(FH2_SOUND_ERROR);
        return;
    }
    if (g_tab.paused && take_speed(1.0f)) g_tab.paused = false; // a skip carries on: nothing loads in a stopped world
    // SetTime can only reach back to where this load of the cinematic starts; behind that it has to be loaded again.
    if (how == TSKIP_SETTIME && to >= g_t.start) {
        const bool ok = ops_cin_set_time(static_cast<float>(to - g_t.start));
        take_line("take %d: skip from %.2f s to %.2f s by Cinematic::SetTime (TakeSkip=SetTime): %s (PR4).", g_t.number,
                  tt, to, ok ? "called" : "the call faulted or couldn't be made");
        if (!ok) {
            hud_sound(FH2_SOUND_ERROR);
            return;
        }
        g_t.seek_due = true;
        g_t.seek_ms  = f.now_ms + 1000;
    } else {
        char note[300] = "";
        ops_cin_end(note, sizeof note); // the world stays at speed 1 and relaxed: the car coasts until the reload plays
        take_line("take %d: skip from %.2f s to %.2f s by reloading (TakeSkip=%s): the cinematic is stopped (%s); the "
                  "car is at %.0f km/h (PR4).",
                  g_t.number, tt, to, how == TSKIP_SETTIME ? "SetTime, but that is before this load's start" : "Reload",
                  note, f.car.speed_mps * 3.6);
        g_t.state.store(TS_IDLE);
        g_t.seek_due = true;
        g_t.seek_ms  = f.now_ms + 1500;
        if (!take_start(g_play, g_t.kind, g_t.lod0, to, TSTART_RELOAD, f.car)) {
            g_t.reload = true; // it was in the middle of a take
            take_end("the reload couldn't start", f.car, TR_FAILED);
            return;
        }
    }
    g_t.seek_to = to;
    g_tab.tt    = to;
    g_tab.cs    = TakeCamState{};
    g_tab.cut   = true;
}

// The camera's own buttons, as on every free-flying tab (SPEC 5.3).
void cam_buttons(const Frame& f) {
    const Buttons& b = f.in.b;
    if (b.held & bit(BTN_R3)) cam_back_to_car(f.car);
    else if (b.tapped & bit(BTN_R3)) cam_set_follow(!cam().follow, f.car);
    if ((b.pressed | b.tapped) & bit(BTN_L3)) cam_cycle_speed(+1);
    if (f.in.speed_step < 0) cam_cycle_speed(-1);
    else if (f.in.speed_step > 0) cam_cycle_speed(+2);
}

// While a take of the tab's is on its way or plays: A pauses and carries on, left and right skip 5 s, up and down
// change the camera, Y or B stops; then the camera for this frame.
void playing_frame(const Frame& f, TabOut& out) {
    out.busy         = true;        // B and X are the tab's, and the session's undo waits
    out.hold_mask    = bit(BTN_R3); // only R3 has a hold (Follow car and back to the car, for the Free camera)
    const Buttons& b = f.in.b;
    const uint32_t press = b.pressed;
    if (press & (bit(BTN_Y) | bit(BTN_B))) {
        take_end("you stopped it", f.car);
        cam_fly(f);
        return;
    }
    if (press & bit(BTN_UP)) step_style(-1);
    else if (press & bit(BTN_DOWN)) step_style(+1);
    if (press & (bit(BTN_UP) | bit(BTN_DOWN))) {
        g_t.cam = cam_mode();
        if (g_t.state.load() == TS_PLAYING && !g_t.wait) ops_take_camera(g_t.cam);
    }
    if (g_t.state.load() == TS_PLAYING && !g_t.wait) {
        if (press & bit(BTN_A)) tab_pause(f);
        else if (press & bit(BTN_LEFT)) tab_skip(-1, f);
        else if (press & bit(BTN_RIGHT)) tab_skip(+1, f);
    }
    const int st = g_t.state.load();
    // 0.3.9: while the take's car is brought to its start the camera stays with where the car was (and flies there),
    // so the car hanging over a road that isn't loaded yet is never in the picture.
    if (g_t.wait) {
        Frame h = f;
        h.car   = g_tab.hold_car;
        cam_fly(h);
        return;
    }
    // Getting ready, the camera stays where it is until the game has the car (and after a skip's reload that couldn't
    // start, the take has ended). A skip's reload in between keeps the camera on the coasting car.
    if (st != TS_PLAYING && !(st != TS_IDLE && g_t.reload)) {
        cam_fly(f);
        return;
    }
    // The car placed at the take's start, or pulled along by a skip: further in one frame than its speed could carry it.
    const bool jump = g_tab.have_car && len(f.car.pos - g_tab.car) > f.car.speed_mps * f.dt * 3.0 + 5.0;
    if (g_tab.style == TSTYLE_FREE) {
        if (jump && !cam().follow) { // a free camera goes with the car's jump
            Pose p = cam().pose;
            p.eye  = p.eye + (f.car.pos - g_tab.car);
            cam_glide(p, 0.0);
        }
        cam_buttons(f);
        cam_fly(f);
    } else {
        if (jump) {
            g_tab.cs  = TakeCamState{};
            g_tab.cut = true;
        }
        const Shot& shot = shot_get();
        if (g_tab.style == TSTYLE_YOUR_SHOT) // a Cut key passed since the last frame is a jump too (SPEC 25.2)
            for (uint32_t i = 1; i < shot.count; ++i)
                if (key_motion(shot.keys[i]) == MOTION_CUT && shot.keys[i].t > g_tab.shown_tt && shot.keys[i].t <= g_tab.tt)
                    g_tab.cut = true;
        Pose p{};
        if (take_cam_pose(g_tab.style, g_tab.cs, f.car, shot, g_tab.tt, f.dt, p)) {
            // A pose carries its focus and aperture (SPEC 26), and a put takes them as it takes the zoom. YOUR SHOT has
            // its keys' own; the four rigs have none, which would turn the aperture off, so they keep the camera's as
            // LENS left them ("on the car" then follows the take's car).
            if (g_tab.style != TSTYLE_YOUR_SHOT) {
                p.focus    = cam().focus_m;
                p.aperture = cam().aperture;
            }
            if (g_tab.cut) cam_glide(p, 0.0);
            else cam_put(p);
        } else cam_fly(f); // YOUR SHOT lost its keys meanwhile, or the car can't be read: the camera stays
    }
    g_tab.cut      = false;
    g_tab.shown_tt = g_tab.tt;
    g_tab.car      = f.car.pos;
    g_tab.have_car = true;
}

// ---- the probe's keys ------------------------------------------------------------------------------------------------

bool g_key_was[256];
bool key_edge(int vk, bool down) {
    const bool e = down && !g_key_was[vk];
    g_key_was[vk] = down;
    return e;
}
bool kd_real(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
bool (*g_kd)(int) = kd_real; // tests\takes_test.cpp presses the keys itself
bool kd(int vk) { return g_kd(vk); }

void probe_keys(const Frame& f, int m, bool front) {
    const bool kb    = front && m == MODE_OPEN && kd(VK_CONTROL) && !kd(VK_MENU);
    const bool shift = kb && kd(VK_SHIFT);
    const bool f5 = key_edge(VK_F5, kb && kd(VK_F5)), f6 = key_edge(VK_F6, kb && kd(VK_F6)),
               f7 = key_edge(VK_F7, kb && kd(VK_F7)), f10 = key_edge(VK_F10, kb && kd(VK_F10)),
               f11 = key_edge(VK_F11, kb && kd(VK_F11));
    const int st = g_t.state.load();
    if (st != TS_IDLE && g_t.from_tab) { // a take of the tab's has its own buttons
        if (f5 || f6 || f7 || f10 || f11) take_refuse("the probe's keys wait while a take of the TAKES tab plays");
        return;
    }
    if (f10) {
        g_t.cam = (g_t.cam + 1) % TCAM_COUNT;
        PostStats ps{};
        ops_post_stats(ps, true);
        if (st == TS_PLAYING) ops_take_camera(g_t.cam);
        take_line("the take's camera is now %s (PR5)%s.", kCamName[g_t.cam], st == TS_PLAYING ? "" : ", from the next take");
    }
    if (f5) {
        if (st != TS_IDLE) take_refuse("a take is already on its way");
        else if (const Drive* d = last_drive()) take_start(*d, TK_DRIVE, !shift, 0, TSTART_NEW, f.car);
        else
            take_refuse("there's no drive of 2 s or more yet (the recorder keeps the last minute you drove since you "
                        "last stood still for 3 s)");
    }
    if (f11 && !shift) {
        if (const Drive* d = last_drive()) {
            g_far = *d;
            take_line("drive %d (%.1f s) is kept as the far take: drive 3-10 km away, stop, open Director Mode and press "
                      "Ctrl+Shift+F11 (PR6).",
                      g_far.number, g_far.length());
        } else take_refuse("there's no drive of 2 s or more to keep");
    }
    if (f11 && shift) {
        if (st != TS_IDLE) take_refuse("a take is already on its way");
        else if (g_far.n < kMinSamples) take_refuse("there's no far take: Ctrl+F11 keeps the last drive as one");
        else take_start(g_far, TK_FAR, true, 0, TSTART_NEW, f.car);
    }
    if ((f6 || f7) && st != TS_PLAYING) take_refuse("Ctrl+F6 and Ctrl+F7 work while a take plays");
    if (st != TS_PLAYING || !(f6 || f7)) return;
    CinPoll p{};
    ops_cin_poll(p);
    if (f6 && !g_t.sp.on) {
        Speed& s   = g_t.sp;
        s          = Speed{};
        s.on       = true;
        s.v        = shift ? 0.25f : 0.0f;
        s.until_ms = f.now_ms + (shift ? 5000 : 3000);
        s.cin0     = p.t;
        s.wall0    = static_cast<double>(f.now_ms);
        s.car0     = static_cast<float>(f.car.speed_mps * 3.6);
        const bool ok = take_speed(s.v);
        take_line("take %d at %.2f s: %s for %d s (PR3); the car is at %.0f km/h%s.", g_t.number, p.t,
                  shift ? "quarter speed" : "the world stopped", shift ? 5 : 3, s.car0,
                  ok ? "" : "; the speed couldn't be set");
        if (!ok) s.on = false;
    }
    if (f7 && !shift) {
        const double to = p.t + 5.0;
        const bool ok   = ops_cin_set_time(static_cast<float>(to));
        CinPoll q{};
        ops_cin_poll(q);
        g_t.seek_due = ok;
        g_t.seek_ms  = f.now_ms + 1000;
        g_t.seek_to  = g_t.start + to;
        take_line("take %d: seek from %.2f s to %.2f s by Cinematic::SetTime (PR4): %s; the cinematic reads %.2f s now.",
                  g_t.number, p.t, to, ok ? "called" : "the call faulted or couldn't be made", q.t);
    }
    if (f7 && shift) {
        const double to = g_t.start + p.t + 5.0;
        if (to >= g_play.length() - 0.5) {
            take_refuse("less than 5.5 s of the take is left to skip into");
            return;
        }
        char note[300] = "";
        ops_cin_end(note, sizeof note); // the world stays at speed 1 and relaxed: the car coasts until the reload plays
        take_line("take %d: skip by reloading at %.2f s (PR4): the cinematic is stopped (%s); the car is at %.0f km/h.",
                  g_t.number, to, note, f.car.speed_mps * 3.6);
        g_t.state.store(TS_IDLE);
        g_t.seek_due = true;
        g_t.seek_ms  = f.now_ms + 1000 + 500;
        g_t.seek_to  = to;
        if (!take_start(g_play, g_t.kind, g_t.lod0, to, TSTART_RELOAD, f.car)) take_end("the reload couldn't start", f.car);
    }
}

// ---- PR11: the recorder's minute ---------------------------------------------------------------------------------------

void recorder_minute(uint64_t now) {
    if (!g_rec.minute_ms) {
        g_rec.minute_ms = now + 60000;
        return;
    }
    if (now < g_rec.minute_ms) return;
    g_rec.minute_ms = now + 60000;
    if (settings().trace || settings().probe) {
        log_own("The recorder's minute (PR11): %u samples (%u from the game's builder), %u that couldn't be taken; %d "
                "drives this launch, the one now %.1f s (%d samples), the last finished %.1f s; its tick cost %.3f ms on "
                "average, %.3f ms at most.",
                g_rec.samples, g_rec.built, g_rec.faults, g_rec.drives, g_cur.length(), g_cur.n, g_done[0].length(),
                g_rec.cost_n ? g_rec.cost_sum_us / g_rec.cost_n / 1000.0 : 0.0, g_rec.cost_max_us / 1000.0);
        if (g_rec.last_cut) log_own("The recorder's last drive ended because: %s.", g_rec.last_cut);
    }
    g_rec.samples = g_rec.built = g_rec.faults = 0;
    g_rec.cost_sum_us = g_rec.cost_max_us = 0;
    g_rec.cost_n                         = 0;
    g_rec.last_cut                       = nullptr;
}

} // namespace

// ---- public ------------------------------------------------------------------------------------------------------------

void takes_init(const FH2ModApi* api, FH2Mod* mod) {
    const Settings& s = settings();
    if (!s.takes) {
        log_line("TAKES: Takes=0 in DirectorMode.ini, so the recorder, the takes and the TAKES tab are off.");
        return;
    }
    if (!api || !mod || api->api_version < 2 || !api->set_file) return;
    g_api = api;
    g_mod = mod;
    std::string fcx, xml;
    take_placeholder_fcx(fcx);
    take_placeholder_xml(xml);
    const int a = api->set_file(mod, kFcxMedia, fcx.data(), fcx.size());
    const int b = api->set_file(mod, kXmlMedia, xml.data(), xml.size());
    g_claimed   = a && b;
    log_line("TAKES: the take's files are claimed at start-up, as placeholders: %s %s, %s %s (PR1).", kFcxMedia,
             a ? "written" : "refused", kXmlMedia, b ? "written" : "refused");
    if (!s.take_pause || s.take_skip != TSKIP_RELOAD || !s.take_camera || s.take_far_m != 20000.0 ||
        !s.take_wait || s.probe)
        log_line("TAKES: DirectorMode.ini's [Takes] has TakePause=%d, TakeSkip=%s, TakeCamera=%s, TakeFarM=%.0f, "
                 "TakeWait=%d and Probe=%d (the defaults are 1, Reload, Post, 20000, 1 and 0).",
                 s.take_pause, s.take_skip == TSKIP_OFF ? "Off" : s.take_skip == TSKIP_SETTIME ? "SetTime" : "Reload",
                 s.take_camera ? "Post" : "Tick", s.take_far_m, s.take_wait, s.probe);
    kept_load();
}

bool takes_tab() {
    bool rec = false, takes = false;
    ops_takes_checked(rec, takes);
    return settings().takes && rec && takes;
}

void takes_tick(const Frame& f, int m, bool front) {
    if (!settings().takes) return;
    bool rec = false, takes = false;
    ops_takes_checked(rec, takes);
    if (!rec) {
        if (!g_rec.said_off) {
            g_rec.said_off = true;
            log_line("TAKES: the recorder is off (its checks at start-up didn't match), so there are no drives and no "
                     "TAKES tab.");
        }
        return;
    }
    g_car = f.car;
    static LARGE_INTEGER freq{};
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER a{}, b{};
    QueryPerformanceCounter(&a);
    recorder_tick(g_t.state.load() != TS_IDLE || ops_cin_busy(), m != MODE_IDLE && m != MODE_OFF);
    QueryPerformanceCounter(&b);
    if (freq.QuadPart) {
        const double us = (b.QuadPart - a.QuadPart) * 1e6 / static_cast<double>(freq.QuadPart);
        g_rec.cost_sum_us += us;
        if (us > g_rec.cost_max_us) g_rec.cost_max_us = us;
        ++g_rec.cost_n;
    }
    recorder_minute(f.now_ms);
    if (!takes) return;
    if (g_freeze_due && m == MODE_OPEN) {
        g_freeze_due = false;
        take_line("the game carried on after a take ended in the pause menu; the world is %s.",
                  take_speed(0.0f) ? "frozen again" : "couldn't be frozen again");
    } else if (g_freeze_due && m == MODE_IDLE) g_freeze_due = false;
    if (settings().probe) probe_keys(f, m, front);
    take_tick(f, m);
}

bool takes_playing() { return g_t.state.load(std::memory_order_acquire) != TS_IDLE || ops_cin_busy(); }
const CarPose* takes_hold_car() { return g_t.wait && g_t.from_tab ? &g_tab.hold_car : nullptr; }

void takes_enter(const Frame& f) {
    g_car = f.car;
    Item items[kMaxTakeRows];
    const int n = list_items(items);
    g_tab.sel   = clampi(g_tab.sel, 0, n ? n - 1 : 0);
}

void takes_stop(const char* why) {
    if (g_t.state.load() != TS_IDLE && g_t.from_tab) take_end(why ? why : "it was stopped", g_car);
}

void takes_frame(const Frame& f, TabOut& out) {
    out   = TabOut{};
    g_car = f.car;
    if (g_tab.style == TSTYLE_YOUR_SHOT && shot_get().count < 2) g_tab.style = TSTYLE_CHASE; // its keys went
    if (g_t.state.load() != TS_IDLE && g_t.from_tab) {
        playing_frame(f, out);
        return;
    }
    Item items[kMaxTakeRows];
    const int n      = list_items(items);
    g_tab.sel        = clampi(g_tab.sel, 0, n ? n - 1 : 0);
    const Buttons& b = f.in.b;
    const uint32_t press = b.pressed, ud = (press | b.repeat) & (bit(BTN_UP) | bit(BTN_DOWN));
    if (n && (ud & bit(BTN_UP))) g_tab.sel = (g_tab.sel + n - 1) % n;
    else if (n && (ud & bit(BTN_DOWN))) g_tab.sel = (g_tab.sel + 1) % n;
    const Item* it  = n ? &items[g_tab.sel] : nullptr;
    const bool kept = it && it->kind == TAKE_ROW_KEPT;
    out.hold_mask   = bit(BTN_R3) | (kept ? bit(BTN_X) : 0u); // X held deletes a kept take; its tap is undo
    if (!ud) { // the row changed: the other buttons act next tick, on the new one
        if (press & bit(BTN_LEFT)) step_style(-1);
        else if (press & bit(BTN_RIGHT)) step_style(+1);
        if (press & bit(BTN_Y)) {
            if (it) tab_play(*it, f);
            else tab_refuse(TR_NO_DRIVE, 0, "there's no drive of 2 s or more to play yet");
        } else if (press & bit(BTN_A)) {
            if (it) tab_keep(*it);
            else tab_refuse(TR_NO_DRIVE, 0, "there's no drive of 2 s or more to keep yet");
        } else if (kept && (b.held & bit(BTN_X))) {
            tab_delete(it->idx);
            out.hold_mask = bit(BTN_R3);
        }
        if (press & bit(BTN_B)) out.leave = true;
    }
    out.busy = g_t.state.load() != TS_IDLE && g_t.from_tab; // Y started one this tick
    cam_buttons(f);
    cam_fly(f);
}

void takes_opened() {
    if (g_said_drove || !takes_tab() || progress().tour < 5) return; // the tour has the card until it's done
    if (g_done[0].n < kMinSamples || trimmed_length(g_done[0]) < kMilestoneS) return;
    g_said_drove = true;
    tip_post(TIP_JUST_DROVE);
}

void takes_fill_ui(UiInput& u) {
    Item items[kMaxTakeRows];
    const int n  = list_items(items);
    u.take_count = n;
    for (int i = 0; i < n; ++i) fill_row(items[i], u.take_rows[i]);
    u.take_sel   = clampi(g_tab.sel, 0, n ? n - 1 : 0);
    u.take_style = g_tab.style;
    const bool playing = g_t.state.load() != TS_IDLE && g_t.from_tab;
    u.take_play        = !playing ? TAKE_IDLE : g_t.wait ? TAKE_LOADING : g_tab.paused ? TAKE_PAUSED : TAKE_PLAYING;
    u.take_now         = g_tab.now;
    u.take_t           = playing ? g_tab.tt : 0.0;
    u.take_can_pause   = settings().take_pause != 0;
    u.take_can_skip    = settings().take_skip != TSKIP_OFF;
}

void takes_snapshot(int serial, UndoEntry& e) {
    e.slot      = serial;
    e.slot_used = kept_find(serial) >= 0;
}

void takes_apply(const UndoEntry& e) {
    const int at = kept_find(e.slot);
    if (!e.slot_used) { // it wasn't kept then: it goes again
        if (at < 0) return;
        take_line("take %d is deleted again (its file is kept as take-%02d.bak.txt).", g_kept[at].number,
                  g_kept[at].number);
        to_trash(at);
        return;
    }
    if (at >= 0) return; // it's there already
    int t = -1;
    for (int k = 0; k < kMaxKeptTakes && t < 0; ++k)
        if (g_trash[k].used && g_trash[k].serial == e.slot) t = k;
    int slot = t >= 0 && !g_kept[g_trash[t].number - 1].used ? g_trash[t].number - 1 : -1;
    for (int i = 0; t >= 0 && i < kMaxKeptTakes && slot < 0; ++i)
        if (!g_kept[i].used) slot = i;
    if (t < 0 || slot < 0) {
        hud_sound(FH2_SOUND_ERROR);
        take_line("take %d can't be brought back: %s.", e.a,
                  t < 0 ? "more than eight were deleted since, and it's no longer in memory (its .bak file is still in "
                          "the takes folder)"
                        : "all eight takes are in use");
        return;
    }
    g_kept[slot]        = g_trash[t];
    g_kept[slot].number = slot + 1;
    g_trash[t].used     = false;
    write_kept(slot);
    take_line("take %d is back, as take %d.", e.a, slot + 1);
}

void takes_cost(double us) {
    if (g_t.state.load() != TS_PLAYING || g_tab.paused) return;
    g_t.cost_sum_us += us;
    ++g_t.cost_n;
    g_min.sum_us += us;
    if (us > g_min.max_us) g_min.max_us = us;
    ++g_min.n;
}

#ifdef DM_TAKES_TEST
void takes_test_keys(bool (*fn)(int)) { g_kd = fn ? fn : kd_real; }
// A new launch: everything in memory forgotten (the files stay, for takes_init to read again).
void takes_test_restart() {
    g_cur = g_done[0] = g_done[1] = g_far = g_play = Drive{};
    g_rec        = Recorder{};
    g_tab        = TabState{};
    g_min        = Minute{};
    g_said_drove = false;
    g_serial     = 0;
    g_takes      = 0;
}
#endif

} // namespace dm
