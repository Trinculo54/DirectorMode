// Director Mode: the put-back ledger's offline fault-injection harness. Owner: spine (SPEC.txt sections 15 (a), 17).
// Ported from _scratch\director\restore\tests\restore_test.cpp: its 435 cases, with the same check after every case
// (every hold released, and the game equal to what it was before Director Mode opened, or, after a world change, the
// new world as it came), plus what 0.1.0 adds: the leave phases, Keep this scene, the settle step after a pause, the
// world check's new reads, last_why(), feature(h), the holds 0.1.0 never takes, and the speed rows refusing every
// change while the car moves (D3).
// Every case drives the fake game frame by frame through the real restore.cpp. Run: restore_test.exe [log file].
#include "director.hpp"
#include "fake_game.hpp"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <functional>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace fake;

namespace {

FakePlatform P;
FakeGame G(P);
dm::Config C;
FILE* g_out = nullptr;

struct Result {
    std::string name;
    std::string group;
    std::vector<std::string> fails;
    bool fault_reached = true;
};
std::vector<Result> g_results;
Result* g_cur = nullptr;

__attribute__((format(printf, 1, 2))) void fail(const char* fmt, ...) {
    char b[600];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (g_cur) g_cur->fails.emplace_back(b);
    if (g_out) std::fprintf(g_out, "  !! %s\n", b);
}
#define CHECK(cond, ...)                                                                                              \
    do {                                                                                                              \
        if (!(cond)) fail(__VA_ARGS__);                                                                               \
    } while (0)

std::string holds_text(uint32_t bits) {
    std::string s;
    for (int h = 0; h < dm::HOLD_COUNT; ++h)
        if (bits & (1u << h)) {
            if (!s.empty()) s += ", ";
            s += dm::hold_name(static_cast<dm::Hold>(h));
            s += " (state ";
            s += std::to_string(dm::state(static_cast<dm::Hold>(h)));
            s += ")";
        }
    return s.empty() ? "nothing" : s;
}
std::string stack_text(const std::deque<FEntry>& d) {
    std::string s;
    char b[40];
    for (const FEntry& e : d) {
        std::snprintf(b, sizeof b, "[%08X:%X]", e.owner, e.mask);
        s += b;
    }
    return s.empty() ? "[empty]" : s;
}

// The prototype's settings, with the 0.1.0 leave phases of no length: leave() then puts everything back at once, as
// the prototype's leave_ticks = 0 did, so its cases run unchanged. The leave group below uses the real phases.
dm::Config test_cfg() {
    dm::Config c;
    c.watchdog_thread  = false; // the cases poll the watchdog by hand, so its timing is exact
    c.quiet_frames     = 3;
    c.hook_quiet_ticks = 10;
    c.leave_ticks      = 0;
    c.tick_stale_ms    = 2000;
    c.emergency_ms     = 10000;
    c.release_wait_ms  = 0;
    c.countdown_mps    = -1.0f;
    c.resume_ease_ms   = 0;
    c.settle_ticks     = 30;
    c.pause_entry_ticks = 30;
    return c;
}
// 0.1.0's own leave (SPEC 3.6 and Config's defaults), in the cases' timing.
dm::Config leave_cfg() {
    dm::Config c       = test_cfg();
    c.release_wait_ms  = 2000;
    c.countdown_mps    = 8.33f;
    c.countdown_step_ms = 600;
    c.resume_ease_ms   = 1000;
    return c;
}

void begin(const std::string& group, const std::string& name) {
    g_results.push_back(Result{name, group, {}, true});
    g_cur = &g_results.back();
    if (g_out) std::fprintf(g_out, "== %s / %s\n", group.c_str(), name.c_str());
}
void end() {
    if (g_out && !g_cur->fault_reached) std::fprintf(g_out, "   (its fault or event point was never reached)\n");
    if (g_out) std::fprintf(g_out, "   %s\n", g_cur->fails.empty() ? "pass" : "FAIL");
    g_cur = nullptr;
}

void frames(int n, bool front = true) {
    for (int i = 0; i < n; ++i) G.frame(front, false);
}
void frames_polled(int n) { // frames with the watchdog polled after each (the tick may be blocked)
    for (int i = 0; i < n; ++i) {
        G.frame(true, false);
        dm::watchdog_poll();
    }
}

// A fresh fake and a fresh start. `pre` sets knobs between the reset and the start.
bool boot(const dm::Config& c, const std::function<void()>& pre = nullptr) {
    dm::shutdown();
    G.reset();
    P.reset();
    P.out = g_out;
    set_log_target(&P);
    C = c;
    if (pre) pre();
    const bool ok = dm::start(&P, &G, C);
    frames(2);
    return ok;
}

bool open_fully() {
    const bool o = dm::open();
    frames(3);
    return o && dm::mode() == dm::MODE_OPEN;
}

void take_levers() {
    dm::Take t{};
    dm::take_lever(dm::HOLD_TRAFFIC, t);
    dm::take_lever(dm::HOLD_LABELS, t);
    dm::take_lever(dm::HOLD_LINE, t);
    dm::Take w{};
    w.choice = 5; // a storm
    dm::take_lever(dm::HOLD_WEATHER, w);
    dm::Take tt{};
    tt.value  = 75600.0f; // 21:00
    tt.choice = 1;        // the clock stopped
    dm::take_lever(dm::HOLD_TIME, tt);
    dm::set_focus(4.0f, 2.8f); // SPEC 26: the camera's aperture on, so every case with levers has the focus held too
}

bool same3(const float* a, const float* b) { return a[0] == b[0] && a[1] == b[1] && a[2] == b[2]; }

// What an open Director Mode should look like in the fake.
void expect_open(const char* where) {
    CHECK(dm::mode() == dm::MODE_OPEN, "%s: mode %d, not open", where, dm::mode());
    if (C.freeze_on_open) CHECK(G.cur.gm->speed == 0.0f, "%s: the speed is %.2f, not frozen", where, G.cur.gm->speed);
    CHECK(G.ours_front_all(), "%s: Director Mode's entry isn't in front on c0-c7", where);
    CHECK(!G.car_controllable(), "%s: the pad still drives the car", where);
    CHECK(G.menus_work(), "%s: the menus' context is off (the pause menu couldn't open)", where);
    CHECK(same3(G.cache, G.dir), "%s: the camera isn't the director's", where);
    CHECK(!P.hud_shown(), "%s: the game's HUD isn't held", where);
}

struct VerifyOpts {
    bool expect_off  = false; // Director Mode refused to start
    bool kept        = false; // Keep this scene: the time of day and the weather stay as Director Mode set them
    float kept_tod   = 0;
    int kept_preset  = 0;
};

// The one check every case ends with.
void verify(const Snap& base, VerifyOpts o = {}) {
    frames(3); // the camera cache and the release frames settle (no retries are left to these frames)
    const uint32_t nf = dm::not_free();
    CHECK(nf == 0, "still held: %s", holds_text(nf).c_str());
    const int want_mode = o.expect_off ? dm::MODE_OFF : dm::MODE_IDLE;
    CHECK(dm::mode() == want_mode, "mode %d, expected %d", dm::mode(), want_mode);
    for (int i = 0; i < 9; ++i)
        CHECK(G.ctrl[i] == base.ctrl[i], "c%d's context stack is %s, was %s", i, stack_text(G.ctrl[i]).c_str(),
              stack_text(base.ctrl[i]).c_str());
    const Snap now   = G.snap();
    const Snap& want = now.world == base.world ? base : G.fresh[now.world - 1];
    const char* w    = now.world == base.world ? "before opening" : "as the new world came";
    CHECK(now.speed == want.speed, "the speed is %.2f, %s %.2f", now.speed, w, want.speed);
    CHECK(now.traffic == want.traffic && now.cars == want.cars, "traffic is mode %u with %d cars, %s mode %u with %d",
          now.traffic, now.cars, w, want.traffic, want.cars);
    if (o.kept) {
        CHECK(now.preset == o.kept_preset, "the kept weather is preset %d, not %d", now.preset, o.kept_preset);
        CHECK(now.tod == o.kept_tod && now.stopped == want.stopped,
              "the kept time is %.0f stopped %d, expected %.0f with the clock as it was (%d)", now.tod, now.stopped,
              o.kept_tod, want.stopped);
    } else {
        CHECK(now.preset == want.preset && now.frozen == want.frozen && now.rain == want.rain,
              "the weather is preset %d frozen %d, %s preset %d frozen %d", now.preset, now.frozen, w, want.preset,
              want.frozen);
        CHECK(now.tod == want.tod && now.stopped == want.stopped, "the time is %.0f stopped %d, %s %.0f stopped %d",
              now.tod, now.stopped, w, want.tod, want.stopped);
    }
    CHECK(now.labels == want.labels, "the name tags are %u, %s %u", now.labels, w, want.labels);
    CHECK(now.line == want.line, "the racing line is %d, %s %d", now.line, w, want.line);
    // SPEC 26: the render thread object outlives every world, so its four values are always the ones before opening.
    CHECK(now.dof_forced == base.dof_forced && now.dof_override == base.dof_override &&
              now.dof_focus == base.dof_focus && now.dof_aperture == base.dof_aperture,
          "the depth of field is forced %u, override %u, focus %.2f, aperture %.2f; before opening %u, %u, %.2f, %.2f",
          now.dof_forced, now.dof_override, now.dof_focus, now.dof_aperture, base.dof_forced, base.dof_override,
          base.dof_focus, base.dof_aperture);
    CHECK(G.dead_writes == 0, "%d writes to objects of a world that had gone", G.dead_writes);
    float gc[3];
    G.game_cam(gc);
    CHECK(same3(G.cache, gc), "the camera isn't the game's own");
    CHECK(P.hud_shown(), "the game's HUD is still held");
    CHECK(G.car_controllable() && G.menus_work(), "the pad doesn't drive the car, or the menus are off");
    CHECK(!dm::input_allowed(), "director input still counts");
    CHECK(!G.cur.gm->paused, "(harness) the case ended paused");
    CHECK(dm::leave_phase() == dm::LEAVE_NONE && dm::leave_countdown() == 0, "the leave phase is still %d",
          dm::leave_phase());
}

void run_other_thread(const std::function<void()>& fn) {
    std::thread t(fn);
    t.join();
}

// ---- the scenarios -----------------------------------------------------------------------------------------------

// Open, levers, a pause and back (B1's re-take), leave, and enough frames for every retry.
void scenario_full() {
    const Snap base = G.snap();
    dm::open();
    frames(3);
    take_levers();
    frames(2);
    G.set_paused(true);
    frames(2);
    G.set_paused(false);
    frames(4);
    dm::leave();
    frames(160);
    verify(base);
}

// ---- A: the basics ------------------------------------------------------------------------------------------------

void group_basics() {
    begin("basics", "open, levers, leave");
    CHECK(boot(test_cfg()), "start failed");
    {
        const Snap base = G.snap();
        CHECK(open_fully(), "didn't open");
        expect_open("open");
        take_levers();
        frames(2);
        CHECK(G.cur.spawn->mode == 0 && G.cur.labels->hidden == 1 && G.cur.line->mode == 2 && G.cur.wx->preset == 5 &&
                  G.cur.tod->t == 75600.0f,
              "the levers didn't all take");
        CHECK(dm::input_allowed(), "director input doesn't count while open");
        dm::leave();
        CHECK(P.logged("Putting everything back (you left Director Mode)."), "no header line");
        CHECK(P.logged("The pad drives the car again."), "no sentence for the pad");
        CHECK(P.logged("Everything is back."), "no summary line");
        verify(base);
    }
    end();

    begin("basics", "put_back twice");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        take_levers();
        CHECK(dm::put_back(dm::WHY_LEAVE), "the first put_back left something");
        const int lines = static_cast<int>(P.lines.size());
        CHECK(dm::put_back(dm::WHY_LEAVE), "the second put_back said something is owed");
        CHECK(static_cast<int>(P.lines.size()) == lines + 1 && P.lines.back().find("Nothing to put back") == 0,
              "the second put_back logged more than 'Nothing to put back'");
        verify(base);
    }
    end();

    // The prototype's "leave with a countdown" (leave_ticks 4): in 0.1.0 everything stays held while the leave input
    // is still down (SPEC 3.6 LEAVE_RELEASE), and goes once it's let go.
    begin("basics", "leave with a countdown (0.1.0: waiting for the leave input to be let go)");
    {
        dm::Config c      = test_cfg();
        c.release_wait_ms = 2000;
        boot(c);
        const Snap base = G.snap();
        open_fully();
        G.leave_held = true;
        dm::leave();
        CHECK(dm::mode() == dm::MODE_LEAVING, "not leaving");
        frames(2);
        CHECK(dm::mode() == dm::MODE_LEAVING && G.ours_front_all(), "the release wait ended early");
        G.leave_held = false;
        frames(3);
        CHECK(dm::mode() == dm::MODE_IDLE, "still not closed after the leave input was let go");
        verify(base);
    }
    end();

    begin("basics", "speed rows only at rest");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        CHECK(dm::change_speed(0.25f), "0.25 refused at rest");
        CHECK(G.cur.gm->speed == 0.25f, "the speed is %.2f", G.cur.gm->speed);
        G.cur.car->speed_mps = 5.0f;
        CHECK(!dm::change_speed(0.5f), "a speed row worked with the car moving");
        CHECK(G.cur.gm->speed == 0.25f, "the refused row changed the speed");
        G.cur.car->speed_mps = 0.0f;
        CHECK(dm::change_speed(0.0f), "0 refused");
        frames(3);
        CHECK(dm::mode() == dm::MODE_OPEN, "a speed row closed Director Mode");
        dm::leave();
        verify(base);
    }
    end();

    begin("basics", "speed rows with the car moving: every change refused (D3)");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        CHECK(dm::change_speed(0.5f), "0.5 refused at rest");
        G.cur.car->speed_mps = 5.0f;
        CHECK(!dm::change_speed(1.0f), "a faster speed worked with the car moving");
        CHECK(G.cur.gm->speed == 0.5f, "the refused row changed the speed to %.2f", G.cur.gm->speed);
        CHECK(!dm::change_speed(0.25f), "a slower speed worked with the car moving");
        CHECK(!dm::change_speed(0.0f), "Frozen worked with the car moving");
        CHECK(G.cur.gm->speed == 0.5f, "the speed is %.2f, not the 0.5 held", G.cur.gm->speed);
        CHECK(P.logged("The game speed rows work only while the car is at rest"), "no line saying why");
        frames(3);
        CHECK(dm::mode() == dm::MODE_OPEN, "a speed row closed Director Mode");
        G.cur.car->speed_mps = 0.0f;
        dm::leave();
        verify(base);
    }
    end();

    begin("basics", "a speed row's change faulting, then leave");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.pts.fault = Fault{F_TAKE + dm::HOLD_SPEED, 2, true, false}; // the change's store happened, then a fault
        dm::change_speed(0.25f);
        frames(2);
        dm::leave();
        frames(80);
        verify(base);
    }
    end();

    begin("basics", "the game's own entry over Director Mode's");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        for (int i = 0; i < 8; ++i) G.ctrl[i].push_front(FEntry{kOwnerGamePause, 0xC0}); // a cutscene, say
        frames(3);
        // A game owner on the stacks while open is the per-tick gate's "busy" (SPEC 9.2), one of the settle terms:
        // the mode waits pause_entry_ticks for a pause (B1's way in), then closes.
        CHECK(dm::mode() == dm::MODE_OPEN, "the game's entry closed it before the pause-entry wait was up");
        frames(C.pause_entry_ticks);
        CHECK(dm::mode() == dm::MODE_IDLE, "the game's entry over Director Mode's didn't close it");
        CHECK(P.logged("the free-roam check now says the game has control of the car, and the game didn't pause"),
              "no line naming the gate and the wait");
        dm::leave();
        frames(2);
        bool game_kept = true;
        for (int i = 0; i < 8; ++i)
            game_kept = game_kept && G.ctrl[i].size() == 2 && G.ctrl[i].front().owner == kOwnerGamePause;
        CHECK(game_kept, "the put-back took the game's own entry off (or left Director Mode's)");
        for (int i = 0; i < 8; ++i) G.ctrl[i].pop_front(); // the game pops its own
        verify(base);
    }
    end();

    begin("basics", "the game sets its own speed while open");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.cur.gm->speed = 1.0f; // GameManagerBase::Reset, a race start
        frames(3);
        CHECK(dm::mode() == dm::MODE_IDLE, "still open after the game took the speed");
        CHECK(P.logged("leaves it as it is") || P.logged("Nothing of Director Mode's was left on the world's speed"),
              "no line saying the speed was left as the game set it");
        verify(base);
    }
    end();
}

// ---- B: gates and refusals ---------------------------------------------------------------------------------------

void group_gates() {
    struct Gate {
        const char* name;
        std::function<void()> pre;
        const char* line;
    };
    const Gate gates[] = {
        {"API 8", [] { P.api = 8; }, "API 9"},
        {"playing online", [] { P.online = true; }, "offline play"},
        {"no game base", [] { P.base = 0; }, "isn't ready"},
        {"prepare faults", [] { G.pts.fault = Fault{F_PREPARE, 1, false, false}; }, "exception"},
        {"the pad's code doesn't match", [] { G.bad_code[dm::HOLD_MASK] = true; }, "input contexts"},
        {"the speed's code doesn't match", [] { G.bad_code[dm::HOLD_SPEED] = true; }, "game speed"},
    };
    for (const Gate& g : gates) {
        begin("gates", g.name);
        const bool ok   = boot(test_cfg(), g.pre);
        const Snap base = G.snap();
        CHECK(!ok, "started anyway");
        CHECK(P.logged(g.line), "no line naming why");
        CHECK(!P.any_hook_on(), "a hook is on");
        CHECK(!dm::open(), "opened anyway");
        frames(5);
        verify(base, VerifyOpts{true});
        end();
    }

    begin("gates", "a relocated game base starts (1.0: Proton and Wine map the game elsewhere)");
    CHECK(boot(test_cfg(), [] { P.base = 0x14690000ull; }), "refused a relocated base");
    CHECK(!P.logged("isn't mapped"), "said the game isn't mapped where it expects");
    end();

    struct Refusal {
        const char* name;
        std::function<void()> set, unset;
    };
    const Refusal refusals[] = {
        {"open while paused", [] { G.set_paused(true); frames(1); }, [] { G.set_paused(false); frames(4); }},
        {"open outside free roam", [] { G.free_roam = false; }, [] { G.free_roam = true; }},
        {"open in photo mode", [] { G.photo = true; }, [] { G.photo = false; }},
        {"open in a replay", [] { G.replay = true; }, [] { G.replay = false; }},
        {"open in the background", [] { frames(1, false); }, [] { frames(4); }},
        {"open just after unpausing", [] { G.set_paused(true); frames(1); G.set_paused(false); frames(1); },
         [] { frames(4); }},
        {"open with the camera module off", [] { G.working[dm::HOOK_CAMERA] = false; },
         [] { G.working[dm::HOOK_CAMERA] = true; }},
    };
    for (const Refusal& r : refusals) {
        begin("gates", r.name);
        boot(test_cfg());
        const Snap base = G.snap();
        r.set();
        CHECK(!dm::open(), "opened anyway");
        CHECK(dm::not_free() == 0, "a refused open left a hold");
        r.unset();
        verify(base);
        end();
    }

    begin("gates", "open while something is still owed");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        take_levers();
        G.pts.fault = Fault{F_GIVE + dm::HOLD_TRAFFIC, 1, false, true};
        dm::leave();
        frames(2);
        CHECK(dm::state(dm::HOLD_TRAFFIC) == dm::ST_OWED, "traffic isn't owed");
        CHECK(!dm::open(), "opened with traffic still owed");
        CHECK(P.logged("still giving back traffic"), "no line naming what is owed");
        G.pts.fault = Fault{};
        frames(80);
        verify(base);
    }
    end();
}

// ---- C: hooks ------------------------------------------------------------------------------------------------------

void group_hooks() {
    struct Ref {
        const char* name;
        uintptr_t rva;
        bool essential;
    };
    const Ref refs[] = {
        {"tick", RVA_TICK, true}, {"pad read", RVA_PAD, false}, {"camera", RVA_CAMERA, true}, {"replay rate", RVA_DVR, false}};
    for (const Ref& r : refs) {
        begin("hooks", std::string("refused at creation: ") + r.name);
        const bool ok   = boot(test_cfg(), [&] { P.refuse_rva = r.rva; });
        const Snap base = G.snap();
        CHECK(ok == !r.essential, "start said %d", ok);
        if (r.essential) {
            CHECK(!P.any_hook_on(), "a hook is on");
            CHECK(!dm::open(), "opened anyway");
            frames(3);
            verify(base, VerifyOpts{true});
        } else {
            CHECK(open_fully(), "didn't open without the optional hook");
            if (r.rva == RVA_DVR) {
                dm::Take t{};
                t.value = -0.5f;
                CHECK(!dm::take_lever(dm::HOLD_DVR, t), "the replay rate was taken with its hook refused");
            }
            take_levers();
            frames(2);
            dm::leave();
            verify(base);
        }
        end();
    }

    for (int k = 0; k < 4; ++k) {
        begin("hooks", "enable_hooks returns 0 with " + std::to_string(k) + " of 4 on");
        int frames_meanwhile = 0;
        const bool ok        = boot(test_cfg(), [&] {
            P.enable_fail_at = k;
            // The game keeps running while the hooks go on one by one: their detours run before the ready flag.
            P.during_enable = [&] {
                G.frame(true, false);
                ++frames_meanwhile;
            };
        });
        const Snap base      = G.snap();
        CHECK(!ok, "started anyway");
        CHECK(P.disable_calls >= 1, "disable_hooks(mod, NULL) wasn't called");
        CHECK(!P.any_hook_on(), "a hook is still on");
        CHECK(!dm::ready(), "the ready flag is set");
        CHECK(G.hb[dm::HOOK_PAD].load() == 0 && G.hb[dm::HOOK_CAMERA].load() == 0 && G.overrides == 0,
              "a detour acted before the ready flag (%d frames ran meanwhile)", frames_meanwhile);
        CHECK(!dm::open(), "opened anyway");
        frames(3);
        verify(base, VerifyOpts{true});
        end();
    }

    begin("hooks", "the pad read's hook stops while open");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        take_levers();
        P.set_hook(RVA_PAD, false);
        frames(C.hook_quiet_ticks + 2);
        CHECK(dm::mode() == dm::MODE_IDLE, "still open with the pad hook stopped");
        CHECK(P.logged("the pad read's hook has stopped running"), "no line naming the hook");
        verify(base);
    }
    end();

    begin("hooks", "the camera's hook stops while open");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        take_levers();
        P.set_hook(RVA_CAMERA, false);
        frames(C.hook_quiet_ticks + 2);
        CHECK(dm::mode() == dm::MODE_IDLE, "still open with the camera hook stopped");
        P.set_hook(RVA_CAMERA, true);
        verify(base);
    }
    end();

    begin("hooks", "the camera module switches itself off while open");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.working[dm::HOOK_CAMERA] = false;
        frames(2);
        CHECK(dm::mode() == dm::MODE_IDLE, "still open with the camera module off");
        G.working[dm::HOOK_CAMERA] = true;
        verify(base);
    }
    end();

    begin("hooks", "the camera hook never runs after opening");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        P.set_hook(RVA_CAMERA, false);
        dm::open();
        frames(C.hook_quiet_ticks + 3);
        CHECK(dm::mode() == dm::MODE_IDLE, "still opening");
        CHECK(G.cur.gm->speed == 1.0f && !G.ours_on_pad(), "the world froze or the pad went with no camera");
        P.set_hook(RVA_CAMERA, true);
        verify(base);
    }
    end();

    // The replay rate (allowed here only: RC1 doesn't open in a replay, and 0.1.0 doesn't make its hook).
    auto replay_cfg = [] {
        dm::Config c     = test_cfg();
        c.allow_replay   = true;
        c.freeze_on_open = false;
        return c;
    };
    const char* dvr_cases[] = {"leave",        "pause and back",         "its hook goes off", "its module switches off",
                               "world change", "the tick stops for 3 s", "leave while paused"};
    for (int i = 0; i < 7; ++i) {
        begin("hooks", std::string("replay rate: ") + dvr_cases[i]);
        boot(replay_cfg(), [] { G.replay = true; });
        frames(1);
        const Snap base = G.snap();
        CHECK(open_fully(), "didn't open in the replay");
        dm::Take t{};
        t.value = -0.5f;
        CHECK(dm::take_lever(dm::HOLD_DVR, t), "the rate wasn't taken");
        frames(2);
        CHECK(G.cur.gm->speed == -0.5f, "the replay runs at %.2f, not the director's -0.5", G.cur.gm->speed);
        switch (i) {
        case 0: dm::leave(); break;
        case 1:
            G.set_paused(true);
            frames(2);
            CHECK(dm::state(dm::HOLD_DVR) == dm::ST_FREE, "the rate wasn't given back for the pause");
            G.set_paused(false);
            frames(4);
            CHECK(G.cur.gm->speed == -0.5f, "the rate wasn't taken again after the pause");
            dm::leave();
            break;
        case 2:
            P.set_hook(RVA_DVR, false);
            frames(1);
            CHECK(G.cur.gm->speed == 1.0f, "the replay isn't at its own speed with the hook off");
            dm::leave();
            P.set_hook(RVA_DVR, true);
            break;
        case 3:
            G.working[dm::HOOK_DVR] = false;
            frames(2);
            CHECK(dm::state(dm::HOLD_DVR) == dm::ST_FREE, "the rate's entry wasn't cleared");
            dm::leave();
            G.working[dm::HOOK_DVR] = true;
            break;
        case 4:
            G.new_world();
            G.set_replay(false);
            frames(3);
            break;
        case 5:
            G.tick_blocked = true;
            frames_polled(190);
            CHECK(dm::state(dm::HOLD_DVR) == dm::ST_PLAIN, "the rate's entry wasn't made harmless from the watchdog");
            CHECK(G.cur.gm->speed == 1.0f, "the replay isn't at its own speed with the tick gone");
            G.tick_blocked = false;
            frames(4);
            break;
        default:
            G.set_paused(true);
            frames(2);
            CHECK(G.cur.gm->speed == 1.0f, "the paused replay kept the director's rate (nothing would turn it forwards)");
            dm::leave();
            G.set_paused(false);
            frames(2);
            break;
        }
        G.set_replay(false);
        frames(2);
        // The replay controls rewrote the speed every frame; with the replay gone it stays at their 1.0.
        verify(base);
        end();
    }
}

// ---- D: every game operation faulting in turn ------------------------------------------------------------------

void group_faults() {
    std::vector<int> ops  = {F_READ, F_HEARTBEAT, F_WORKING, F_HUD, F_CHECK + dm::HOLD_SPEED, F_CHECK + dm::HOLD_MASK};
    const dm::Hold held[] = {dm::HOLD_CAMERA, dm::HOLD_MASK, dm::HOLD_SPEED,   dm::HOLD_TRAFFIC,
                             dm::HOLD_LABELS, dm::HOLD_LINE, dm::HOLD_WEATHER, dm::HOLD_TIME, dm::HOLD_FOCUS};
    for (dm::Hold h : held) {
        ops.push_back(F_TAKE + h);
        ops.push_back(F_GIVE + h);
    }
    const int nths[] = {1, 2, 3, 5, 8};
    for (int op : ops)
        for (int nth : nths)
            for (int after = 0; after < 2; ++after) {
                if (after && (op == F_HUD || op == F_HEARTBEAT || op == F_WORKING)) continue; // no "after" point
                begin("faults", op_name(op) + " call " + std::to_string(nth) +
                                    (after ? ", after it changed the game" : ", before it changed anything"));
                boot(test_cfg());
                G.pts.fault = Fault{op, G.pts.calls[op] + nth, after != 0, false}; // counted from here
                scenario_full();
                g_cur->fault_reached = G.pts.raised > 0;
                end();
            }

    // Persistent faults: the step stays owed, everything else goes back, the log stays short; the pad is made harmless
    // by a plain write on the game thread after three tries (the speed is stored back: the next case).
    const dm::Hold stuck[] = {dm::HOLD_MASK, dm::HOLD_TRAFFIC, dm::HOLD_WEATHER, dm::HOLD_TIME, dm::HOLD_LABELS,
                              dm::HOLD_FOCUS};
    for (dm::Hold h : stuck) {
        begin("faults", std::string("give_back(") + dm::hold_name(h) + ") faults every time, then recovers");
        boot(test_cfg());
        const Snap base = G.snap();
        open_fully();
        take_levers();
        G.pts.fault = Fault{F_GIVE + h, 1, false, true};
        dm::leave();
        frames(300);
        const uint32_t nf = dm::not_free();
        CHECK(nf == (1u << h), "held after 300 frames: %s (expected only %s)", holds_text(nf).c_str(),
              dm::hold_name(h));
        if (h == dm::HOLD_MASK) {
            CHECK(dm::state(h) == dm::ST_PLAIN, "the pad's entry wasn't made harmless");
            CHECK(G.car_controllable(), "the pad doesn't drive the car while its give-back keeps failing");
        }
        const int lines = P.count_logged("still doesn't work after");
        CHECK(lines <= 12, "%d repeat lines in 300 frames", lines);
        G.pts.fault = Fault{};
        frames(150);
        verify(base);
        end();
    }
    // The speed: a persistently failing SetGameSpeed is replaced by the plain store on the game thread.
    begin("faults", "give_back(the world's speed) faults every time: the plain store on the game thread");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.pts.fault = Fault{F_GIVE + dm::HOLD_SPEED, 1, false, true};
        dm::leave();
        frames(20);
        CHECK(dm::state(dm::HOLD_SPEED) == dm::ST_FREE && G.cur.gm->speed == 1.0f,
              "the speed wasn't stored back on the game thread");
        G.pts.fault = Fault{};
        verify(base);
    }
    end();
}

// ---- E: the tick stopping ------------------------------------------------------------------------------------------

void group_tick() {
    for (int emergency = 0; emergency < 2; ++emergency) {
        begin("tick", std::string("the tick stops while open, then comes back") +
                          (emergency ? " (plain writes allowed elsewhere)" : ""));
        dm::Config c           = test_cfg();
        c.emergency_any_thread = emergency != 0;
        boot(c);
        const Snap base = G.snap();
        open_fully();
        take_levers();
        G.tick_blocked = true;
        frames_polled(130); // 2.08 s
        CHECK(dm::state(dm::HOLD_OPEN) == dm::ST_FREE && dm::state(dm::HOLD_CAMERA) == dm::ST_FREE &&
                  dm::state(dm::HOLD_HUD) == dm::ST_FREE,
              "after 2 s the camera, the HUD and the open state aren't back: %s", holds_text(dm::not_free()).c_str());
        float gc[3];
        G.game_cam(gc);
        CHECK(same3(G.cache, gc), "the camera isn't the game's own after 2 s");
        CHECK(P.hud_shown(), "the HUD isn't back after 2 s");
        CHECK(dm::state(dm::HOLD_MASK) == dm::ST_HELD && dm::state(dm::HOLD_SPEED) == dm::ST_HELD,
              "the pad or the speed were given back off the game thread before the emergency time");
        CHECK(!dm::input_allowed(), "director input counts with the tick gone");
        frames_polled(510); // 10.2 s in all
        if (emergency) {
            CHECK(dm::state(dm::HOLD_SPEED) == dm::ST_FREE && G.cur.gm->speed == 1.0f, "the speed wasn't stored back");
            CHECK(dm::state(dm::HOLD_MASK) == dm::ST_PLAIN && G.car_controllable(),
                  "the pad's entry wasn't made harmless");
        } else {
            CHECK(dm::state(dm::HOLD_MASK) == dm::ST_HELD && dm::state(dm::HOLD_SPEED) == dm::ST_HELD,
                  "the pad or the speed changed with plain writes not allowed");
            CHECK(P.logged("restart the game"), "no line telling the player what to do");
        }
        CHECK((dm::not_free() & (1u << dm::HOLD_TRAFFIC)) != 0, "traffic was given back off the game thread");
        G.tick_blocked = false;
        frames(4);
        CHECK(P.logged("Director Mode's frame is running again."), "no line when the tick came back");
        verify(base);
        end();
    }

    begin("tick", "the tick never comes back (plain writes allowed): what is left");
    {
        dm::Config c           = test_cfg();
        c.emergency_any_thread = true;
        boot(c);
        const Snap base = G.snap();
        open_fully();
        take_levers();
        G.tick_blocked = true;
        frames_polled(1200); // 19 s
        const uint32_t nf     = dm::not_free();
        const uint32_t levers = (1u << dm::HOLD_TRAFFIC) | (1u << dm::HOLD_LABELS) | (1u << dm::HOLD_LINE) |
                                (1u << dm::HOLD_WEATHER) | (1u << dm::HOLD_TIME);
        CHECK(nf == (levers | (1u << dm::HOLD_MASK)), "left held: %s (expected the levers and the harmless mask)",
              holds_text(nf).c_str());
        CHECK(G.car_controllable() && G.cur.gm->speed == 1.0f && P.hud_shown(),
              "the car, the speed or the HUD aren't the player's");
        CHECK(P.lapses == 0, "the HUD came back by the lease, not by the watchdog");
        // Clean up for the harness only: in the game nothing would put the levers back until a restart.
        G.tick_blocked = false;
        frames(4);
        verify(base);
    }
    end();

    begin("tick", "the real watchdog thread");
    {
        dm::Config c         = test_cfg();
        c.watchdog_thread    = true;
        c.watchdog_period_ms = 10;
        boot(c);
        const Snap base = G.snap();
        open_fully();
        G.tick_blocked = true;
        P.clock.fetch_add(2500);
        bool released = false;
        for (int i = 0; i < 100 && !released; ++i) {
            Sleep(10);
            released = dm::state(dm::HOLD_CAMERA) == dm::ST_FREE && dm::state(dm::HOLD_HUD) == dm::ST_FREE;
        }
        CHECK(released, "the watchdog thread didn't give back the camera and the HUD within 1 s");
        G.tick_blocked = false;
        frames(4);
        verify(base);
        dm::shutdown();
    }
    end();

    // Every game op is guarded inside the module; the platform's clock isn't, so a fault there reaches tick_guarded's
    // own guard, which puts everything back.
    begin("tick", "the tick's own work faults (the platform's clock, read unguarded inside it)");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        take_levers();
        frames(1);
        P.now_point = true;
        G.pts.fault = Fault{F_NOW, G.pts.calls[F_NOW] + 1, false, false};
        frames(1);
        P.now_point = false;
        CHECK(G.pts.raised == 1, "the fault wasn't raised");
        CHECK(P.logged("Director Mode's frame work failed"), "no line for the caught fault");
        CHECK(dm::mode() == dm::MODE_IDLE, "still open after a fault in its frame work");
        frames(40);
        verify(base);
    }
    end();
}

// ---- F: pause, world change and leave at every point ---------------------------------------------------------------

enum Pt { PT_OPEN_CALL, PT_PHASE1, PT_PHASE2, PT_OPEN, PT_LEVERS, PT_LEAVING, PT_AWAY, PT_OWED, PT_COUNT };
const char* const kPt[PT_COUNT] = {"right after open()", "opening, first frame", "opening, second frame",
                                   "open",               "open with levers",     "leaving (countdown)",
                                   "paused (away)",      "closed, traffic still owed"};
enum Ev {
    EV_PAUSE_SAME,
    EV_PAUSE_WORLD,
    EV_PAUSE_MOVE,
    EV_PAUSE_PHOTO,
    EV_WORLD,
    EV_LEAVE,
    EV_PAGE,
    EV_KEY_THREAD,
    EV_KEY_TICK,
    EV_UNFOCUS,
    EV_GAME_SPEED,
    EV_TICK_STOP,
    EV_COUNT
};
const char* const kEv[EV_COUNT] = {"pause and back, same world",
                                   "pause, world change, back",
                                   "pause, car moved 1 m, back",
                                   "pause, photo mode, back",
                                   "world change",
                                   "leave",
                                   "Put everything back now (page, UI thread)",
                                   "Ctrl+Backspace (hotkey thread, tick looks stale)",
                                   "Ctrl+Backspace (seen by the tick)",
                                   "Alt-Tab (background and pause), back",
                                   "the game sets its own speed",
                                   "the tick stops for 3 s"};

void reach(Pt p) {
    switch (p) {
    case PT_OPEN_CALL: dm::open(); break;
    case PT_PHASE1:
        dm::open();
        frames(1);
        break;
    case PT_PHASE2:
        dm::open();
        frames(2);
        break;
    case PT_OPEN: open_fully(); break;
    case PT_LEVERS:
        open_fully();
        take_levers();
        break;
    case PT_LEAVING: // 0.1.0: the leave input still held, so everything is still held (SPEC 3.6 LEAVE_RELEASE)
        open_fully();
        take_levers();
        G.leave_held = true;
        dm::leave();
        frames(1);
        break;
    case PT_AWAY:
        open_fully();
        take_levers();
        G.set_paused(true);
        frames(2);
        break;
    default:
        open_fully();
        take_levers();
        G.pts.fault = Fault{F_GIVE + dm::HOLD_TRAFFIC, 1, false, true};
        dm::leave();
        frames(3);
        break;
    }
}

bool was_open(Pt p) { return p == PT_OPEN || p == PT_LEVERS || p == PT_AWAY; }

void event(Pt p, Ev e, const Snap& base) {
    const bool paused = G.cur.gm->paused;
    switch (e) {
    case EV_PAUSE_SAME:
        if (!paused) G.set_paused(true);
        frames(3);
        if (was_open(p)) {
            CHECK(dm::mode() == dm::MODE_AWAY, "not away while paused (mode %d)", dm::mode());
            CHECK(G.cur.gm->speed == base.speed && !G.ours_on_pad(), "the speed or the pad weren't handed back");
            float gc[3];
            G.game_cam(gc);
            CHECK(same3(G.cache, gc), "the camera wasn't handed back for the pause");
        }
        G.set_paused(false);
        frames(4);
        if (was_open(p)) expect_open("after the pause");
        break;
    case EV_PAUSE_WORLD:
    case EV_PAUSE_MOVE:
    case EV_PAUSE_PHOTO:
        if (!paused) G.set_paused(true);
        frames(2);
        if (e == EV_PAUSE_WORLD) G.new_world();
        else if (e == EV_PAUSE_MOVE) G.cur.car->pos[0] += 1.0f;
        else G.photo = true;
        frames(2);
        G.set_paused(false);
        frames(4);
        if (was_open(p)) {
            CHECK(dm::mode() == dm::MODE_IDLE, "still open after the world changed");
            CHECK(std::strcmp(dm::last_notice(), "Director Mode closed: the world changed. Your work is kept.") == 0,
                  "the closing message is \"%s\"", dm::last_notice());
        }
        G.photo = false;
        break;
    case EV_WORLD:
        G.new_world(); // the old world's objects are gone; nothing may be written to them
        if (paused) G.set_paused(false);
        frames(4);
        CHECK(dm::mode() == dm::MODE_IDLE, "still open after a world change");
        break;
    case EV_LEAVE:
        dm::leave();
        if (paused) G.set_paused(false);
        frames(8);
        break;
    case EV_PAGE:
        run_other_thread([] { dm::request_put_back(dm::WHY_PAGE, true); });
        frames(2);
        if (paused) G.set_paused(false);
        frames(2);
        CHECK(dm::mode() == dm::MODE_IDLE, "the page's request didn't close Director Mode");
        break;
    case EV_KEY_THREAD:
        P.clock.fetch_add(3000);
        run_other_thread([] { dm::request_put_back(dm::WHY_KEY, false); });
        frames(2);
        if (paused) G.set_paused(false);
        frames(2);
        CHECK(dm::mode() == dm::MODE_IDLE, "the hotkey didn't close Director Mode");
        break;
    case EV_KEY_TICK:
        G.frame(true, true);
        frames(1);
        if (paused) G.set_paused(false);
        frames(2);
        CHECK(dm::mode() == dm::MODE_IDLE, "Ctrl+Backspace didn't close Director Mode");
        break;
    case EV_UNFOCUS:
        frames(2, false);
        if (!paused) G.set_paused(true); // the game pauses itself when it loses focus
        frames(3, false);
        G.set_paused(false);
        frames(1, true);
        CHECK(!dm::input_allowed(), "director input counted on the frame the game came back");
        frames(5);
        if (was_open(p)) expect_open("after Alt-Tab");
        break;
    case EV_GAME_SPEED:
        if (paused) G.set_paused(false);
        frames(1);
        G.cur.gm->speed = 1.0f;
        frames(3);
        break;
    default:
        G.tick_blocked = true;
        frames_polled(190); // 3 s
        G.tick_blocked = false;
        if (paused) G.set_paused(false);
        frames(4);
        break;
    }
}

void group_points() {
    for (int p = 0; p < PT_COUNT; ++p)
        for (int e = 0; e < EV_COUNT; ++e) {
            begin("points", std::string(kPt[p]) + ": " + kEv[e]);
            dm::Config c = test_cfg();
            if (p == PT_LEAVING) c.release_wait_ms = 2000;
            boot(c);
            const Snap base = G.snap();
            reach(static_cast<Pt>(p));
            event(static_cast<Pt>(p), static_cast<Ev>(e), base);
            // Close what is still open, and let an owed step finish.
            G.leave_held = false;
            if (G.cur.gm->paused) G.set_paused(false);
            frames(2);
            if (dm::mode() != dm::MODE_IDLE) dm::leave();
            frames(10);
            G.pts.fault = Fault{};
            frames(160);
            verify(base);
            end();
        }
}

// ---- G: requests from another thread -----------------------------------------------------------------------------

void group_threads() {
    // A request from another thread at each operation, while the game thread is inside it.
    std::vector<int> ops  = {F_READ, F_HUD, F_CHECK + dm::HOLD_SPEED, F_CHECK + dm::HOLD_MASK};
    const dm::Hold held[] = {dm::HOLD_CAMERA, dm::HOLD_MASK, dm::HOLD_SPEED,   dm::HOLD_TRAFFIC,
                             dm::HOLD_LABELS, dm::HOLD_LINE, dm::HOLD_WEATHER, dm::HOLD_TIME, dm::HOLD_FOCUS};
    for (dm::Hold h : held) {
        ops.push_back(F_TAKE + h);
        ops.push_back(F_GIVE + h);
    }
    for (int op : ops)
        for (int nth = 1; nth <= 2; ++nth)
            for (int stale = 0; stale < 2; ++stale) {
                begin("threads", "a request from another thread inside " + op_name(op) + " call " +
                                     std::to_string(nth) + (stale ? " (the tick looks stale)" : ""));
                boot(test_cfg());
                G.pts.event = Event{op, G.pts.calls[op] + nth, [stale] {
                                        if (stale) P.clock.fetch_add(3000);
                                        run_other_thread([] { dm::request_put_back(dm::WHY_KEY, false); });
                                    }};
                scenario_full();
                g_cur->fault_reached = G.pts.event_done;
                end();
            }

    // Stress: another thread hammers every any-thread entry point while the game thread opens, pauses, takes levers
    // and leaves over and over. Checked at every quiet point and at the end.
    begin("threads", "stress: requests and watchdog polls from another thread during 300 cycles");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        std::atomic<bool> stop{false};
        std::atomic<int> calls{0};
        std::thread other([&] {
            std::mt19937 rng(12345);
            while (!stop.load()) {
                const int r = static_cast<int>(rng() % 100);
                if (r < 30) dm::request_put_back(dm::WHY_PAGE, true);
                else if (r < 45) dm::request_put_back(dm::WHY_KEY, false);
                else if (r < 60) {
                    P.clock.fetch_add(2100); // the tick looks stale until its next frame
                    dm::request_put_back(dm::WHY_KEY, false);
                } else if (r < 70) dm::watchdog_poll();
                calls.fetch_add(1);
                if (rng() % 4 == 0) std::this_thread::yield();
                else Sleep(0);
            }
        });
        std::mt19937 rng(777);
        int violations = 0;
        for (int cycle = 0; cycle < 300; ++cycle) {
            dm::open();
            frames(1 + static_cast<int>(rng() % 4));
            if (rng() % 2) take_levers();
            frames(static_cast<int>(rng() % 3));
            if (rng() % 3 == 0) {
                G.set_paused(true);
                frames(1 + static_cast<int>(rng() % 3));
                G.set_paused(false);
            }
            frames(static_cast<int>(rng() % 3));
            dm::leave();
            frames(3);
            // Quiet point: whatever the other thread did, nothing may be left held once the frames have run, and the
            // world must be as it was.
            for (int i = 0; i < 100 && dm::not_free(); ++i) frames(1);
            const Snap s = G.snap();
            bool same    = s.speed == base.speed && s.traffic == base.traffic && s.labels == base.labels &&
                        s.line == base.line && s.preset == base.preset && s.tod == base.tod && !G.ours_on_pad() &&
                        s.dof_forced == base.dof_forced && s.dof_override == base.dof_override &&
                        s.dof_focus == base.dof_focus && s.dof_aperture == base.dof_aperture;
            if (dm::not_free() || !same) {
                if (violations < 5)
                    fail("cycle %d: held %s, world as before: %d", cycle, holds_text(dm::not_free()).c_str(), same);
                ++violations;
            }
        }
        stop.store(true);
        other.join();
        CHECK(violations == 0, "%d cycles ended with something held or changed", violations);
        if (g_out) std::fprintf(g_out, "   (the other thread made %d calls)\n", calls.load());
        frames(3);
        verify(base);
    }
    end();
}

// ---- H: the input gate ---------------------------------------------------------------------------------------------

void group_input() {
    begin("input", "paused, background, and the quiet frames after each");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        CHECK(dm::input_allowed(), "input doesn't count while open");
        G.set_paused(true);
        frames(1);
        CHECK(!dm::input_allowed(), "input counts while paused");
        G.set_paused(false);
        frames(1);
        CHECK(!dm::input_allowed(), "input counts on the first frame after unpausing");
        frames(C.quiet_frames - 2);
        CHECK(!dm::input_allowed(), "input counts before the quiet frames are over");
        frames(2);
        CHECK(dm::input_allowed(), "input still doesn't count after the quiet frames");
        frames(1, false);
        CHECK(!dm::input_allowed(), "input counts in the background");
        frames(1, true);
        CHECK(!dm::input_allowed(), "input counts on the first frame back in front");
        frames(C.quiet_frames);
        CHECK(dm::input_allowed(), "input doesn't count after coming back in front");
        run_other_thread([] { dm::request_put_back(dm::WHY_PAGE, true); });
        CHECK(!dm::input_allowed(), "input counts with a put-back request waiting");
        frames(1);
        verify(base);
    }
    end();

    begin("input", "the open chord's gate");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        CHECK(dm::open_allowed(), "the chord doesn't count while idle");
        G.set_paused(true);
        frames(1);
        CHECK(!dm::open_allowed(), "the chord counts while paused");
        G.set_paused(false);
        frames(1);
        CHECK(!dm::open_allowed(), "the chord counts right after unpausing");
        frames(C.quiet_frames);
        CHECK(dm::open_allowed(), "the chord doesn't count after the quiet frames");
        verify(base);
    }
    end();
}

// =====================================================================================================================
// 0.1.0's additions (SPEC 15 (a))
// =====================================================================================================================

double smooth(double u) {
    u = u < 0 ? 0 : u > 1 ? 1 : u;
    return u * u * (3.0 - 2.0 * u);
}

// ---- I: the leave phases (SPEC 3.6) ---------------------------------------------------------------------------------

void group_leave() {
    begin("leave", "the release wait: everything stays held while the leave input is down");
    boot(leave_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        take_levers();
        G.leave_held = true;
        dm::leave();
        frames(20);
        CHECK(dm::mode() == dm::MODE_LEAVING && dm::leave_phase() == dm::LEAVE_RELEASE, "not waiting (phase %d)",
              dm::leave_phase());
        CHECK(G.ours_front_all() && G.cur.gm->speed == 0.0f && same3(G.cache, G.dir) && !P.hud_shown(),
              "something went back while the leave input was still down");
        CHECK(G.cur.spawn->mode == 0, "traffic came back during the release wait");
        G.leave_held = false;
        frames(1);
        CHECK(dm::leave_phase() == dm::LEAVE_EASE, "the hand-over didn't follow the release (phase %d)",
              dm::leave_phase());
        CHECK(!G.ours_on_pad() && G.cur.spawn->mode == 3 && P.hud_shown(), "the hand-over didn't give the pad, "
                                                                          "traffic and the HUD back");
        frames(70);
        verify(base);
    }
    end();

    begin("leave", "the release wait's 2 s cut-off");
    boot(leave_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.leave_held = true;
        dm::leave();
        frames(120); // 1.92 s
        CHECK(dm::leave_phase() == dm::LEAVE_RELEASE, "the release wait ended before 2 s (phase %d)", dm::leave_phase());
        frames(10);
        CHECK(dm::leave_phase() != dm::LEAVE_RELEASE, "the release wait didn't end after 2 s");
        CHECK(P.logged("still held after 2.0 s"), "no line saying it left anyway");
        frames(70);
        G.leave_held = false;
        verify(base);
    }
    end();

    begin("leave", "the hand-over's order: the pad, the camera, the levers, the HUD; then the speed");
    boot(leave_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        take_levers();
        const int from = static_cast<int>(P.lines.size());
        dm::leave();
        CHECK(dm::leave_phase() == dm::LEAVE_RELEASE && G.ours_front_all(),
              "the hand-over didn't wait for a tick to say the leave input is up");
        frames(1);
        CHECK(dm::mode() == dm::MODE_LEAVING && dm::leave_phase() == dm::LEAVE_EASE, "not easing (phase %d)",
              dm::leave_phase());
        CHECK(dm::state(dm::HOLD_SPEED) == dm::ST_HELD && dm::state(dm::HOLD_OPEN) == dm::ST_HELD,
              "the speed or the open state went at the hand-over");
        CHECK(!G.ours_on_pad(), "the pad isn't back at the hand-over");
        const char* order[] = {"The pad drives the car again.", "The depth of field is the game's own again.",
                               "The camera is the game's own again.",
                               "Traffic is back as it was.",    "The weather is back as it was.",
                               "The time of day is back as it was.", "The game's HUD is back."};
        int last = from - 1;
        for (const char* s : order) {
            const int at = P.first_logged(s);
            CHECK(at > last, "\"%s\" isn't in its place (line %d, after %d)", s, at, last);
            if (at > last) last = at;
        }
        CHECK(P.first_logged("The world runs at its own speed again.") < 0, "the speed went back at the hand-over");
        frames(70);
        CHECK(P.first_logged("The world runs at its own speed again.") > last, "the speed didn't go back last");
        verify(base);
    }
    end();

    for (int fast = 0; fast < 2; ++fast) {
        begin("leave", fast ? "the countdown at 72 km/h: 3, 2, 1, the world still frozen"
                            : "no countdown at 18 km/h (under 30)");
        boot(leave_cfg());
        const Snap base = G.snap();
        G.cur.car->speed_mps = fast ? 20.0f : 5.0f;
        open_fully();
        dm::leave();
        frames(1);
        if (fast) {
            CHECK(dm::leave_phase() == dm::LEAVE_COUNTDOWN && dm::leave_countdown() == 3, "no 3 (phase %d, count %d)",
                  dm::leave_phase(), dm::leave_countdown());
            CHECK(!G.ours_on_pad() && G.cur.gm->speed == 0.0f, "the pad isn't back, or the world isn't frozen");
            frames(38); // 608 ms
            CHECK(dm::leave_countdown() == 2 && G.cur.gm->speed == 0.0f, "no 2 after 0.6 s (count %d)",
                  dm::leave_countdown());
            frames(38);
            CHECK(dm::leave_countdown() == 1 && G.cur.gm->speed == 0.0f, "no 1 after 1.2 s (count %d)",
                  dm::leave_countdown());
            frames(38);
            CHECK(dm::leave_phase() == dm::LEAVE_EASE && dm::leave_countdown() == 0, "no ease after 1.8 s (phase %d)",
                  dm::leave_phase());
        } else
            CHECK(dm::leave_phase() == dm::LEAVE_EASE && dm::leave_countdown() == 0, "a countdown at 18 km/h");
        frames(70);
        G.cur.car->speed_mps = 0;
        verify(base);
        end();
    }

    begin("leave", "the ease's values, each tick, on real time");
    boot(leave_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        dm::leave();
        frames(1); // the hand-over, and the ease's first value (0) on the same tick
        const uint64_t t0 = P.clock.load();
        CHECK(dm::leave_phase() == dm::LEAVE_EASE && G.cur.gm->speed == 0.0f, "the ease didn't start from 0");
        bool ok = true, mono = true;
        float last = 0;
        int k      = 0;
        for (; k < 80 && dm::mode() == dm::MODE_LEAVING; ++k) {
            G.frame(true, false);
            const uint64_t el = P.clock.load() - t0;
            if (dm::mode() != dm::MODE_LEAVING) break;
            const float want = static_cast<float>(smooth(static_cast<double>(el) / 1000.0));
            if (std::fabs(G.cur.gm->speed - want) > 1e-6f) {
                if (ok) fail("tick %d (%llu ms): speed %.6f, expected %.6f", k, static_cast<unsigned long long>(el),
                             G.cur.gm->speed, want);
                ok = false;
            }
            if (G.cur.gm->speed < last) mono = false;
            last = G.cur.gm->speed;
        }
        CHECK(mono, "the ease went back down");
        CHECK(dm::mode() == dm::MODE_IDLE && G.cur.gm->speed == 1.0f, "the ease didn't end at full speed");
        CHECK(k >= 61 && k <= 64, "the ease took %d ticks, not about 62", k);
        verify(base);
    }
    end();

    begin("leave", "the ease's 0 ms form: the speed back at once");
    {
        dm::Config c     = leave_cfg();
        c.resume_ease_ms = 0;
        boot(c);
        const Snap base = G.snap();
        open_fully();
        dm::leave();
        frames(1);
        CHECK(dm::mode() == dm::MODE_IDLE && G.cur.gm->speed == 1.0f, "not back at once (mode %d, speed %.2f)",
              dm::mode(), G.cur.gm->speed);
        verify(base);
    }
    end();

    // Every event of the points list during each phase that lasts.
    const char* const kPh[] = {"release wait", "countdown", "ease"};
    for (int ph = 0; ph < 3; ++ph)
        for (int e = 0; e < EV_COUNT; ++e) {
            begin("leave", std::string("during the ") + kPh[ph] + ": " + kEv[e]);
            boot(leave_cfg());
            const Snap base = G.snap();
            open_fully();
            take_levers();
            if (ph == 0) G.leave_held = true;
            if (ph == 1) G.cur.car->speed_mps = 20.0f;
            dm::leave();
            frames(ph == 2 ? 10 : 3);
            const int want = ph == 0 ? dm::LEAVE_RELEASE : ph == 1 ? dm::LEAVE_COUNTDOWN : dm::LEAVE_EASE;
            CHECK(dm::leave_phase() == want, "not in the %s (phase %d)", kPh[ph], dm::leave_phase());
            event(PT_LEAVING, static_cast<Ev>(e), base);
            G.leave_held         = false;
            G.cur.car->speed_mps = 0;
            if (G.cur.gm->paused) G.set_paused(false);
            frames(2);
            if (dm::mode() != dm::MODE_IDLE) dm::leave();
            frames(200);
            verify(base);
            end();
        }

    begin("leave", "Keep this scene: the time and the weather stay, traffic comes back");
    boot(leave_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        take_levers();
        dm::set_keep_scene(true);
        dm::leave();
        frames(1);
        CHECK(G.cur.tod->t == 75600.0f && !G.cur.tod->stopped, "the time isn't kept with its clock running");
        CHECK(G.cur.wx->preset == 5, "the weather isn't kept");
        CHECK(G.cur.spawn->mode == 3 && G.cur.spawn->cars == 20, "traffic didn't come back");
        CHECK(P.logged("The time of day stays as you set it"), "no line for the kept time");
        frames(70);
        VerifyOpts o;
        o.kept        = true;
        o.kept_tod    = 75600.0f;
        o.kept_preset = 5;
        verify(base, o);
    }
    end();

    struct Other {
        const char* name;
        std::function<void()> go;
    };
    const Other others[] = {
        {"the world changed", [] { G.cur.gm->speed = 1.0f; frames(3); }},
        {"Put everything back now", [] { run_other_thread([] { dm::request_put_back(dm::WHY_PAGE, true); }); frames(2); }},
        {"Ctrl+Backspace", [] { G.frame(true, true); frames(1); }},
        {"a hook stopped", [] { G.working[dm::HOOK_CAMERA] = false; frames(2); G.working[dm::HOOK_CAMERA] = true; }},
        {"a pause during the leave's release wait", [] {
             G.leave_held = true;
             dm::leave();
             G.set_paused(true);
             frames(2);
             G.set_paused(false);
             G.leave_held = false;
             frames(2);
         }},
        {"its own frame work failed", [] {
             P.now_point = true;
             G.pts.fault = Fault{F_NOW, G.pts.calls[F_NOW] + 1, false, false};
             frames(1);
             P.now_point = false;
             frames(2);
         }},
    };
    for (const Other& o : others) {
        begin("leave", std::string("Keep this scene is ignored when ") + o.name);
        boot(leave_cfg());
        const Snap base = G.snap();
        open_fully();
        take_levers();
        dm::set_keep_scene(true);
        o.go();
        frames(80);
        CHECK(dm::mode() == dm::MODE_IDLE, "still open");
        verify(base); // everything as it was: nothing kept
        end();
    }
}

// ---- J: the settle step after a pause (SPEC 3.5, GATE part 4 B) ---------------------------------------------------

void group_settle() {
    begin("settle", "settled at once: open again on the first unpaused tick");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.set_paused(true);
        frames(2);
        G.set_paused(false);
        frames(1);
        CHECK(dm::mode() == dm::MODE_OPEN, "not open on the first unpaused tick (mode %d)", dm::mode());
        CHECK(P.logged("The game settled 0 ticks after it carried on."), "no settle line");
        frames(3);
        expect_open("settled at once");
        dm::leave();
        verify(base);
    }
    end();

    // Start > Resume with game control still held for two frames (GATE U8): the per-tick gate says busy then, which
    // the re-take must wait out rather than close on.
    begin("settle", "game control held for 2 ticks after Resume, then re-taken");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.unsettle_ticks = 2;
        G.set_paused(true);
        frames(2);
        G.set_paused(false);
        frames(1);
        CHECK(dm::mode() == dm::MODE_AWAY, "not waiting for game control to go (mode %d)", dm::mode());
        CHECK(!P.logged("the free-roam check now says"), "the settle terms closed the re-take");
        frames(3);
        CHECK(P.logged("The game settled 2 ticks after it carried on."), "no settle line with 2 ticks");
        expect_open("after game control went");
        dm::leave();
        verify(base);
    }
    end();

    begin("settle", "the game's own pad entry left on for 2 ticks after Resume, then re-taken");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.set_paused(true);
        frames(2);
        G.cur.gm->paused = false; // the pause flag goes a frame or two before the pause flow's entry
        frames(2);
        CHECK(dm::mode() == dm::MODE_AWAY, "not waiting for the game's entry to go (mode %d)", dm::mode());
        G.cur.gm->paused = true;
        G.set_paused(false);
        frames(2);
        expect_open("after the game's entry went");
        dm::leave();
        verify(base);
    }
    end();

    begin("settle", "a verdict that isn't a settle term while settling still closes");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.unsettle_ticks = 10;
        G.set_paused(true);
        frames(2);
        G.set_paused(false);
        frames(2);
        CHECK(dm::mode() == dm::MODE_AWAY, "not settling (mode %d)", dm::mode());
        G.gate = dm::REFUSE_EVENT;
        frames(2);
        CHECK(dm::mode() == dm::MODE_IDLE, "an event's verdict didn't close the settle step (mode %d)", dm::mode());
        CHECK(P.logged("the free-roam check now says an event"), "no line naming the verdict");
        CHECK(dm::last_why() == dm::WHY_WORLD, "last_why is %d", dm::last_why());
        G.gate          = dm::REFUSE_NONE;
        G.unsettle_left = 0;
        verify(base);
    }
    end();

    begin("settle", "settled after 5 ticks: the speed and the camera at once, the pad after");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.unsettle_ticks = 5;
        G.set_paused(true);
        frames(2);
        G.set_paused(false);
        frames(1);
        CHECK(dm::mode() == dm::MODE_AWAY, "not waiting for the game to settle (mode %d)", dm::mode());
        CHECK(G.cur.gm->speed == 0.0f, "the world isn't frozen again on the first unpaused tick");
        frames(1);
        CHECK(same3(G.cache, G.dir), "the camera isn't the director's while settling");
        CHECK(!G.ours_on_pad(), "the pad mask went on before the game settled");
        CHECK(!dm::input_allowed(), "input counts while settling");
        frames(3);
        CHECK(dm::mode() == dm::MODE_AWAY, "open before the game settled");
        frames(2);
        CHECK(dm::mode() == dm::MODE_OPEN, "not open after the game settled (mode %d)", dm::mode());
        CHECK(P.logged("The game settled 5 ticks after it carried on."), "no settle line with 5 ticks");
        expect_open("settled after 5 ticks");
        dm::leave();
        verify(base);
    }
    end();

    begin("settle", "never settled: closes after 30 ticks");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.unsettle_ticks = -1;
        G.set_paused(true);
        frames(2);
        G.set_paused(false);
        frames(30);
        CHECK(dm::mode() == dm::MODE_AWAY, "closed before 30 ticks (mode %d)", dm::mode());
        frames(2);
        CHECK(dm::mode() == dm::MODE_IDLE, "still waiting after 30 ticks");
        CHECK(std::strcmp(dm::last_notice(), "Director Mode closed: the world changed. Your work is kept.") == 0,
              "the closing message is \"%s\"", dm::last_notice());
        CHECK(dm::last_why() == dm::WHY_WORLD, "last_why is %d", dm::last_why());
        G.unsettle_left = 0;
        verify(base);
    }
    end();

    begin("settle", "paused again while settling, then settled");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.unsettle_ticks = 10;
        G.set_paused(true);
        frames(2);
        G.set_paused(false);
        frames(3);
        G.set_paused(true);
        frames(2);
        CHECK(dm::mode() == dm::MODE_AWAY && G.cur.gm->speed == base.speed, "the speed wasn't handed back again");
        G.unsettle_ticks = 0;
        G.set_paused(false);
        frames(2);
        expect_open("after the second pause");
        dm::leave();
        verify(base);
    }
    end();
}

// ---- J2: the way into a pause (B1; the dry run's trace, 4 November) ------------------------------------------------
// Start takes game control a tick or two before the pause flag (gm+0x28) shows. In the fake, unsettle_left > 0 or
// -1 is game control held while unpaused: the per-tick gate says busy, the re-take's verdict doesn't.

void group_entry() {
    begin("entry", "Start: game control a tick before the pause flag, then a re-take");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.unsettle_left = -1; // game control held
        frames(1);
        CHECK(dm::mode() == dm::MODE_OPEN, "game control alone closed the mode (mode %d)", dm::mode());
        CHECK(!P.logged("Director Mode closes"), "a close line before the pause");
        G.set_paused(true);
        frames(2);
        CHECK(dm::mode() == dm::MODE_AWAY, "not handed back for the pause (mode %d)", dm::mode());
        CHECK(P.logged("The game paused 1 tick after it took control of the car."), "no line with the 1 tick");
        CHECK(P.logged("The game paused, so Director Mode gives the camera"), "no hand-back line");
        CHECK(G.cur.gm->speed == base.speed, "the speed wasn't handed back for the pause");
        G.set_paused(false); // unsettle_ticks 0: game control goes with the pause
        frames(2);
        expect_open("after the pause");
        CHECK(!P.logged("the world changed") && !P.logged("closes"), "it closed somewhere on the way");
        dm::leave();
        verify(base);
    }
    end();

    begin("entry", "game control held 3 ticks, then the pause, then held 2 ticks after Resume");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.unsettle_left = -1;
        frames(3);
        CHECK(dm::mode() == dm::MODE_OPEN, "closed while waiting (mode %d)", dm::mode());
        G.unsettle_ticks = 2;
        G.set_paused(true);
        frames(2);
        CHECK(dm::mode() == dm::MODE_AWAY, "not handed back (mode %d)", dm::mode());
        CHECK(P.logged("The game paused 3 ticks after it took control of the car."), "no line with the 3 ticks");
        G.set_paused(false);
        frames(4);
        CHECK(P.logged("The game settled 2 ticks after it carried on."), "no settle line");
        expect_open("after the pause and the settle");
        dm::leave();
        verify(base);
    }
    end();

    begin("entry", "game control held a few ticks without a pause: carries on");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.unsettle_left = 5;
        frames(10);
        CHECK(dm::mode() == dm::MODE_OPEN, "closed (mode %d)", dm::mode());
        CHECK(P.logged("later without pausing, so Director Mode carries on."), "no carry-on line");
        CHECK(!P.logged("Director Mode closes"), "a close line");
        expect_open("after game control went");
        dm::leave();
        verify(base);
    }
    end();

    begin("entry", "game control held past the wait without a pause: closes");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.unsettle_left = -1;
        frames(C.pause_entry_ticks - 2);
        CHECK(dm::mode() == dm::MODE_OPEN, "closed before the wait was up (mode %d)", dm::mode());
        frames(4);
        CHECK(dm::mode() == dm::MODE_IDLE, "still open after the wait (mode %d)", dm::mode());
        CHECK(P.logged("and the game didn't pause within 30 ticks."), "no line naming the wait");
        CHECK(dm::last_why() == dm::WHY_WORLD, "last_why is %d", dm::last_why());
        G.unsettle_left = 0;
        verify(base);
    }
    end();

    begin("entry", "a real change while waiting still closes at once");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.unsettle_left = -1;
        frames(2);
        G.cur.gm->speed = 1.0f; // the game sets its own speed: not a settle term
        frames(2);
        CHECK(dm::mode() == dm::MODE_IDLE, "the speed change didn't close it while waiting (mode %d)", dm::mode());
        CHECK(!P.logged("didn't pause within"), "it waited out the window instead");
        G.unsettle_left = 0;
        verify(base);
    }
    end();

    begin("entry", "another verdict while game control is held closes at once");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.unsettle_left = -1;
        frames(2);
        G.gate = dm::REFUSE_EVENT; // not a settle term
        frames(2);
        CHECK(dm::mode() == dm::MODE_IDLE, "an event's verdict didn't close it while waiting (mode %d)", dm::mode());
        CHECK(P.logged("the free-roam check now says an event"), "no line naming the event");
        CHECK(!P.logged("didn't pause within"), "it waited out the window instead");
        G.gate          = dm::REFUSE_NONE;
        G.unsettle_left = 0;
        verify(base);
    }
    end();

    begin("entry", "leaving while waiting, then opening again: no stale wait");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.unsettle_left = -1;
        frames(2);
        dm::leave();
        frames(3);
        G.unsettle_left = 0;
        frames(2);
        CHECK(open_fully(), "didn't open again");
        frames(2);
        CHECK(!P.logged("later without pausing"), "a stale wait logged a carry-on line");
        dm::leave();
        verify(base);
    }
    end();
}

// ---- K: the world check's new reads, each alone (SPEC 3.4) -------------------------------------------------------

void group_world() {
    struct Read {
        const char* name;
        std::function<void()> change;
        const char* line;
    };
    const Read reads[] = {
        {"the track", [] { G.track = 549; }, "the track changed: 542 -> 549"},
        {"the replay stream's id", [] { ++G.rec_gen; }, "the replay stream was rebuilt"},
        {"the replay mode", [] { G.rec_mode = 0; }, "the replay mode changed: 1 -> 0"},
        {"the event context", [] { G.ctx = 1; }, "the event context changed: 2 -> 1"},
        {"the render mode", [] { G.render = 11; }, "the render mode is 11 now"},
        {"the gate's verdict", [] { G.gate = dm::REFUSE_BUSY; }, "the free-roam check now says"},
        {"the simulation", [] { G.cur.sim = G.fresh_obj(); }, "the simulation is a new one"},
        {"view 0", [] { G.cur.view0 = G.fresh_obj(); }, "view 0 is a new one"},
        {"the car's dynamics", [] { G.cur.dyn = G.fresh_obj(); }, "the car's dynamics are new ones"},
    };
    for (const Read& r : reads) {
        begin("world", std::string("while open: ") + r.name);
        boot(test_cfg());
        const Snap base = G.snap();
        open_fully();
        r.change();
        frames(2);
        CHECK(dm::mode() == dm::MODE_IDLE, "still open");
        CHECK(P.logged(r.line), "no line naming %s", r.name);
        CHECK(dm::last_why() == dm::WHY_WORLD, "last_why is %d", dm::last_why());
        verify(base);
        end();
    }

    begin("world", "after a pause: the game clock moved (a rewind)");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.set_paused(true);
        frames(2);
        G.cur.gm->clock -= 2.0;
        G.set_paused(false);
        frames(2);
        CHECK(dm::mode() == dm::MODE_IDLE, "taken again after the clock moved");
        CHECK(P.logged("the game clock moved"), "no line naming the clock");
        verify(base);
    }
    end();

    begin("world", "after a pause: render mode 7 (photo mode closing) waits, then opens");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.set_paused(true);
        frames(2);
        G.render = 7;
        G.set_paused(false);
        frames(3);
        CHECK(dm::mode() == dm::MODE_AWAY, "render mode 7 didn't wait (mode %d)", dm::mode());
        G.render = 3;
        frames(2);
        expect_open("after render mode 7");
        dm::leave();
        verify(base);
    }
    end();

    begin("world", "the gate's verdict while paused doesn't count");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.set_paused(true);
        frames(3);
        CHECK(dm::mode() == dm::MODE_AWAY, "closed while paused");
        G.set_paused(false);
        frames(2);
        expect_open("after the pause");
        dm::leave();
        verify(base);
    }
    end();
}

// ---- L: last_why, feature, and what 0.1.0 never takes -------------------------------------------------------------

void group_api() {
    begin("api", "last_why is -1 before any put-back");
    boot(test_cfg());
    CHECK(dm::last_why() == -1, "last_why is %d", dm::last_why());
    end();

    struct Exit {
        const char* name;
        int why;
        std::function<void()> go;
    };
    const Exit exits[] = {
        {"leave", dm::WHY_LEAVE, [] { dm::leave(); }},
        {"world change", dm::WHY_WORLD, [] { G.new_world(); frames(2); }},
        {"the page", dm::WHY_PAGE, [] { run_other_thread([] { dm::request_put_back(dm::WHY_PAGE, true); }); frames(2); }},
        {"Ctrl+Backspace", dm::WHY_KEY, [] { G.frame(true, true); }},
        {"a hook off", dm::WHY_HOOK_OFF, [] { G.working[dm::HOOK_CAMERA] = false; frames(2); G.working[dm::HOOK_CAMERA] = true; }},
        {"a fault", dm::WHY_FAULT, [] {
             P.now_point = true;
             G.pts.fault = Fault{F_NOW, G.pts.calls[F_NOW] + 1, false, false};
             frames(1);
             P.now_point = false;
         }},
        {"the tick stopping", dm::WHY_TICK_STOPPED, [] { G.tick_blocked = true; frames_polled(140); G.tick_blocked = false; frames(2); }},
    };
    for (const Exit& x : exits) {
        begin("api", std::string("last_why after ") + x.name);
        boot(test_cfg());
        const Snap base = G.snap();
        open_fully();
        x.go();
        frames(2);
        CHECK(dm::last_why() == x.why, "last_why is %d, not %d", dm::last_why(), x.why);
        verify(base);
        end();
    }

    begin("api", "last_why after a pause while opening, and after the opening's camera never ran");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        dm::open();
        G.set_paused(true);
        frames(1);
        CHECK(dm::last_why() == dm::WHY_PAUSE, "last_why is %d after a pause while opening", dm::last_why());
        G.set_paused(false);
        frames(4);
        P.set_hook(RVA_CAMERA, false);
        dm::open();
        frames(C.hook_quiet_ticks + 3);
        CHECK(dm::last_why() == dm::WHY_HOOK_OFF, "last_why is %d after the camera never ran", dm::last_why());
        P.set_hook(RVA_CAMERA, true);
        verify(base);
    }
    end();

    begin("api", "feature(h) for holds whose code didn't match");
    boot(test_cfg(), [] {
        G.bad_code[dm::HOLD_TRAFFIC] = true;
        G.bad_code[dm::HOLD_WEATHER] = true;
    });
    {
        const Snap base = G.snap();
        CHECK(!dm::feature(dm::HOLD_TRAFFIC) && !dm::feature(dm::HOLD_WEATHER), "a refused hold says it's on");
        CHECK(dm::feature(dm::HOLD_TIME) && dm::feature(dm::HOLD_SPEED) && dm::feature(dm::HOLD_MASK),
              "a hold that matched says it's off");
        open_fully();
        dm::Take t{};
        CHECK(!dm::take_lever(dm::HOLD_TRAFFIC, t), "traffic was taken with its code refused");
        CHECK(dm::state(dm::HOLD_TRAFFIC) == dm::ST_FREE && G.cur.spawn->mode == 3, "traffic changed");
        dm::leave();
        verify(base);
    }
    end();

    begin("api", "0.1.0 never takes the replay rate, the name tags or the racing line");
    boot(test_cfg(), [] { G.rc1 = true; });
    {
        const Snap base = G.snap();
        CHECK(!dm::feature(dm::HOLD_DVR) && !dm::feature(dm::HOLD_LABELS) && !dm::feature(dm::HOLD_LINE),
              "one of them says it's on");
        CHECK(!P.hook_on(RVA_DVR), "the DVR hook was made");
        open_fully();
        take_levers();
        dm::Take t{};
        t.value = -0.5f;
        CHECK(!dm::take_lever(dm::HOLD_DVR, t), "the replay rate was taken");
        G.set_paused(true);
        frames(2);
        G.set_paused(false);
        frames(4);
        dm::leave();
        frames(10);
        CHECK(G.pts.calls[F_TAKE + dm::HOLD_DVR] == 0 && G.pts.calls[F_TAKE + dm::HOLD_LABELS] == 0 &&
                  G.pts.calls[F_TAKE + dm::HOLD_LINE] == 0,
              "one of them reached the game");
        verify(base);
    }
    end();

    // A fault in the put-back's own code (here its first log line), called from outside the tick's guard, as the
    // session's frame calls it: the flag must clear, the request wait for the next frame, and that frame finish it.
    begin("api", "a fault in put_back's own code, called from the session: the next frame finishes it");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        P.log_fault = "Putting everything back (";
        CHECK(!dm::put_back(dm::WHY_FAULT), "the faulted put-back said it finished");
        CHECK(P.log_fault == nullptr, "the fault point wasn't reached");
        CHECK(P.logged("Putting everything back failed (exception"), "no line for the caught fault");
        frames(2);
        CHECK(dm::mode() == dm::MODE_IDLE, "not closed on the next frame (mode %d)", dm::mode());
        CHECK(dm::not_free() == 0, "still held: %s", holds_text(dm::not_free()).c_str());
        CHECK(dm::put_back(dm::WHY_KEY) && P.logged("Nothing to put back"), "a later put-back only posted");
        verify(base);
    }
    end();

    // The platform's HUD hold went off this session (a suspend crashed, say): it let the hold go itself, and
    // hold_game_hud(0) returns 0 from then on. That isn't "owed": the next open mustn't be refused for it.
    begin("api", "the HUD layer's hold went off while open: nothing owed after leaving");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        P.hud_off = true;
        dm::leave();
        frames(3);
        CHECK(dm::mode() == dm::MODE_IDLE, "not closed (mode %d)", dm::mode());
        CHECK(dm::state(dm::HOLD_HUD) == dm::ST_FREE, "the HUD hold is %d, not free", dm::state(dm::HOLD_HUD));
        CHECK(P.logged("The HUD layer had already let the game's HUD go"), "no line saying so");
        CHECK(!P.logged("Giving back the game's HUD"), "a retry line for the HUD hold");
        P.hud_off = false;
        verify(base);
    }
    end();

    // The leave's hand-over: the pad before the speed (SPEC 3.6). A pad mask that won't come off keeps the world as
    // it is until the retries' plain write has made it harmless; then the ease runs.
    begin("api", "the pad mask doesn't come off at the hand-over: the world waits for it");
    {
        dm::Config c       = test_cfg();
        c.resume_ease_ms   = 1000;
        boot(c);
        const Snap base = G.snap();
        open_fully();
        G.pts.fault = Fault{F_GIVE + dm::HOLD_MASK, G.pts.calls[F_GIVE + dm::HOLD_MASK] + 1, false, true};
        dm::leave();
        CHECK(dm::mode() == dm::MODE_LEAVING && dm::leave_phase() == dm::LEAVE_HANDOVER,
              "not waiting in the hand-over (mode %d, phase %d)", dm::mode(), dm::leave_phase());
        CHECK(G.cur.gm->speed == 0.0f, "the world started coming back with the pad still masked");
        bool waited = true;
        for (int i = 0; i < 6 && dm::state(dm::HOLD_MASK) != dm::ST_PLAIN; ++i) {
            frames(1);
            waited = waited && (dm::state(dm::HOLD_MASK) == dm::ST_PLAIN || G.cur.gm->speed == 0.0f);
        }
        CHECK(waited, "the world moved before the mask was harmless");
        CHECK(dm::state(dm::HOLD_MASK) == dm::ST_PLAIN, "the mask isn't harmless after its retries (%d)",
              dm::state(dm::HOLD_MASK));
        CHECK(G.car_controllable(), "the harmless mask still blocks the car");
        CHECK(P.logged("so the world waits for it"), "no line for the wait");
        frames(2);
        CHECK(dm::leave_phase() == dm::LEAVE_EASE || dm::mode() == dm::MODE_IDLE, "the ease didn't follow (phase %d)",
              dm::leave_phase());
        G.pts.fault = Fault{};
        frames(140);
        CHECK(dm::mode() == dm::MODE_IDLE, "not closed after the ease (mode %d)", dm::mode());
        verify(base);
    }
    end();

    begin("api", "the pad mask never comes off at the hand-over: everything goes back after 1 s");
    {
        dm::Config c     = test_cfg();
        c.resume_ease_ms = 1000;
        boot(c);
        const Snap base = G.snap();
        open_fully();
        G.pts.fault = Fault{F_GIVE + dm::HOLD_MASK, G.pts.calls[F_GIVE + dm::HOLD_MASK] + 1, false, true};
        G.plain_fails = dm::HOLD_MASK; // and the plain write isn't safe either
        dm::leave();
        frames(40);
        CHECK(dm::mode() == dm::MODE_LEAVING && dm::leave_phase() == dm::LEAVE_HANDOVER && G.cur.gm->speed == 0.0f,
              "not waiting, frozen, in the hand-over (mode %d, phase %d)", dm::mode(), dm::leave_phase());
        frames(30); // past a second of 16 ms frames
        CHECK(dm::mode() == dm::MODE_IDLE, "still leaving after a second (mode %d)", dm::mode());
        CHECK(P.logged("The pad mask still couldn't be taken off after 1.0 s"), "no line for giving up the wait");
        CHECK(dm::state(dm::HOLD_MASK) == dm::ST_OWED, "the mask isn't owed (%d)", dm::state(dm::HOLD_MASK));
        G.pts.fault   = Fault{};
        G.plain_fails = -1;
        frames(140);
        CHECK(dm::mode() == dm::MODE_IDLE, "not closed (mode %d)", dm::mode());
        verify(base);
    }
    end();
}

// ---- M: focus and aperture, the renderer's depth-of-field override (SPEC 26) ---------------------------------------

// The render thread object's four values are what they were (the fake builds them as the game does: 0, 0, 1.0, 1.0).
bool dof_is(const Snap& s) {
    return G.rt->forced == s.dof_forced && G.rt->override_on == s.dof_override && G.rt->focus == s.dof_focus &&
           G.rt->aperture == s.dof_aperture;
}
bool dof_on(float focus, float aperture) {
    return G.rt->forced == 1 && G.rt->override_on == 1 && G.rt->focus == focus && G.rt->aperture == aperture;
}
int focus_takes() { return G.focus_asked; } // every time the game was asked, refusals too

void group_focus() {
    begin("focus", "taken with the aperture on, changed each tick, given back on leaving: the order of the stores");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        CHECK(dm::feature(dm::HOLD_FOCUS) && !dm::focus_refused(), "focus isn't available at the start");
        open_fully();
        CHECK(dof_is(base) && focus_takes() == 0, "opening touched the depth of field");
        G.dof_log.clear();
        CHECK(dm::set_focus(6.2f, 2.8f), "the take was refused");
        CHECK(dm::state(dm::HOLD_FOCUS) == dm::ST_HELD && dof_on(6.2f, 2.8f), "not held, or not written");
        CHECK(G.dof_log == "faoe", "the take's stores were %s, not the two floats then the two bytes", G.dof_log.c_str());
        frames(2);
        CHECK(dm::set_focus(5.0f, 4.0f), "the change was refused");
        CHECK(dof_on(5.0f, 4.0f) && G.dof_log == "faoefaoe", "the change wasn't written the same way (%s)",
              G.dof_log.c_str());
        frames(3);
        expect_open("with the focus held");
        G.dof_log.clear();
        dm::leave();
        CHECK(G.dof_log == "oefa", "the give-back's stores were %s, not the two bytes then the two floats",
              G.dof_log.c_str());
        CHECK(dof_is(base), "the four values aren't as they were");
        const int focus_line = P.first_logged("The depth of field is the game's own again.");
        CHECK(focus_line >= 0 && focus_line < P.first_logged("The camera is the game's own again."),
              "the focus didn't go back before the camera");
        verify(base);
        CHECK(G.dof_alone == 0, "the override was on without the director's camera for %d frames", G.dof_alone);
    }
    end();

    begin("focus", "never taken with the aperture off; turning it off gives it back at once");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        CHECK(!dm::set_focus(6.2f, 0.0f) && !dm::set_focus(0.0f, 2.8f) && !dm::set_focus(6.2f, -1.0f) &&
                  !dm::set_focus(std::nanf(""), 2.8f) && !dm::set_focus(6.2f, std::nanf("")),
              "something that isn't a distance and an f-number was taken");
        CHECK(focus_takes() == 0 && dm::state(dm::HOLD_FOCUS) == dm::ST_FREE && dof_is(base) && G.dof_log.empty(),
              "the aperture off reached the game");
        CHECK(dm::set_focus(6.2f, 2.8f) && dof_on(6.2f, 2.8f), "not taken with the aperture on");
        dm::set_focus(6.2f, 0.0f);
        CHECK(dm::state(dm::HOLD_FOCUS) == dm::ST_FREE && dof_is(base), "the aperture off didn't give it back");
        CHECK(dm::mode() == dm::MODE_OPEN && dm::state(dm::HOLD_CAMERA) == dm::ST_HELD, "it took the camera with it");
        CHECK(dm::set_focus(3.0f, 1.4f) && dof_on(3.0f, 1.4f), "not taken again");
        dm::leave();
        verify(base);
        CHECK(G.dof_alone == 0, "the override was on without the director's camera");
    }
    end();

    begin("focus", "never held without the camera: closed, opening, paused, leaving, and the camera let go");
    {
        dm::Config c      = test_cfg();
        c.release_wait_ms = 2000;
        boot(c);
        const Snap base = G.snap();
        CHECK(!dm::set_focus(4.0f, 2.8f), "taken while closed");
        dm::open();
        CHECK(dm::mode() == dm::MODE_OPENING && !dm::set_focus(4.0f, 2.8f), "taken while opening");
        frames(3);
        G.set_paused(true);
        frames(2);
        CHECK(dm::mode() == dm::MODE_AWAY && !dm::set_focus(4.0f, 2.8f), "taken while paused");
        G.set_paused(false);
        frames(5);
        CHECK(focus_takes() == 0 && dof_is(base), "one of them reached the game");
        CHECK(dm::set_focus(4.0f, 2.8f), "not taken once open");
        dm::release_lever(dm::HOLD_CAMERA);
        CHECK(dm::state(dm::HOLD_FOCUS) == dm::ST_FREE && dof_is(base), "the camera went and the focus stayed");
        CHECK(!dm::set_focus(4.0f, 2.8f) && dof_is(base), "taken with the camera let go");
        dm::leave();
        frames(4);
        // Leaving: while the leave input is still held everything stays as it is, and nothing new is taken.
        open_fully();
        CHECK(dm::set_focus(4.0f, 2.8f), "not taken on the second opening");
        G.leave_held = true;
        dm::leave();
        frames(2);
        CHECK(dm::mode() == dm::MODE_LEAVING && dof_on(4.0f, 2.8f), "the release wait didn't keep the focus");
        CHECK(!dm::set_focus(9.0f, 2.0f) && dof_on(4.0f, 2.8f), "changed while leaving");
        G.leave_held = false;
        frames(3);
        CHECK(dm::mode() == dm::MODE_IDLE && dof_is(base), "not given back at the hand-over");
        verify(base);
        CHECK(G.dof_alone == 0, "the override was on without the director's camera");
    }
    end();

    begin("focus", "the game was started with enabledof: the forced enable is saved and put back as found");
    boot(test_cfg(), [] { G.rt->forced = 1; });
    {
        const Snap base = G.snap();
        CHECK(base.dof_forced == 1, "(harness) the option isn't set");
        open_fully();
        CHECK(dm::set_focus(4.0f, 2.8f) && dof_on(4.0f, 2.8f), "refused with the game's own option on");
        dm::leave();
        CHECK(G.rt->forced == 1 && dof_is(base), "the game's own option wasn't put back as found");
        verify(base);
    }
    end();

    struct Bad {
        const char* name;
        std::function<void()> set;
    };
    const Bad bads[] = {
        {"a fingerprint float isn't as built", [] { G.rt->built[3] = 0.2f; }},
        {"a fingerprint switch isn't as built", [] { G.rt->switches[1] = 0; }},
        {"the block's last float isn't as built", [] { G.rt->tail = 0.05f; }},
        {"the forced enable is neither 0 nor 1", [] { G.rt->forced = 2; }},
        {"the override is on already (something else uses it)", [] { G.rt->override_on = 1; }},
        {"the override's focus isn't the built 1.0", [] { G.rt->focus = 3.0f; }},
        {"the override's aperture isn't the built 1.0", [] { G.rt->aperture = 2.0f; }},
    };
    for (const Bad& b : bads) {
        begin("focus", std::string("refused: ") + b.name + "; said once, the rows grey, the rest carries on");
        boot(test_cfg(), b.set);
        const Snap base = G.snap();
        open_fully();
        CHECK(!dm::set_focus(4.0f, 2.8f), "taken anyway");
        CHECK(dm::state(dm::HOLD_FOCUS) == dm::ST_FREE && dof_is(base) && G.dof_log.empty(), "something was written");
        CHECK(!dm::feature(dm::HOLD_FOCUS) && dm::focus_refused(), "the rows aren't grey after the refusal");
        for (int i = 0; i < 5; ++i) {
            dm::set_focus(4.0f, 2.8f); // the session asks every tick
            frames(1);
        }
        CHECK(focus_takes() == 1, "the game was asked %d times, not once", focus_takes());
        CHECK(P.count_logged("Focus and aperture are off for the rest of this session") == 1, "not said once");
        expect_open("after the refusal");
        take_levers();
        G.set_paused(true);
        frames(2);
        G.set_paused(false);
        frames(4);
        CHECK(focus_takes() == 1 && dof_is(base), "asked again after a pause");
        dm::leave();
        verify(base);
        end();
    }

    begin("focus", "a take that faults after its stores is given back at once, and focus is off for the session");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        G.pts.fault = Fault{F_TAKE + dm::HOLD_FOCUS, 1, true, false};
        CHECK(!dm::set_focus(4.0f, 2.8f), "a faulted take said it worked");
        CHECK(G.pts.raised == 1, "the fault wasn't raised");
        CHECK(dm::state(dm::HOLD_FOCUS) == dm::ST_FREE && dof_is(base), "the half-made take wasn't given back");
        CHECK(!dm::feature(dm::HOLD_FOCUS) && dm::focus_refused(), "focus is still on after the fault");
        expect_open("after the faulted take");
        dm::leave();
        verify(base);
        CHECK(G.dof_alone == 0, "the override was on without the director's camera");
    }
    end();

    begin("focus", "a pause: given back with the camera, taken again with it, with what it held");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        CHECK(dm::set_focus(4.0f, 2.8f), "not taken");
        G.set_paused(true);
        frames(2);
        CHECK(dm::mode() == dm::MODE_AWAY && dm::state(dm::HOLD_FOCUS) == dm::ST_FREE && dof_is(base),
              "not given back for the pause");
        G.set_paused(false);
        frames(1);
        CHECK(dm::state(dm::HOLD_CAMERA) == dm::ST_HELD && dm::state(dm::HOLD_FOCUS) == dm::ST_HELD && dof_on(4.0f, 2.8f),
              "not taken again with the camera on the first frame back");
        frames(4);
        expect_open("after the pause");
        CHECK(dof_on(4.0f, 2.8f) && focus_takes() == 2, "the focus after the pause isn't what it was");
        dm::leave();
        verify(base);
        CHECK(G.dof_alone == 0, "the override was on without the director's camera");
    }
    end();

    begin("focus", "a pause with the aperture turned off before it: nothing is taken again");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        dm::set_focus(4.0f, 2.8f);
        dm::set_focus(4.0f, 0.0f);
        G.set_paused(true);
        frames(2);
        G.set_paused(false);
        frames(5);
        CHECK(dm::mode() == dm::MODE_OPEN && dm::state(dm::HOLD_FOCUS) == dm::ST_FREE && focus_takes() == 1 && dof_is(base),
              "the focus came back by itself after the pause");
        dm::leave();
        verify(base);
    }
    end();

    // Every way out the camera's hold has: the four values exactly as before, the focus before the camera, and never
    // a frame with the override on under the game's own camera.
    struct Exit {
        const char* name;
        std::function<void()> go;
    };
    const Exit exits[] = {
        {"leave", [] { dm::leave(); }},
        {"a world change", [] { G.new_world(); frames(2); }},
        {"photo mode's camera", [] { G.photo = true; frames(2); G.photo = false; }},
        {"a pause, then another world", [] { G.set_paused(true); frames(2); G.new_world(); G.set_paused(false); frames(4); }},
        {"Put everything back now (the page)", [] { run_other_thread([] { dm::request_put_back(dm::WHY_PAGE, true); }); frames(2); }},
        {"Ctrl+Backspace, seen by the tick", [] { G.frame(true, true); }},
        {"Ctrl+Backspace from another thread, the tick looking stale",
         [] { P.clock.fetch_add(3000); run_other_thread([] { dm::request_put_back(dm::WHY_KEY, false); }); }},
        {"the camera's module switching itself off", [] { G.working[dm::HOOK_CAMERA] = false; frames(2); G.working[dm::HOOK_CAMERA] = true; }},
        {"a fault in the frame's own work", [] {
             P.now_point = true;
             G.pts.fault = Fault{F_NOW, G.pts.calls[F_NOW] + 1, false, false};
             frames(1);
             P.now_point = false;
         }},
        {"the tick stopping (the watchdog)", [] { G.tick_blocked = true; frames_polled(140); }},
        {"the game setting its own speed", [] { G.cur.gm->speed = 1.0f; frames(3); }},
    };
    for (const Exit& x : exits) {
        begin("focus", std::string("given back on the way out: ") + x.name);
        boot(test_cfg());
        const Snap base = G.snap();
        open_fully();
        CHECK(dm::set_focus(4.0f, 2.8f) && dof_on(4.0f, 2.8f), "not taken");
        frames(2);
        G.dof_log.clear();
        x.go();
        CHECK(dof_is(base), "the four values aren't as before: forced %u, override %u, focus %.2f, aperture %.2f",
              G.rt->forced, G.rt->override_on, G.rt->focus, G.rt->aperture);
        CHECK(G.dof_log == "oefa", "the give-back's stores were \"%s\"", G.dof_log.c_str());
        CHECK(dm::state(dm::HOLD_FOCUS) == dm::ST_FREE && dm::state(dm::HOLD_CAMERA) == dm::ST_FREE,
              "the focus or the camera is still held");
        const int focus_line = P.first_logged("The depth of field is the game's own again.");
        CHECK(focus_line >= 0 && focus_line < P.first_logged("The camera is the game's own again."),
              "the focus didn't go back before the camera");
        G.tick_blocked = false;
        frames(4);
        verify(base);
        CHECK(G.dof_alone == 0, "the override was on without the director's camera for %d frames", G.dof_alone);
        end();
    }
}

} // namespace

// ---- M: a take (0.3.0, TAKES): the world running at speed 1 with the game driving the car, and every way out --------

// The game has the car on a take: placed where the take starts, then driven at 180 km/h.
void take_drives(int n) {
    for (int i = 0; i < n; ++i) {
        G.cur.car->speed_mps = 50.0f;
        G.cur.car->pos[2] += 50.0f * 0.016f;
        G.frame(true, false);
    }
}
// As takes.cpp starts one, from the frozen world: the world check relaxed, speed 1, the car placed 600 m off.
void take_begins() {
    dm::set_take_relax(true);
    CHECK(dm::take_speed(1.0f), "the take's speed 1 was refused");
    CHECK(G.cur.gm->speed == 1.0f, "the speed is %.2f during the take", G.cur.gm->speed);
    G.cur.car->pos[0] += 600.0f;
    take_drives(20);
    CHECK(dm::mode() == dm::MODE_OPEN, "the take's placement or its driving closed Director Mode (mode %d)", dm::mode());
}
// As takes.cpp ends one (its end, Y or B, or before leaving): frozen again whatever the car's speed, the check strict.
void take_stops() {
    CHECK(dm::take_speed(0.0f), "freezing the world at the take's end was refused");
    dm::set_take_relax(false);
    CHECK(G.cur.gm->speed == 0.0f, "the speed is %.2f after the take", G.cur.gm->speed);
}
void no_take_left(const Snap& base) {
    verify(base);
    CHECK(!dm::take_relaxed(), "the take's relaxed world check outlived the take");
    G.cur.car->speed_mps = 0.0f;
}

void group_takes() {
    begin("takes", "a take from the frozen world, its end with the car still moving, another, then leave");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        take_levers();
        take_begins();
        // What a cinematic may change under it: the free-roam check, the render mode, a replay stream. None closes.
        G.gate   = dm::REFUSE_CUTSCENE;
        G.render = 11;
        take_drives(5);
        CHECK(dm::mode() == dm::MODE_OPEN, "the gate's verdict or the render mode closed it during a take");
        G.gate   = dm::REFUSE_NONE;
        G.render = 3;
        take_drives(5);
        CHECK(dm::mode() == dm::MODE_OPEN && G.ours_front_all() && !G.car_controllable() && same3(G.cache, G.dir) &&
                  !P.hud_shown(),
              "during the take the pad, the camera or the HUD hold isn't Director Mode's");
        take_stops();
        frames(5); // the car keeps its speed in the frozen world, and stays where it is
        CHECK(dm::mode() == dm::MODE_OPEN && G.cur.car->speed_mps == 50.0f, "the frozen world with a moving car closed it");
        // From there the next take starts: the car is moving, and a speed row would be refused (D3), a take's isn't.
        CHECK(!dm::change_speed(0.5f), "a speed row worked with the car moving");
        take_begins();
        take_stops();
        dm::leave();
        frames(160);
        no_take_left(base);
    }
    end();

    begin("takes", "leaving during a take: the session stops it first, then the leave's phases");
    {
        dm::Config c    = test_cfg();
        c.countdown_mps = 8.33f; // the car is left at 180 km/h: 3-2-1 before the world runs again
        boot(c);
        const Snap base = G.snap();
        open_fully();
        take_begins();
        take_stops();
        dm::leave();
        frames(5);
        CHECK(dm::leave_phase() == dm::LEAVE_COUNTDOWN && G.cur.gm->speed == 0.0f,
              "no countdown from the frozen world after a take that ended at speed (phase %d, speed %.2f)", dm::leave_phase(),
              G.cur.gm->speed);
        frames(300);
        no_take_left(base);
    }
    end();

    begin("takes", "leave() with the take still running: everything goes back all the same");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        take_levers();
        take_begins();
        dm::leave();
        take_drives(3);
        frames(160);
        no_take_left(base);
    }
    end();

    begin("takes", "a pause of the game during a take: handed back, then frozen once the game carries on");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        take_begins();
        G.set_paused(true);
        frames(2);
        CHECK(dm::mode() == dm::MODE_AWAY, "a pause during a take: mode %d, not away", dm::mode());
        CHECK(G.cur.gm->speed == base.speed && !G.ours_front_all(), "the pause set wasn't handed back");
        dm::set_take_relax(false); // takes.cpp ends the take in the pause menu
        G.set_paused(false);
        frames(6);
        CHECK(dm::mode() == dm::MODE_OPEN, "not open again after the pause (mode %d)", dm::mode());
        CHECK(dm::take_speed(0.0f) && G.cur.gm->speed == 0.0f, "the world couldn't be frozen after the pause");
        frames(3);
        expect_open("after the pause");
        dm::leave();
        frames(160);
        no_take_left(base);
    }
    end();

    // 0.3.8 (12 November's run): Start 7.5 s into a take at 200 km/h. The car was 2.6 m past the last snapshot when
    // the pause flag came, so the re-take test said "the car has moved" and Director Mode closed.
    begin("takes", "Start during a take at speed: the car past the snapshot at the pause, open again and frozen by itself");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        take_begins();
        G.cur.car->pos[2] += 2.6f; // the game's update between the last snapshot and the pause flag
        G.set_paused(true);
        frames(2);
        CHECK(dm::mode() == dm::MODE_AWAY, "a pause during a take: mode %d, not away", dm::mode());
        dm::set_take_relax(false); // takes.cpp ends the take in the pause menu
        G.set_paused(false);
        frames(1);
        CHECK(G.cur.gm->speed == 0.0f, "the world runs at %.2f when the game carries on after a take's pause", G.cur.gm->speed);
        frames(5);
        CHECK(dm::mode() == dm::MODE_OPEN, "not open again after the pause (mode %d)", dm::mode());
        CHECK(!P.logged("the world changed") && !P.logged("the car has moved"), "it closed on the way");
        expect_open("after a take's pause");
        // The pause itself may still not move the car: a fast travel from the pause menu closes as before.
        take_begins();
        G.set_paused(true);
        frames(2);
        dm::set_take_relax(false);
        G.cur.car->pos[0] += 900.0f;
        G.set_paused(false);
        frames(3);
        CHECK(dm::mode() == dm::MODE_IDLE && P.logged("the car has moved"), "a car moved 900 m in the pause menu didn't close it (mode %d)", dm::mode());
        no_take_left(base);
    }
    end();

    struct Change {
        const char* name;
        std::function<void()> change;
        const char* line;
    };
    const Change changes[] = {
        {"another track", [] { G.track = 549; }, "the track changed during a take: 542 -> 549"},
        {"view 0", [] { G.cur.view0 = G.fresh_obj(); }, "view 0 is a new one"},
        {"the car's dynamics", [] { G.cur.dyn = G.fresh_obj(); }, "the car's dynamics are new ones"},
        {"photo mode's camera", [] { G.photo = true; }, "photo mode's camera is on"},
    };
    for (const Change& ch : changes) {
        begin("takes", std::string("a world change during a take: ") + ch.name);
        boot(test_cfg());
        const Snap base = G.snap();
        open_fully();
        take_levers();
        take_begins();
        ch.change();
        frames(2);
        CHECK(dm::mode() == dm::MODE_IDLE, "still open");
        CHECK(P.logged(ch.line), "no line naming %s", ch.name);
        CHECK(dm::last_why() == dm::WHY_WORLD, "last_why is %d", dm::last_why());
        G.photo = false;
        no_take_left(base);
        end();
    }

    begin("takes", "the tick stops during a take (the watchdog), then comes back");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        take_levers();
        take_begins();
        G.tick_blocked = true;
        frames_polled(130); // 2.08 s
        CHECK(dm::state(dm::HOLD_OPEN) == dm::ST_FREE && dm::state(dm::HOLD_CAMERA) == dm::ST_FREE &&
                  dm::state(dm::HOLD_HUD) == dm::ST_FREE,
              "after 2 s the camera, the HUD and the open state aren't back: %s", holds_text(dm::not_free()).c_str());
        G.tick_blocked = false;
        frames(4);
        no_take_left(base);
    }
    end();

    begin("takes", "a fault in the frame's work during a take");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        open_fully();
        take_levers();
        take_begins();
        P.now_point = true;
        G.pts.fault = Fault{F_NOW, G.pts.calls[F_NOW] + 1, false, false};
        frames(1);
        P.now_point = false;
        CHECK(G.pts.raised == 1, "the fault wasn't raised");
        CHECK(dm::mode() == dm::MODE_IDLE, "still open after a fault in its frame work");
        frames(40);
        no_take_left(base);
    }
    end();

    const struct {
        const char* name;
        dm::Why why;
    } puts[] = {{"the session's own fault", dm::WHY_FAULT}, {"Ctrl+Backspace", dm::WHY_KEY}, {"the Mods page", dm::WHY_PAGE},
                {"the bar lost", dm::WHY_LAYER}};
    for (const auto& x : puts) {
        begin("takes", std::string("put back during a take: ") + x.name);
        boot(test_cfg());
        const Snap base = G.snap();
        open_fully();
        take_levers();
        take_begins();
        dm::put_back(x.why);
        take_drives(3); // the cinematic still has the car for a tick or two
        frames(40);
        CHECK(dm::last_why() == x.why, "last_why is %d", dm::last_why());
        no_take_left(base);
        end();
    }

    begin("takes", "a take's speed is only Director Mode's to set while it's open");
    boot(test_cfg());
    {
        const Snap base = G.snap();
        CHECK(!dm::take_speed(1.0f), "a take's speed worked with Director Mode closed");
        open_fully();
        CHECK(!dm::take_speed(-1.0f) && !dm::take_speed(std::nanf("")), "a speed that isn't one was taken");
        CHECK(G.cur.gm->speed == 0.0f, "the refused speeds changed the world's");
        dm::leave();
        frames(160);
        CHECK(!dm::take_speed(0.0f), "a take's speed worked after leaving");
        no_take_left(base);
    }
    end();
}

int main(int argc, char** argv) {
    const char* path = argc > 1 ? argv[1] : "restore_test.log";
    g_out            = std::fopen(path, "w");
    group_basics();
    group_gates();
    group_hooks();
    group_faults();
    group_tick();
    group_points();
    group_threads();
    group_input();
    group_leave();
    group_settle();
    group_entry();
    group_world();
    group_api();
    group_focus();
    group_takes();
    dm::shutdown();

    // The summary, by group.
    std::vector<std::string> groups;
    for (const Result& r : g_results) {
        bool seen = false;
        for (const std::string& g : groups) seen = seen || g == r.group;
        if (!seen) groups.push_back(r.group);
    }
    int total = 0, failed = 0, unreached = 0;
    std::string fails;
    for (const std::string& g : groups) {
        int n = 0, f = 0, u = 0;
        for (const Result& r : g_results)
            if (r.group == g) {
                ++n;
                if (!r.fails.empty()) {
                    ++f;
                    fails += "  FAIL " + r.group + " / " + r.name + ": " + r.fails.front() + "\n";
                }
                if (!r.fault_reached) ++u;
            }
        std::printf("%-8s %4d cases, %3d failed%s\n", g.c_str(), n, f,
                    u ? (", " + std::to_string(u) + " whose fault or event point was never reached").c_str() : "");
        total += n;
        failed += f;
        unreached += u;
    }
    std::printf("%d cases, %d failed (%d with an unreached fault or event point)\n", total, failed, unreached);
    if (!fails.empty()) std::printf("%s", fails.c_str());
    if (g_out) {
        std::fprintf(g_out, "\ntotal %d cases, %d failed, %d unreached\n%s", total, failed, unreached, fails.c_str());
        std::fclose(g_out);
    }
    return failed ? 1 : 0;
}
