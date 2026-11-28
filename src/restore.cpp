// Director Mode: the put-back ledger. Owner: spine (SPEC.txt section 17). What it does: SPEC.txt section 3, and
// _scratch\director\restore\DESIGN.txt sections 1-9, from which it is ported; director.hpp section 4 is its public
// face. It never touches game memory (GameOps does) and calls the platform only through PlatformOps (and log_own for
// the per-step sentences that go to DirectorMode.log only), so tests\restore_test.cpp links it with fakes alone.
//
// What 0.1.0 changes from the restore\ prototype (SPEC 3.9): director.hpp's types; the world check of SPEC 3.4 (the
// open snapshot refreshed every unpaused tick, and every identity the gate reads); B1's re-take with the settle step
// of GATE part 4 B (SPEC 3.5); the leave phases of SPEC 3.6 (release, hand-over, countdown, ease); GameOps::keep for
// Keep this scene; feature(h), last_why(), leave_phase() and leave_countdown().
//
// Threads, in one paragraph: the ledger's entries are atomics, and a thread works on an entry only after it has
// claimed it with a compare-exchange (ST_HELD/ST_OWED to ST_BUSY), so two threads never give the same hold back.
// Everything that calls into the game runs on the game thread, in the tick. Other threads (the watchdog, the
// platform's hotkey and UI threads) post a request bit that the next tick turns into put_back(); if the tick has
// stopped, they also give back the holds marked any_thread below (the mod's own flags and the HUD layer, which is
// any-thread by its contract), and, only if the settings allow it, the two plain-write fallbacks.
//
// SEH: the only __try in this file is guard_call. It holds no objects with destructors, and the code it calls is a
// captureless function on a plain struct (WreckingBall 630cbea).
#include "director.hpp"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace dm {
namespace {

// ---- what each hold is ---------------------------------------------------------------------------------------------

struct HoldDef {
    const char* name; // in the middle of a sentence: "the pad"
    const char* back; // the sentence once it's given back
    bool any_thread;  // give_back may run on any thread (the mod's own flags, the HUD layer)
    bool flag;        // its detour stops at once when the entry isn't HELD, so another thread can make it harmless
                      // without touching the game (ST_PLAIN); the game-thread give-back finishes it
    bool plain;       // has a plain-write fallback (game memory) for when the tick has stopped
    bool pause_set;   // given back while the game is paused, and taken again after (B1)
};

const HoldDef kDef[HOLD_COUNT] = {
    {"Director Mode's own state", "Director Mode is closed; your work is kept.", true, false, false, false},
    {"the camera", "The camera is the game's own again.", true, false, false, true},
    {"the replay's speed", "The replay's speed is the replay controls' own again.", false, true, false, true},
    {"the pad", "The pad drives the car again.", false, false, true, true},
    {"the world's speed", "The world runs at its own speed again.", false, false, true, true},
    {"traffic", "Traffic is back as it was.", false, false, false, false},
    {"the name tags", "The name tags are back as they were.", false, false, false, false},
    {"the racing line", "The racing line is back as it was.", false, false, false, false},
    {"the weather", "The weather is back as it was.", false, false, false, false},
    {"the time of day", "The time of day is back as it was.", false, false, false, false},
    {"the game's HUD", "The game's HUD is back.", true, false, false, false},
    // SPEC 26: four plain stores, so any thread may give it back; it goes with the camera for a pause, and step()
    // gives it back before the camera on every way out.
    {"the focus", "The depth of field is the game's own again.", true, false, false, true},
};

const char* const kWhy[WHY_COUNT] = {
    "you left Director Mode",
    "the game paused",
    "the world changed",
    "Director Mode's frame stopped arriving",
    "one of Director Mode's hooks stopped working",
    "you chose Put everything back now",
    "you pressed Ctrl+Backspace",
    "Director Mode's own frame work failed",
    "opening didn't finish",
    "the mod is stopping",
    "Director Mode's bar can't show",
};

// The free-roam check's verdicts, in the middle of a sentence (gate.cpp has its own names for the log's chord
// lines; this file links without it).
const char* const kVerdict[REFUSE_COUNT] = {
    "free roam",      "off",       "online play",  "paused",           "photo mode",
    "a replay",       "a rewind",  "loading",      "a car meet",       "an event",
    "a cutscene",     "the game has control of the car",    "not ready", "another world",
    "unknown",        "no HUD layer",                       "still putting things back",
    "Director Mode stopped after a fault",
};

const char* const kClosedChanged = "Director Mode closed: the world changed. Your work is kept.";

// ---- state ---------------------------------------------------------------------------------------------------------

struct Entry {
    std::atomic<int> state{ST_FREE};
    // Written only by the thread that claimed the entry (ST_BUSY), and published by its store of the new state.
    Record rec;
    Take take;          // what was asked last (B1 takes it again)
    int tries;          // give-backs that didn't work, in a row
    uint64_t next_try;  // the tick of the next try
    unsigned long code; // the last exception code
    bool retake;        // game thread: given back for a pause, to be taken again after it
};

PlatformOps* g_p;
GameOps* g_g;
Config g_cfg;
Features g_feat;
Entry g_e[HOLD_COUNT];

std::atomic<bool> g_ready{false};
std::atomic<int> g_mode{MODE_OFF};
std::atomic<bool> g_take_relax{false}; // 1.0 TAKES: a take plays (set_take_relax)
std::atomic<uint32_t> g_request{0}; // bit w: put_back(w) asked for from another thread
std::atomic<DWORD> g_tick_tid{0};   // the thread the tick runs on (the game's)
std::atomic<uint64_t> g_last_tick_ms{0};
std::atomic<uint64_t> g_ticks{0};
std::atomic<const char*> g_notice{""};
std::atomic<bool> g_stall1{false}, g_stall2{false}; // the watchdog's two levels, for this stall
std::atomic<int> g_put_why{WHY_LEAVE};              // the why of the put-back running now (HOLD_OPEN's give-back)
std::atomic<int> g_last_why{-1};                    // the why of the put-back that last made the mode IDLE
std::atomic<int> g_phase_pub{LEAVE_NONE};           // leave_phase(), for any thread
std::atomic<int> g_count_pub{0};                    // leave_countdown()
std::atomic<bool> g_focus_refused{false};           // focus_refused(): the game refused HOLD_FOCUS this session

// Game thread only.
bool g_in_put_back;
bool g_seen_tick; // the tick has run once since start
bool g_front;
bool g_paused;
int g_quiet;
int g_phase; // MODE_OPENING: 1 waits for the camera, 2 checks the pad and the speed
uint64_t g_phase_tick;
uint64_t g_open_cam_hb;
World g_open_world;  // refreshed every unpaused tick while open (GATE part 4's snapshot S)
World g_pause_world; // the first paused tick's
uint64_t g_pause_ms;
bool g_pause_clean;
bool g_settling;      // B: the pause set is taken again, waiting for the game to settle before the mask
uint64_t g_settle_tick0;
bool g_entry_wait;     // open, and only the settle terms changed: waiting for the pause flag (pause_entry_ticks)
uint64_t g_entry_tick0;
bool g_leave_held;    // TickInfo.leave_held, this tick
int g_leave_phase;    // a LeavePhase
uint64_t g_leave_t0;  // when the phase began (real time)
float g_leave_from, g_leave_to; // the ease's speeds
float g_leave_car_mps;
bool g_handed;        // LEAVE_HANDOVER: handover() has run
uint64_t g_hand_t0;   // when it ran (real time): the mask's wait counts from here
bool g_hand_said;
constexpr uint64_t kMaskWaitMs = 1000; // how long the hand-over waits for a pad mask that didn't come off
bool g_keep_scene;
uint64_t g_key_tick;  // the tick a WHY_KEY put-back last ran on (the tick's own key and the platform's are one press)
uint64_t g_hb_last[HOOK_COUNT];
int g_hb_quiet[HOOK_COUNT];
unsigned g_world_faults;
unsigned g_put_faults; // put-backs whose own code faulted (logged at the first and every 600th)

HANDLE g_watchdog;
std::atomic<bool> g_stop{false};

// ---- small helpers ---------------------------------------------------------------------------------------------------

// A line for both logs (the header, the summary, every failure).
DM_PRINTF(1, 2) void say(const char* fmt, ...) {
    char line[640];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (g_p) g_p->log(line);
}
// A per-step sentence: DirectorMode.log only (SPEC 12.3).
DM_PRINTF(1, 2) void say_own(const char* fmt, ...) {
    char line[640];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    log_own("%s", line);
}

bool on_game_thread() {
    const DWORD t = g_tick_tid.load(std::memory_order_acquire);
    return t && t == GetCurrentThreadId();
}

void post(Why w) { g_request.fetch_or(1u << w, std::memory_order_acq_rel); }
int lowest_why(uint32_t r) {
    for (int w = 0; w < WHY_COUNT; ++w)
        if (r & (1u << w)) return w;
    return -1;
}
int take_request() { return lowest_why(g_request.exchange(0, std::memory_order_acq_rel)); }

// "the pad, traffic and the weather", for the holds in `bits`.
void list_holds(uint32_t bits, char* out, std::size_t n) {
    out[0]    = 0;
    int count = 0;
    int total = 0;
    for (int h = 0; h < HOLD_COUNT; ++h) total += (bits >> h) & 1;
    for (int h = 0; h < HOLD_COUNT; ++h) {
        if (!(bits & (1u << h))) continue;
        ++count;
        const std::size_t len = std::strlen(out);
        std::snprintf(out + len, n - len, "%s%s", count == 1 ? "" : count == total ? " and " : ", ", kDef[h].name);
    }
}

uint64_t backoff(int tries) {
    const int s = tries < 1 ? 0 : tries > 7 ? 6 : tries - 1;
    return 1ull << s; // 1, 2, 4 ... 64 ticks
}

uint64_t now() { return g_p ? g_p->now_ms() : 0; }

// ---- guarded calls (the only __try in the module) ------------------------------------------------------------------

using GuardFn = void (*)(void* ctx);
__attribute__((noinline)) bool guard_call(GuardFn fn, void* ctx, unsigned long* code) {
    __try {
        fn(ctx);
        return true;
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

enum { CALL_TAKE, CALL_GIVE, CALL_CHECK, CALL_PLAIN, CALL_KEEP };
struct OpCall {
    int kind;
    Hold h;
    const Take* t;
    Record* r;
    Op out;
};
void op_body(void* c) {
    auto* a = static_cast<OpCall*>(c);
    switch (a->kind) {
    case CALL_TAKE: a->out = g_g->take(a->h, *a->t, *a->r); break;
    case CALL_GIVE: a->out = g_g->give_back(a->h, *a->r); break;
    case CALL_CHECK: a->out = g_g->check(a->h, *a->r); break;
    case CALL_KEEP: a->out = g_g->keep(a->h, *a->r); break;
    default: a->out = g_g->give_back_plain(a->h, *a->r); break;
    }
}
Op call_op(int kind, Hold h, const Take* t, Record* r, unsigned long* code) {
    OpCall a{kind, h, t, r, OP_FAULT};
    *code = 0;
    if (!guard_call(op_body, &a, code)) return OP_FAULT;
    return a.out;
}

struct HudCall {
    int hold;
    int out;
};
void hud_body(void* c) {
    auto* a = static_cast<HudCall*>(c);
    a->out  = g_p->hold_game_hud(a->hold);
}
Op hud_hold(int hold, unsigned long* code) {
    HudCall a{hold, 0};
    *code = 0;
    if (!guard_call(hud_body, &a, code)) return OP_FAULT;
    if (a.out == 1) return OP_OK;
    if (hold) return OP_FAILED;
    // Letting go: hold_game_hud returns 0 only when the layer, or its hold, is off this session (its code isn't as
    // expected, or hiding or showing the game's HUD crashed), and the platform lets a hold that was on go itself
    // then (fh2mod_hud.h). The game's HUD is back already, so there is nothing left to give back: never "owed".
    say("The HUD layer had already let the game's HUD go, so there's nothing of Director Mode's left to give back "
        "there.");
    return OP_NOTHING;
}

struct WorldCall {
    World* w;
    bool out;
};
void world_body(void* c) {
    auto* a = static_cast<WorldCall*>(c);
    a->out  = g_g->read_world(*a->w);
}
// False if it couldn't be read; *code is nonzero if the read faulted.
bool read_world_guarded(World& w, unsigned long* code) {
    w = World{};
    WorldCall a{&w, false};
    *code = 0;
    if (!guard_call(world_body, &a, code)) {
        w = World{};
        return false;
    }
    if (!a.out) w.valid = false;
    return a.out && w.valid;
}

// The hooks' heartbeats and their modules' switches, and the HUD layer's lease, guarded like every other call.
struct ProbeCall {
    HookId k;
    int kind; // 0 heartbeat, 1 hook_working, 2 hud_status
    uint64_t out;
};
void probe_body(void* c) {
    auto* a = static_cast<ProbeCall*>(c);
    if (a->kind == 0) a->out = g_g->heartbeat(a->k);
    else if (a->kind == 1) a->out = g_g->hook_working(a->k) ? 1 : 0;
    else a->out = g_p->hud_status();
}
// *ok is false if the call faulted.
uint64_t probe(int kind, HookId k, bool* ok) {
    ProbeCall a{k, kind, 0};
    unsigned long code = 0;
    *ok                = guard_call(probe_body, &a, &code);
    return a.out;
}
uint64_t heartbeat_of(HookId k, bool* ok) { return probe(0, k, ok); }
bool working(HookId k) { // a module whose switch can't be read counts as off
    bool ok      = false;
    const bool w = probe(1, k, &ok) != 0;
    return ok && w;
}

// The holds the ledger answers itself (its own state, and the platform's HUD layer); the rest are the game ops'.
Op take_any(Hold h, const Take& t, Record& r, unsigned long* code) {
    *code = 0;
    if (h == HOLD_OPEN) return OP_OK; // the mode is set by open()
    if (h == HOLD_HUD) return hud_hold(1, code);
    return call_op(CALL_TAKE, h, &t, &r, code);
}
Op give_back_any(Hold h, Record& r, unsigned long* code) {
    *code = 0;
    if (h == HOLD_OPEN) {
        if (g_mode.load() != MODE_OFF) {
            g_mode.store(MODE_IDLE, std::memory_order_release);
            g_last_why.store(g_put_why.load(std::memory_order_relaxed), std::memory_order_release);
        }
        g_phase_pub.store(LEAVE_NONE);
        g_count_pub.store(0);
        return OP_OK;
    }
    if (h == HOLD_HUD) return hud_hold(0, code);
    return call_op(CALL_GIVE, h, nullptr, &r, code);
}

// ---- the ledger ------------------------------------------------------------------------------------------------------

// Claims entry e for giving back: ST_HELD or ST_OWED (and ST_PLAIN when plain_ok) to ST_BUSY. `was` gets the state it
// had. False if there is nothing to give back, or another thread has it.
bool claim(Entry& e, int& was, bool plain_ok) {
    int s = e.state.load(std::memory_order_acquire);
    for (;;) {
        if (s == ST_FREE || s == ST_BUSY) return false;
        if (s == ST_PLAIN && !plain_ok) return false;
        if (e.state.compare_exchange_weak(s, ST_BUSY, std::memory_order_acq_rel)) {
            was = s;
            return true;
        }
    }
}

void finish_give(Hold h, Entry& e, Op r, unsigned long code, int was) {
    const HoldDef& d = kDef[h];
    const int tries  = e.tries;
    switch (r) {
    case OP_OK:
    case OP_NOTHING:
    case OP_GONE:
    case OP_CHANGED:
        e.tries = 0;
        e.code  = 0;
        e.state.store(ST_FREE, std::memory_order_release);
        if (r == OP_OK) {
            if (tries) say("%s It took %d tries.", d.back, tries + 1);
            else say_own("%s", d.back);
        } else if (r == OP_NOTHING) say_own("Nothing of Director Mode's was left on %s.", d.name);
        else if (r == OP_GONE) say_own("There's nothing to give back for %s: the world it was held in has gone.", d.name);
        else say_own("The game has changed %s itself since, so Director Mode leaves it as it is.", d.name);
        return;
    default: break;
    }
    // It didn't work: still held as far as anyone knows. The tick tries again, sooner first.
    e.tries    = tries + 1;
    e.code     = code;
    e.next_try = g_ticks.load(std::memory_order_relaxed) + backoff(e.tries);
    e.state.store(was == ST_PLAIN ? ST_PLAIN : ST_OWED, std::memory_order_release);
    if (e.tries != 1 && e.tries % 8 != 0) return;
    if (e.tries > 1)
        say("Giving back %s still doesn't work after %d tries; Director Mode keeps trying.", d.name, e.tries);
    else if (r == OP_FAULT)
        say("Giving back %s failed inside the game (exception 0x%08lX, caught); Director Mode tries again on a later "
            "frame.",
            d.name, code);
    else if (r == OP_PARTIAL)
        say("Only part of %s could be given back; Director Mode tries again on a later frame.", d.name);
    else say("Giving back %s didn't work this time; Director Mode tries again on a later frame.", d.name);
}

// The plain-write fallback. From another thread: only when the tick has stopped and the settings allow it. On the
// game thread: when the game's own call keeps failing (nothing else writes those fields at the same moment there,
// so the plain write is as safe as the call).
void plain_step(Hold h, bool here) {
    Entry& e = g_e[h];
    if (!kDef[h].plain) return;
    int was = ST_FREE;
    if (!claim(e, was, false)) return;
    unsigned long code = 0;
    const Op r         = call_op(CALL_PLAIN, h, nullptr, &e.rec, &code);
    switch (r) {
    case OP_OK:
        e.tries = 0;
        e.state.store(ST_FREE, std::memory_order_release);
        say(here ? "%s Director Mode wrote it directly, as the game's own call kept failing."
                 : "%s Director Mode wrote it directly, from outside the game's frame.",
            kDef[h].back);
        break;
    case OP_HARMLESS:
        if (!here) e.next_try = 0; // the first tick that runs again finishes it
        e.state.store(ST_PLAIN, std::memory_order_release);
        say(here ? "%s Director Mode made its hold harmless where it is, and keeps trying to take it off."
                 : "%s Director Mode made its hold harmless where it is, and takes it off when its frame runs again.",
            kDef[h].back);
        break;
    case OP_NOTHING:
    case OP_GONE:
    case OP_CHANGED: finish_give(h, e, r, 0, was); break;
    default:
        e.state.store(was, std::memory_order_release);
        if (!here || e.tries % 8 == 3)
            say("Director Mode couldn't give back %s %s (%s).", kDef[h].name,
                here ? "by writing it directly either" : "from outside the game's frame",
                r == OP_FAULT ? "an exception, caught" : "it isn't safe to now");
        break;
    }
}

// From another thread, for a hold marked `flag`: the entry goes to ST_PLAIN, so its detour stops at once; nothing in
// the game is touched, and the tick's give-back finishes it.
void flag_step(Hold h) {
    Entry& e = g_e[h];
    int was  = ST_FREE;
    if (!kDef[h].flag || !claim(e, was, false)) return;
    e.next_try = 0;
    e.state.store(ST_PLAIN, std::memory_order_release);
    say_own("%s Director Mode checks the rest when its frame runs again.", kDef[h].back);
}

// One step of the put-back: entry h, if it holds anything. `here`: on the game thread (anything may run); else only a
// hold marked any_thread runs.
void step(Hold h, bool here) {
    // The focus is only ever held with the camera, so wherever the camera goes back, the focus goes first (SPEC 26).
    if (h == HOLD_CAMERA) step(HOLD_FOCUS, here);
    Entry& e = g_e[h];
    if (!here && !kDef[h].any_thread) return;
    int was = ST_FREE;
    if (!claim(e, was, here)) return;
    unsigned long code = 0;
    const Op r         = give_back_any(h, e.rec, &code);
    finish_give(h, e, r, code, was);
    // The pad or the speed, whose give-back has failed three times running: the plain write, here on the game thread.
    if (here && kDef[h].plain && e.tries >= 3 && e.state.load(std::memory_order_acquire) == ST_OWED)
        plain_step(h, true);
}

// Keep this scene (SPEC 10.6): hand lever h over to the game as it is now. Game thread, in the leave's hand-over only.
// Anything keep() won't do is given back as usual.
void keep_step(Hold h) {
    Entry& e = g_e[h];
    int was  = ST_FREE;
    if (!claim(e, was, false)) return;
    unsigned long code = 0;
    const Op r         = call_op(CALL_KEEP, h, nullptr, &e.rec, &code);
    if (r == OP_OK) {
        e.tries = 0;
        e.state.store(ST_FREE, std::memory_order_release);
        say_own(h == HOLD_TIME ? "The time of day stays as you set it, and its clock runs again from there."
                               : "The weather stays as you set it; the game's own weather carries on from it.");
        return;
    }
    e.state.store(was, std::memory_order_release);
    if (r == OP_FAULT)
        say("Keeping %s failed inside the game (exception 0x%08lX, caught), so Director Mode gives it back instead.",
            kDef[h].name, code);
    step(h, true);
}

// Takes hold h (game thread). Holds already on are changed (`again`). A take that faulted or only half worked counts
// as held, so put_back gives it back by comparing. `asked` (may be null) is set once the game is asked: false with a
// false return means the entry was still being given back, by another thread or as owed.
bool take_hold(Hold h, const Take& t, bool* asked = nullptr) {
    Entry& e   = g_e[h];
    int s      = ST_FREE;
    bool again = false;
    if (!e.state.compare_exchange_strong(s, ST_BUSY, std::memory_order_acq_rel)) {
        if (s == ST_HELD && e.state.compare_exchange_strong(s, ST_BUSY, std::memory_order_acq_rel)) again = true;
        else {
            say("Director Mode can't take %s now: it's still being given back.", kDef[h].name);
            return false;
        }
    }
    if (asked) *asked = true;
    Take tt  = t;
    tt.again = again;
    if (!again) {
        e.rec   = Record{};
        e.tries = 0;
    }
    unsigned long code = 0;
    const Op r         = take_any(h, tt, e.rec, &code);
    e.take             = t;
    e.take.again       = false;
    switch (r) {
    case OP_OK: e.state.store(ST_HELD, std::memory_order_release); return true;
    case OP_NOTHING: // already as asked: nothing of Director Mode's to hold (or the hold stays as it was)
        e.state.store(again ? ST_HELD : ST_FREE, std::memory_order_release);
        return true;
    case OP_FAULT:
        e.state.store(ST_HELD, std::memory_order_release);
        say("Taking %s failed inside the game (exception 0x%08lX, caught); Director Mode counts it as held, so that it "
            "is given back.",
            kDef[h].name, code);
        return false;
    case OP_PARTIAL:
        e.state.store(ST_HELD, std::memory_order_release);
        say("Only part of %s could be taken; Director Mode counts it as held, so that it is given back.", kDef[h].name);
        return false;
    default:
        e.state.store(again ? ST_HELD : ST_FREE, std::memory_order_release);
        say("Director Mode couldn't take %s (%s).", kDef[h].name,
            r == OP_REFUSED ? "it isn't possible here, or that part is off"
            : r == OP_GONE  ? "it isn't there in this world"
                            : "the game didn't take the change");
        return false;
    }
}

// SPEC 26: takes the focus hold, or changes what it holds (set_focus each open tick; the re-take after a pause). Only
// with the camera held. It is never fatal: a take the game refuses, or one that half worked, is given back at once
// and turns focus off for the rest of the session, said once (LENS's two rows go grey: feature(HOLD_FOCUS)).
bool focus_take(const Take& t) {
    Entry& e = g_e[HOLD_FOCUS];
    if (!g_feat.hold[HOLD_FOCUS] || g_e[HOLD_CAMERA].state.load(std::memory_order_acquire) != ST_HELD) return false;
    const int s = e.state.load(std::memory_order_acquire);
    if (s != ST_FREE && s != ST_HELD) return false; // still being given back: retry_owed's
    bool asked = false;
    if (take_hold(HOLD_FOCUS, t, &asked)) return true;
    if (!asked) return false; // another thread began giving it back this instant (the watchdog): not a refusal
    if (e.state.load(std::memory_order_acquire) != ST_FREE) step(HOLD_FOCUS, true);
    g_feat.hold[HOLD_FOCUS] = false;
    g_focus_refused.store(true, std::memory_order_release);
    say("Focus and aperture are off for the rest of this session: the game didn't take Director Mode's depth of field "
        "(the lines above say why). Everything else carries on.");
    return false;
}

// Gives back, from a thread that isn't the game's, what is safe there. `plain`: also the plain-write fallbacks.
void elsewhere(Why why, bool plain) {
    if (!not_free()) return;
    g_put_why.store(why, std::memory_order_relaxed);
    say("Giving back from outside the game's frame what can be given back there (%s).", kWhy[why]);
    for (int h = 0; h < HOLD_COUNT; ++h) {
        if (kDef[h].any_thread) step(static_cast<Hold>(h), false);
        else if (kDef[h].flag) flag_step(static_cast<Hold>(h));
        else if (plain && kDef[h].plain) plain_step(static_cast<Hold>(h), false);
    }
    uint32_t left = 0;
    for (int h = 0; h < HOLD_COUNT; ++h) {
        const int s = g_e[h].state.load(std::memory_order_acquire);
        if (s == ST_HELD || s == ST_OWED || s == ST_BUSY) left |= 1u << h;
    }
    if (left) {
        char names[256];
        list_holds(left, names, sizeof names);
        say("Director Mode still holds %s until its frame runs again.", names);
    }
}

void set_phase(int p) {
    if (p == LEAVE_HANDOVER) g_handed = false; // the hand-over runs on the phase's first tick
    g_leave_phase = p;
    g_phase_pub.store(p, std::memory_order_release);
    if (p != LEAVE_COUNTDOWN) g_count_pub.store(0, std::memory_order_release);
}

void clear_session() {
    g_phase    = 0;
    g_settling = false;
    set_phase(LEAVE_NONE);
    for (Entry& e : g_e) e.retake = false;
    g_take_relax.store(false, std::memory_order_relaxed); // a take's relaxed world check never outlives its opening
}

void set_notice(const char* s) {
    g_notice.store(s, std::memory_order_release);
    say("%s", s);
}

// ---- the world checks -------------------------------------------------------------------------------------------

float dist(const float* a, const float* b) {
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}
bool render_ok(int32_t r) { return r == 3 || r == 4 || r == 6; }

// Why world b isn't the world a was (nullptr: it is). SPEC 3.4 and GATE part 4 A. `strict`: B1's re-take test, with
// the car within retake_max_move_m and the game clock within 0.05 s; render mode 7 (photo mode still closing) then
// counts as "wait" rather than a change, and the gate's verdict is the one without the settle terms (gate_retake).
// Not strict: a is the snapshot of the last tick, so the car may have moved as far as its speed carried it in the game
// time between (the world runs during a speed row and the leave's ease).
char g_moved_buf[160];
const char* world_moved(const World& a, const World& b, bool strict) {
    if (!b.valid) return "the game's state can't be read (loading?)";
    if (b.gm != a.gm) return "the game manager is a new one (another world, or the game restarted the session)";
    if (b.sim != a.sim) return "the simulation is a new one";
    if (b.view0 != a.view0) return "view 0 is a new one";
    if (b.mc != a.mc) return "view 0's camera director is a new one";
    if (!b.view0_split) return "the game isn't showing its free-roam view";
    if (b.car != a.car) return "the player's car is a different one";
    if (b.dyn != a.dyn) return "the car's dynamics are new ones (the car was rebuilt)";
    if (b.photo_cam) return "photo mode's camera is on";
    // 1.0 TAKES: while a take plays, the game drives the car (placed at the take's start first, which can be far off)
    // and the cinematic may change the free-roam check, the render mode or the replay stream: the trace logs those
    // (the probe's PR2), and only the world itself changing closes.
    if (!strict && g_take_relax.load(std::memory_order_relaxed)) {
        if (b.track != a.track) {
            std::snprintf(g_moved_buf, sizeof g_moved_buf, "the track changed during a take: %u -> %u", a.track, b.track);
            return g_moved_buf;
        }
        return nullptr;
    }
    if (b.replay && !g_cfg.allow_replay) return "a replay or a rewind plays";
    if (b.track != a.track) {
        std::snprintf(g_moved_buf, sizeof g_moved_buf, "the track changed: %u -> %u", a.track, b.track);
        return g_moved_buf;
    }
    if (b.rec_gen != a.rec_gen) {
        std::snprintf(g_moved_buf, sizeof g_moved_buf, "the replay stream was rebuilt: %u -> %u", a.rec_gen, b.rec_gen);
        return g_moved_buf;
    }
    if (b.rec_mode != a.rec_mode) {
        std::snprintf(g_moved_buf, sizeof g_moved_buf, "the replay mode changed: %u -> %u", a.rec_mode, b.rec_mode);
        return g_moved_buf;
    }
    if (b.ctx != a.ctx) {
        std::snprintf(g_moved_buf, sizeof g_moved_buf, "the event context changed: %u -> %u", a.ctx, b.ctx);
        return g_moved_buf;
    }
    if (!render_ok(b.render) && !(strict && b.render == 7)) {
        std::snprintf(g_moved_buf, sizeof g_moved_buf, "the render mode is %d now", static_cast<int>(b.render));
        return g_moved_buf;
    }
    const float moved = dist(a.pos, b.pos);
    float limit       = g_cfg.retake_max_move_m;
    if (!strict) {
        const double dc = b.clock - a.clock;
        if (dc > 0 && std::isfinite(dc)) limit += static_cast<float>(b.speed_mps * dc * 1.5);
    }
    if (!(moved <= limit)) {
        std::snprintf(g_moved_buf, sizeof g_moved_buf, "the car has moved %.2f m", moved);
        return g_moved_buf;
    }
    if (strict && !(std::fabs(b.clock - a.clock) <= 0.05)) {
        std::snprintf(g_moved_buf, sizeof g_moved_buf, "the game clock moved %+.2f s", b.clock - a.clock);
        return g_moved_buf;
    }
    // Strict (the re-take): the verdict without the settle terms, which the settle step waits for (World.settled).
    const int32_t gate = strict ? b.gate_retake : b.gate;
    if (!b.paused && gate != REFUSE_NONE && !(strict && b.render == 7)) {
        const int v = gate >= 0 && gate < REFUSE_COUNT ? gate : REFUSE_UNKNOWN;
        std::snprintf(g_moved_buf, sizeof g_moved_buf, "the free-roam check now says %s", kVerdict[v]);
        return g_moved_buf;
    }
    return nullptr;
}

// B1's way in: has only the per-tick gate's verdict changed, and only through the settle terms (game control, the
// pause-entry block, a game owner on the stacks)? The dry run's trace (4 November) showed Start taking game control
// a tick before the pause flag (11 to 47 ms), which closed the mode instead of handing back for the pause. The copy
// differs from b only in its verdict, so any other reason world_moved finds is the one it already wrote.
bool only_settle_terms(const World& a, const World& b) {
    if (b.paused || b.gate == REFUSE_NONE || b.gate_retake != REFUSE_NONE) return false;
    World c = b;
    c.gate  = c.gate_retake;
    return world_moved(a, c, false) == nullptr;
}

// While open: are the pad and the speed still Director Mode's? (nullptr: yes.) `speed_changed` says which.
const char* held_changed(bool* speed_changed = nullptr) {
    static const Hold kCheck[] = {HOLD_SPEED, HOLD_MASK};
    if (speed_changed) *speed_changed = false;
    for (Hold h : kCheck) {
        Entry& e = g_e[h];
        if (e.state.load(std::memory_order_acquire) != ST_HELD) continue;
        unsigned long code = 0;
        const Op r         = call_op(CALL_CHECK, h, nullptr, &e.rec, &code);
        if (r == OP_OK || r == OP_NOTHING) continue;
        if (speed_changed) *speed_changed = h == HOLD_SPEED;
        if (r == OP_FAULT) return h == HOLD_SPEED ? "checking the world's speed failed" : "checking the pad failed";
        if (h == HOLD_SPEED) return r == OP_GONE ? "the game manager has gone" : "the game set its own speed";
        return r == OP_GONE ? "the controllers have gone" : "Director Mode's entry has gone from the pad";
    }
    return nullptr;
}

// A hook that stopped (nullptr: none). Game thread, while open or opening.
const char* hooks_went_off() {
    if (g_e[HOLD_CAMERA].state.load() == ST_HELD && !working(HOOK_CAMERA))
        return "the camera override's module switched itself off";
    if (g_feat.hook[HOOK_PAD] && !working(HOOK_PAD)) {
        g_feat.hook[HOOK_PAD] = false; // the next open reads the chord from the controllers' own copy
        return "the pad read's module switched itself off";
    }
    static const HookId kWatch[] = {HOOK_CAMERA, HOOK_PAD};
    for (HookId k : kWatch) {
        const bool watch  = k == HOOK_CAMERA ? g_e[HOLD_CAMERA].state.load() == ST_HELD : g_feat.hook[HOOK_PAD];
        bool ok           = false;
        const uint64_t hb = heartbeat_of(k, &ok);
        if (!ok) return "a hook's run count can't be read (an exception, caught)";
        if (!watch || hb != g_hb_last[k]) {
            g_hb_last[k]  = hb;
            g_hb_quiet[k] = 0;
            continue;
        }
        if (++g_hb_quiet[k] >= g_cfg.hook_quiet_ticks) {
            g_hb_quiet[k] = 0;
            if (k == HOOK_PAD) g_feat.hook[HOOK_PAD] = false;
            return k == HOOK_CAMERA ? "the camera override's hook (CMultiCam::PostUpdate) has stopped running"
                                    : "the pad read's hook has stopped running";
        }
    }
    // The replay rate's hook only runs while a replay plays, so it can't be watched; if its module switched itself
    // off, the rate is the replay controls' own already, and only the ledger's entry is left to clear.
    if (g_e[HOLD_DVR].state.load() == ST_HELD && !working(HOOK_DVR)) step(HOLD_DVR, true);
    return nullptr;
}

// ---- opening, pausing, leaving -------------------------------------------------------------------------------------

void close_changed() {
    put_back(WHY_WORLD);
    set_notice(kClosedChanged);
}

// A request from another thread arrived while opening (or the mode was closed from there): put back now.
bool aborting() {
    const int r = take_request();
    if (r >= 0) {
        put_back(static_cast<Why>(r));
        return true;
    }
    const int m = g_mode.load(std::memory_order_acquire);
    if (m != MODE_OPENING && m != MODE_AWAY && m != MODE_OPEN) {
        put_back(WHY_OPEN_FAILED);
        return true;
    }
    return false;
}

void fail_open(Hold h) {
    say("Director Mode doesn't open: it couldn't take %s.", kDef[h].name);
    put_back(WHY_OPEN_FAILED);
}

void advance_open(uint64_t n) {
    if (g_phase == 1) {
        // The camera override has to have reached the game once (its detour ran with the hold on) before the world
        // freezes and the pad goes: a dead camera hook must never leave a frozen world with a dead pad.
        bool ok = false;
        if (heartbeat_of(HOOK_CAMERA, &ok) == g_open_cam_hb || !ok) {
            if (n - g_phase_tick >= static_cast<uint64_t>(g_cfg.hook_quiet_ticks)) {
                say("Director Mode doesn't open: its camera override never reached the game.");
                put_back(WHY_HOOK_OFF);
            }
            return;
        }
        if (g_cfg.freeze_on_open) {
            Take t{};
            t.value = 0.0f;
            if (!take_hold(HOLD_SPEED, t)) return fail_open(HOLD_SPEED);
            if (aborting()) return;
        }
        Take m{};
        m.mask = g_cfg.mask;
        m.set  = g_cfg.mask_set;
        if (!take_hold(HOLD_MASK, m)) return fail_open(HOLD_MASK);
        if (aborting()) return;
        g_phase      = 2;
        g_phase_tick = n;
        return;
    }
    if (g_phase == 2) {
        if (const char* why = held_changed()) {
            say("Director Mode doesn't open: %s.", why);
            put_back(WHY_OPEN_FAILED);
            return;
        }
        int m = MODE_OPENING;
        if (!g_mode.compare_exchange_strong(m, MODE_OPEN)) return; // closed from elsewhere: the request does the rest
        g_phase      = 0;
        g_entry_wait = false;
        say(g_cfg.freeze_on_open ? "Director Mode is open: the world is frozen and the camera is yours."
                                 : "Director Mode is open: the camera is yours.");
    }
}

// B1: the game paused. The camera, the replay rate, the pad and the speed go back to the game (the pause holds the
// simulation by itself, CGameManager+0x29), the rest stays, and the first unpaused tick decides.
void hand_back_pause_set(bool* clean_out) {
    bool clean = true;
    // The focus goes back with the camera (step gives it back first, before this loop reaches it), and is taken
    // again with it (retake_begin).
    Entry& fo = g_e[HOLD_FOCUS];
    fo.retake = fo.retake || fo.state.load(std::memory_order_acquire) == ST_HELD;
    for (int h = 0; h < HOLD_COUNT; ++h) {
        if (!kDef[h].pause_set) continue;
        Entry& e    = g_e[h];
        const int s = e.state.load(std::memory_order_acquire);
        if (s == ST_FREE) continue;
        e.retake = e.retake || s == ST_HELD;
        step(static_cast<Hold>(h), true);
        if (e.state.load(std::memory_order_acquire) != ST_FREE) clean = false;
    }
    *clean_out = clean;
}

void pause_hand_back(const World& w) {
    int m = MODE_OPEN;
    if (!g_mode.compare_exchange_strong(m, MODE_AWAY)) return;
    g_pause_world = w;
    g_pause_ms    = now();
    g_settling    = false;
    const World& s = g_open_world;
    say("The game paused, so Director Mode gives the camera, the pad and the world's speed back to the game for now "
        "and keeps the rest. Snapshot: car at (%.1f, %.1f, %.1f), track %u, stream %u, clock %.2f s.",
        s.pos[0], s.pos[1], s.pos[2], s.track, s.rec_gen, s.clock);
    hand_back_pause_set(&g_pause_clean);
    // 0.3.8: a pause during a take (takes.cpp ends the take with it). The game was driving the car, so by this first
    // paused tick it is past the last snapshot (2.6 m at 200 km/h on 12 November, and Director Mode closed when the
    // game carried on): the re-take test measures from here. And the world is taken frozen again, not at the take's
    // speed, so the car stands through the settle step as it does after any other pause.
    if (g_take_relax.load(std::memory_order_relaxed)) {
        say_own("The pause came during a take: the car is %.2f m past the last snapshot, and the world will be frozen "
                "when the game carries on.",
                dist(g_open_world.pos, w.pos));
        std::memcpy(g_open_world.pos, w.pos, sizeof g_open_world.pos);
        g_open_world.clock         = w.clock;
        g_e[HOLD_SPEED].take.value = 0.0f;
    }
}

// The settle step's end: the mask goes on again and Director Mode is open (GATE part 4 B, SPEC 3.5).
void settle_done(uint64_t n) {
    Entry& m = g_e[HOLD_MASK];
    if (m.retake) {
        m.retake = false;
        if (!take_hold(HOLD_MASK, m.take)) {
            say("Director Mode couldn't take the pad again after the pause, so it closes.");
            put_back(WHY_OPEN_FAILED);
            return;
        }
        if (aborting()) return;
    }
    g_settling   = false;
    g_entry_wait = false;
    int mode     = MODE_AWAY;
    if (!g_mode.compare_exchange_strong(mode, MODE_OPEN)) return;
    g_quiet = g_cfg.quiet_frames;
    say_own("The game settled %llu ticks after it carried on.", static_cast<unsigned long long>(n - g_settle_tick0));
    say("The game carried on and nothing had changed, so Director Mode has the camera, the pad and the world's speed "
        "again.");
}

// Each tick of the settle step: the world must stay the same, and the game must settle within settle_ticks.
void retake_settle(const World& w, uint64_t n) {
    if (const char* why = world_moved(g_open_world, w, true)) {
        say("The game carried on, but %s.", why);
        close_changed();
        return;
    }
    if (const char* why = held_changed()) {
        say("The game carried on, but %s.", why);
        close_changed();
        return;
    }
    if (w.settled && render_ok(w.render)) {
        settle_done(n);
        return;
    }
    if (n - g_settle_tick0 >= static_cast<uint64_t>(g_cfg.settle_ticks)) {
        say("The game carried on but didn't settle within %d ticks (game control, the pause-entry block or a game "
            "owner on the pad), so Director Mode closes.",
            g_cfg.settle_ticks);
        close_changed();
    }
}

// The first unpaused tick (GATE part 4 A): the same world, then the speed and the camera at once (before the game
// update), and the mask once the game has settled.
void retake_begin(const World& w, uint64_t n) {
    const char* why = !g_pause_clean ? "not everything could be given back for the pause"
                                     : world_moved(g_open_world, w, true);
    const double away = static_cast<double>(now() - g_pause_ms) / 1000.0;
    if (why) {
        say("The game carried on after %.1f s, but %s.", away, why);
        close_changed();
        return;
    }
    say_own("The game carried on after %.1f s. Same world: the car moved %.2f m, track %u, stream %u, clock %+.2f s, "
            "context %u, render %d. Director Mode takes the camera and the world's speed again and waits for the game "
            "to settle before the pad.",
            away, dist(g_open_world.pos, w.pos), w.track, w.rec_gen, w.clock - g_open_world.clock, w.ctx,
            static_cast<int>(w.render));
    static const Hold kRetake[] = {HOLD_CAMERA, HOLD_DVR, HOLD_SPEED}; // the opening order; the mask after settling
    for (Hold h : kRetake) {
        Entry& e = g_e[h];
        if (!e.retake) continue;
        e.retake = false;
        if (!take_hold(h, e.take)) {
            say("Director Mode couldn't take %s again after the pause, so it closes.", kDef[h].name);
            put_back(WHY_OPEN_FAILED);
            return;
        }
        if (aborting()) return;
    }
    Entry& fo = g_e[HOLD_FOCUS]; // with the camera back, the depth of field it had (SPEC 26); refused, the mode stays
    if (fo.retake) {
        fo.retake = false;
        focus_take(fo.take);
    }
    g_settling     = true;
    g_settle_tick0 = n;
    retake_settle(w, n);
}

void retry_owed(uint64_t n) {
    if (g_in_put_back) return;
    bool any = false;
    for (int h = 0; h < HOLD_COUNT; ++h) {
        Entry& e    = g_e[h];
        const int s = e.state.load(std::memory_order_acquire);
        if ((s == ST_OWED || s == ST_PLAIN) && n >= e.next_try) {
            step(static_cast<Hold>(h), true);
            any = true;
        }
    }
    if (any && !not_free()) say("Everything is back.");
}

// ---- the leave phases (SPEC 3.6) ---------------------------------------------------------------------------------------

// The hand-over: the pad, the camera, the levers (kept or given back) and the HUD go back; OPEN and the speed stay.
void handover() {
    say_own("Leaving Director Mode: the pad, the camera, the scene and the game's HUD go back first.");
    static const Hold kFirst[] = {HOLD_MASK, HOLD_CAMERA};
    for (Hold h : kFirst) step(h, true);
    static const Hold kLevers[] = {HOLD_TRAFFIC, HOLD_LABELS, HOLD_LINE, HOLD_WEATHER, HOLD_TIME};
    for (Hold h : kLevers) {
        if (g_e[h].state.load() == ST_FREE) continue;
        if (g_keep_scene && (h == HOLD_TIME || h == HOLD_WEATHER)) keep_step(h);
        else step(h, true);
    }
    step(HOLD_HUD, true);
}

double smoothstep(double u) {
    u = u < 0 ? 0 : u > 1 ? 1 : u;
    return u * u * (3.0 - 2.0 * u);
}

// Runs the leave as far as it can go this tick (phases of no length run through at once).
void advance_leave() {
    for (int guard = 0; guard < 8 && g_mode.load() == MODE_LEAVING; ++guard) {
        const uint64_t t = now();
        switch (g_leave_phase) {
        case LEAVE_RELEASE:
            if (g_leave_held && t - g_leave_t0 < g_cfg.release_wait_ms) return;
            if (g_leave_held && g_cfg.release_wait_ms)
                say_own("The leave buttons are still held after %.1f s, so Director Mode leaves anyway.",
                        static_cast<double>(g_cfg.release_wait_ms) / 1000.0);
            set_phase(LEAVE_HANDOVER);
            break;
        case LEAVE_HANDOVER: {
            if (!g_handed) {
                handover();
                g_handed    = true;
                g_hand_t0   = t;
                g_hand_said = false;
            }
            // The pad before the speed (SPEC 3.6): while the mask is still on, the world stays as it is, and the
            // tick's retries (with the plain in-place write after three) make it harmless. If even that hasn't
            // worked within a second, everything goes back at once rather than leaving the world frozen.
            const int ms = g_e[HOLD_MASK].state.load(std::memory_order_acquire);
            if (ms != ST_FREE && ms != ST_PLAIN) {
                if (t - g_hand_t0 < kMaskWaitMs) {
                    if (!g_hand_said) {
                        g_hand_said = true;
                        say_own("The pad mask didn't come off at the hand-over, so the world waits for it.");
                    }
                    return;
                }
                say("The pad mask still couldn't be taken off after %.1f s, so Director Mode puts everything back at "
                    "once.",
                    static_cast<double>(kMaskWaitMs) / 1000.0);
                put_back(WHY_LEAVE);
                return;
            }
            Entry& s = g_e[HOLD_SPEED];
            const bool held = s.state.load() == ST_HELD;
            g_leave_from    = held ? s.rec.wrote : 0.0f;
            g_leave_to      = held ? s.rec.before : 0.0f;
            g_leave_t0      = t;
            // CountdownKmh=0 always counts down (even at rest), -1 never (SPEC 12.1).
            if (held && g_cfg.countdown_mps >= 0 && g_leave_car_mps >= g_cfg.countdown_mps) {
                set_phase(LEAVE_COUNTDOWN);
                g_count_pub.store(3, std::memory_order_release);
                say_own("The car was moving at %.0f km/h, so the world comes back after a 3-2-1.",
                        g_leave_car_mps * 3.6);
                return;
            }
            set_phase(LEAVE_EASE);
            break;
        }
        case LEAVE_COUNTDOWN: {
            const uint64_t step_ms = g_cfg.countdown_step_ms ? g_cfg.countdown_step_ms : 1;
            const uint64_t k       = (t - g_leave_t0) / step_ms;
            if (k < 3) {
                g_count_pub.store(static_cast<int>(3 - k), std::memory_order_release);
                return;
            }
            g_leave_t0 = t;
            set_phase(LEAVE_EASE);
            break;
        }
        case LEAVE_EASE: {
            Entry& s = g_e[HOLD_SPEED];
            if (g_cfg.resume_ease_ms == 0 || s.state.load() != ST_HELD || !(g_leave_to >= 0.0f) ||
                g_leave_to == g_leave_from) {
                put_back(WHY_LEAVE);
                return;
            }
            const double u = static_cast<double>(t - g_leave_t0) / g_cfg.resume_ease_ms;
            if (u >= 1.0) {
                put_back(WHY_LEAVE);
                return;
            }
            Take tk{};
            tk.value = static_cast<float>(g_leave_from + (g_leave_to - g_leave_from) * smoothstep(u));
            if (!take_hold(HOLD_SPEED, tk)) {
                say("Easing the world's speed back didn't work, so Director Mode gives it back at once.");
                put_back(WHY_LEAVE);
            }
            return;
        }
        default: put_back(WHY_LEAVE); return;
        }
    }
}

DWORD WINAPI watchdog_main(LPVOID) {
    while (!g_stop.load(std::memory_order_acquire)) {
        Sleep(g_cfg.watchdog_period_ms ? g_cfg.watchdog_period_ms : 250);
        if (g_stop.load(std::memory_order_acquire)) break;
        watchdog_poll();
    }
    return 0;
}

void reset_all() {
    for (Entry& e : g_e) {
        e.state.store(ST_FREE);
        e.rec      = Record{};
        e.take     = Take{};
        e.tries    = 0;
        e.next_try = 0;
        e.code     = 0;
        e.retake   = false;
    }
    g_feat = Features{};
    g_ready.store(false);
    g_mode.store(MODE_OFF);
    g_request.store(0);
    g_tick_tid.store(0);
    g_last_tick_ms.store(0);
    g_ticks.store(0);
    g_notice.store("");
    g_stall1.store(false);
    g_stall2.store(false);
    g_put_why.store(WHY_LEAVE);
    g_last_why.store(-1);
    g_phase_pub.store(LEAVE_NONE);
    g_count_pub.store(0);
    g_focus_refused.store(false);
    g_in_put_back  = false;
    g_seen_tick    = false;
    g_front        = false;
    g_paused       = false;
    g_quiet        = 0;
    g_phase        = 0;
    g_phase_tick   = 0;
    g_open_cam_hb  = 0;
    g_open_world   = World{};
    g_pause_world  = World{};
    g_pause_ms     = 0;
    g_pause_clean  = false;
    g_settling     = false;
    g_settle_tick0 = 0;
    g_entry_wait   = false;
    g_entry_tick0  = 0;
    g_leave_held   = false;
    g_leave_phase  = LEAVE_NONE;
    g_leave_t0     = 0;
    g_leave_from = g_leave_to = 0;
    g_leave_car_mps           = 0;
    g_handed                  = false;
    g_hand_t0                 = 0;
    g_hand_said               = false;
    g_keep_scene              = false;
    g_key_tick                = 0;
    g_world_faults            = 0;
    g_put_faults              = 0;
    for (int k = 0; k < HOOK_COUNT; ++k) {
        g_hb_last[k]  = 0;
        g_hb_quiet[k] = 0;
    }
}

struct PrepCall {
    Features* f;
    bool out;
};
void prep_body(void* c) {
    auto* a = static_cast<PrepCall*>(c);
    a->out  = g_g->prepare(*a->f);
}

struct PutCall {
    Why why;
};
void put_body(void* c) { put_back(static_cast<PutCall*>(c)->why); }

struct TickCall {
    const TickInfo* t;
};
void tick_body(void* c) { tick(*static_cast<TickCall*>(c)->t); }

} // namespace

// ---- public ----------------------------------------------------------------------------------------------------------

uint32_t not_free() {
    uint32_t bits = 0;
    for (int h = 0; h < HOLD_COUNT; ++h)
        if (g_e[h].state.load(std::memory_order_acquire) != ST_FREE) bits |= 1u << h;
    return bits;
}

bool start(PlatformOps* p, GameOps* g, const Config& c) {
    if (g_watchdog) shutdown();
    reset_all();
    g_p   = p;
    g_g   = g;
    g_cfg = c;
    if (!p || !g) return false;
    const uint32_t api = p->api_version();
    if (api < 9) {
        say("Director Mode stays off: it needs FH2 Mod Platform 2.8.0 or later (API 9), and this one offers API %u.",
            api);
        return false;
    }
    if (p->playing_online()) {
        say("Director Mode stays off: it's for offline play, and this game was started for online play.");
        return false;
    }
    if (!p->game_base()) { // 1.0: any mapping will do (Proton and Wine move the game); D4 wanted 0x140000000
        say("Director Mode stays off: the game's code isn't ready.");
        return false;
    }
    Features f{};
    PrepCall a{&f, false};
    unsigned long code = 0;
    if (!guard_call(prep_body, &a, &code)) {
        say("Director Mode stays off: checking the game's code failed (exception 0x%08lX, caught).", code);
        p->disable_all();
        return false;
    }
    const char* miss = !a.out               ? "the game's code isn't as expected"
                     : !f.hook[HOOK_TICK]   ? "its frame hook (CControllerManager::Update) couldn't be made"
                     : !f.hook[HOOK_CAMERA] ? "its camera hook (CMultiCam::PostUpdate) couldn't be made"
                     : !f.hold[HOLD_MASK]   ? "the controllers' input contexts aren't as expected"
                     : !f.hold[HOLD_SPEED]  ? "the game speed's code isn't as expected"
                                            : nullptr;
    if (miss) {
        say("Director Mode stays off: %s.", miss);
        p->disable_all(); // the hooks were made switched off; this only makes sure
        return false;
    }
    g_feat = f;
    // One enable for every hook (the platform pauses the game's threads once). When it returns 0, the hooks it
    // managed to switch on stay on, so all of them are switched off again. Until the ready flag below, every detour
    // passes straight through.
    if (p->enable_all() != 1) {
        p->disable_all();
        say("Director Mode stays off: the platform couldn't switch all of its hooks on, so it switched every one of "
            "them off again.");
        return false;
    }
    g_mode.store(MODE_IDLE, std::memory_order_release);
    g_ready.store(true, std::memory_order_release);
    say("Director Mode is ready.%s", f.hook[HOOK_PAD] ? "" : " Its chord is read from the controllers' own copy.");
    if (c.watchdog_thread) {
        g_stop.store(false);
        g_watchdog = CreateThread(nullptr, 0, watchdog_main, nullptr, 0, nullptr);
        if (!g_watchdog) say("Director Mode's watchdog thread couldn't start, so only its frame can put things back.");
    }
    return true;
}

void shutdown() {
    g_stop.store(true, std::memory_order_release);
    if (g_watchdog) {
        WaitForSingleObject(g_watchdog, 5000);
        CloseHandle(g_watchdog);
        g_watchdog = nullptr;
    }
    g_ready.store(false);
    g_mode.store(MODE_OFF);
}

namespace {
// put_back's body, run under guard_call by put_back (which owns g_in_put_back).
bool put_back_run(Why why) {
    g_put_why.store(why, std::memory_order_relaxed);
    if (why == WHY_KEY) g_key_tick = g_ticks.load(std::memory_order_relaxed);
    if (!not_free()) {
        const int m = g_mode.load();
        if (m != MODE_OFF && m != MODE_IDLE) {
            g_mode.store(MODE_IDLE);
            g_last_why.store(why);
        }
        clear_session();
        say("Nothing to put back (%s).", kWhy[why]);
        return true;
    }
    say("Putting everything back (%s).", kWhy[why]);
    for (int h = 0; h < HOLD_COUNT; ++h) step(static_cast<Hold>(h), true);
    clear_session();
    if (g_e[HOLD_OPEN].state.load() == ST_FREE) {
        const int m = g_mode.load();
        if (m != MODE_OFF && m != MODE_IDLE) {
            g_mode.store(MODE_IDLE);
            g_last_why.store(why);
        }
    }
    const uint32_t owed = not_free();
    if (owed) {
        char names[256];
        list_holds(owed, names, sizeof names);
        say("Everything else is back; Director Mode keeps trying to give back %s.", names);
    } else say("Everything is back.");
    return owed == 0;
}

struct PutRun {
    Why why;
    bool out;
};
void put_run_body(void* c) {
    auto* a = static_cast<PutRun*>(c);
    a->out  = put_back_run(a->why);
}
} // namespace

bool put_back(Why why) {
    if (!g_p || !g_g) return false;
    if (!on_game_thread()) {
        request_put_back(why, false);
        return false;
    }
    if (g_in_put_back) { // a nested call (from inside a step): the running put-back, or the next tick, finishes it
        post(why);
        return false;
    }
    // The body runs under its own guard, so g_in_put_back is cleared on every way out: a fault in its own code (a
    // log line, say) must not leave every later put-back only posting its request, whoever called this one (the
    // session's frame, the tick's fault path, or the ledger itself).
    g_in_put_back = true;
    PutRun run{why, false};
    unsigned long code = 0;
    const bool ran     = guard_call(put_run_body, &run, &code);
    g_in_put_back      = false;
    if (ran) return run.out;
    if (g_put_faults++ % 600 == 0)
        say("Putting everything back failed (exception 0x%08lX, caught); the next frame tries again.", code);
    post(why);
    return false;
}

void request_put_back(Why why, bool post_only) {
    post(why);
    // Once a session: which thread the page's callback runs on (mechanics item 6): if it's the tick's thread, a later
    // version may give back from the page itself.
    static std::atomic<bool> said{false};
    if (why == WHY_PAGE && g_p && !said.exchange(true))
        say("Put everything back now came on %s.",
            on_game_thread() ? "the game's own thread (the tick's)" : "a thread that isn't the tick's");
    if (post_only || !g_p || !g_ready.load(std::memory_order_acquire) || on_game_thread()) return;
    const uint64_t last = g_last_tick_ms.load(std::memory_order_acquire);
    const uint64_t t    = g_p->now_ms();
    if (!last || t < last) return;
    const uint64_t quiet = t - last;
    if (quiet < g_cfg.tick_stale_ms) return; // the tick is alive: it does it all within a frame
    elsewhere(why, g_cfg.emergency_any_thread && quiet >= g_cfg.emergency_ms);
}

void watchdog_poll() {
    if (!g_p || !g_ready.load(std::memory_order_acquire)) return;
    const uint64_t last = g_last_tick_ms.load(std::memory_order_acquire);
    if (!last || !not_free()) return;
    const uint64_t t = g_p->now_ms();
    if (t < last) return;
    const uint64_t quiet = t - last;
    if (quiet >= g_cfg.tick_stale_ms && !g_stall1.exchange(true)) {
        say("Director Mode's frame hasn't run for %.1f s.", static_cast<double>(quiet) / 1000.0);
        post(WHY_TICK_STOPPED);
        elsewhere(WHY_TICK_STOPPED, false);
    }
    if (quiet >= g_cfg.emergency_ms && !g_stall2.exchange(true)) {
        if (g_cfg.emergency_any_thread) elsewhere(WHY_TICK_STOPPED, true);
        else if (not_free() & ((1u << HOLD_MASK) | (1u << HOLD_SPEED)))
            say("The pad and the world's speed can only be given back on the game's own frame, which hasn't run for "
                "%.0f s. If the car doesn't respond, restart the game.",
                static_cast<double>(quiet) / 1000.0);
    }
}

void tick(const TickInfo& t) {
    g_tick_tid.store(GetCurrentThreadId(), std::memory_order_release);
    const uint64_t n  = g_ticks.fetch_add(1, std::memory_order_relaxed) + 1;
    const uint64_t ms = g_p ? g_p->now_ms() : 0;
    g_last_tick_ms.store(ms ? ms : 1, std::memory_order_release);
    if (!g_ready.load(std::memory_order_acquire) || !g_g) return;
    if (g_stall1.load()) {
        g_stall1.store(false);
        g_stall2.store(false);
        say("Director Mode's frame is running again.");
    }
    // Focus and pause, for the input gate (mechanics 5): quiet for a few frames after either comes back.
    if (g_quiet > 0) --g_quiet;
    if (t.front && !g_front && g_seen_tick) g_quiet = g_cfg.quiet_frames; // the first tick isn't a return
    g_front      = t.front;
    g_seen_tick  = true;
    g_leave_held = t.leave_held;
    World w{};
    unsigned long code = 0;
    const bool have    = read_world_guarded(w, &code);
    if (code) {
        if (g_world_faults++ % 600 == 0) say("Reading the game's state failed (exception 0x%08lX, caught).", code);
        if (not_free()) put_back(WHY_FAULT);
        return;
    }
    const bool paused = have && w.paused;
    if (g_paused && !paused) g_quiet = g_cfg.quiet_frames;
    g_paused = paused;

    // Requests from other threads, and the emergency key seen here. Never gated: they only give back. The tick's own
    // Ctrl+Backspace and the platform's hotkey for it are one press: the second, within a second of the first and
    // with nothing taken since, is dropped instead of logging "Nothing to put back".
    const uint32_t word = g_request.exchange(0, std::memory_order_acq_rel);
    auto key_dup        = [&] { return g_key_tick && n - g_key_tick <= 60 && !not_free(); };
    if (word && !(word == (1u << WHY_KEY) && key_dup())) put_back(static_cast<Why>(lowest_why(word)));
    if (t.key_put_back && !key_dup()) put_back(WHY_KEY);
    retry_owed(n);

    const int m = g_mode.load(std::memory_order_acquire);
    // Closed from another thread while something is still held that only this frame can give back: the watchdog's
    // give-back sets the mode idle and leaves the pad and the speed "until its frame runs again". If that lands in
    // the middle of a leave, the leave's phases stop with the speed still held, and a request posted at the same
    // moment can be read before it's made (the threads stress case, 1 run in 10). So this frame gives back whatever
    // is still held whenever the mode is idle, request or not. Owed and plain entries are retry_owed's.
    if (m == MODE_IDLE && !g_in_put_back) {
        bool held = false;
        for (int h = 0; h < HOLD_COUNT && !held; ++h)
            held = g_e[h].state.load(std::memory_order_acquire) == ST_HELD;
        if (held) {
            say_own("Director Mode was closed from outside its frame with something still held, so this frame gives "
                    "it back.");
            put_back(static_cast<Why>(g_put_why.load(std::memory_order_relaxed)));
            return;
        }
    }
    if (m == MODE_OFF || m == MODE_IDLE) return;
    if (g_e[HOLD_HUD].state.load() == ST_HELD) { // the HUD layer's lease
        bool ok = false;
        probe(2, HOOK_TICK, &ok);
    }
    if (const char* off = hooks_went_off()) {
        say("Director Mode closes: %s.", off);
        put_back(WHY_HOOK_OFF);
        return;
    }
    switch (m) {
    case MODE_OPENING: {
        const char* why = have ? (w.paused ? "the game paused" : world_moved(g_open_world, w, false))
                               : "the game's state can't be read";
        if (why) {
            say("Director Mode doesn't open: %s.", why);
            put_back(have && w.paused ? WHY_PAUSE : WHY_WORLD);
            return;
        }
        g_open_world = w;
        advance_open(n);
        break;
    }
    case MODE_OPEN: {
        if (have && w.paused) {
            if (g_entry_wait)
                say_own("The game paused %llu %s after it took control of the car.",
                        static_cast<unsigned long long>(n - g_entry_tick0), n - g_entry_tick0 == 1 ? "tick" : "ticks");
            g_entry_wait = false;
            pause_hand_back(w);
            break;
        }
        const char* why = have ? world_moved(g_open_world, w, false) : "the game's state can't be read";
        // Only the settle terms changed: the game may be on its way into a pause, so wait for its flag before
        // closing. The snapshot isn't refreshed meanwhile, and held_changed still closes on a real change.
        if (why && have && only_settle_terms(g_open_world, w)) {
            if (!g_entry_wait) {
                g_entry_wait  = true;
                g_entry_tick0 = n;
            }
            if (n - g_entry_tick0 < static_cast<uint64_t>(g_cfg.pause_entry_ticks)) {
                if (const char* hc = held_changed()) {
                    g_entry_wait = false;
                    say("Director Mode closes: %s.", hc);
                    close_changed();
                }
                break;
            }
            g_entry_wait = false;
            say("Director Mode closes: %s, and the game didn't pause within %d ticks.", why, g_cfg.pause_entry_ticks);
            close_changed();
            break;
        }
        if (g_entry_wait && !why)
            say_own("The game let go of the car %llu %s later without pausing, so Director Mode carries on.",
                    static_cast<unsigned long long>(n - g_entry_tick0), n - g_entry_tick0 == 1 ? "tick" : "ticks");
        g_entry_wait = false;
        if (!why) why = held_changed();
        if (why) {
            say("Director Mode closes: %s.", why);
            close_changed();
            break;
        }
        g_open_world = w;
        break;
    }
    case MODE_AWAY:
        if (have && w.paused) {
            if (g_settling) { // paused again before the game settled: the speed and the camera go back again
                g_settling = false;
                say_own("The game paused again before it settled, so Director Mode gives the camera and the world's "
                        "speed back again.");
                bool clean = true;
                hand_back_pause_set(&clean);
                g_pause_clean = g_pause_clean && clean;
            }
            break;
        }
        if (!have) {
            say("The game carried on, but its state can't be read.");
            close_changed();
            break;
        }
        if (g_settling) retake_settle(w, n);
        else retake_begin(w, n);
        break;
    case MODE_LEAVING: {
        const char* why = have ? (w.paused ? "the game paused" : world_moved(g_open_world, w, false))
                               : "the game's state can't be read";
        if (why) {
            say_own("Director Mode was leaving, but %s, so it puts everything back at once.", why);
            put_back(have && w.paused ? WHY_PAUSE : WHY_WORLD);
            break;
        }
        bool speed = false;
        if (const char* hc = held_changed(&speed)) {
            if (speed && g_leave_phase == LEAVE_EASE) {
                say_own("The game set its own speed while the world came back, so Director Mode stops easing it.");
                put_back(WHY_LEAVE);
            } else {
                say_own("Director Mode was leaving, but %s, so it puts everything back at once.", hc);
                put_back(WHY_WORLD);
            }
            break;
        }
        g_open_world    = w;
        g_leave_car_mps = w.speed_mps;
        advance_leave();
        break;
    }
    default: break;
    }
}

void tick_guarded(const TickInfo& t) {
    TickCall a{&t};
    unsigned long code = 0;
    if (guard_call(tick_body, &a, &code)) return;
    g_in_put_back = false; // put_back clears it on every way out; this only makes sure of it
    say("Director Mode's frame work failed (exception 0x%08lX, caught), so it puts everything back.", code);
    PutCall pc{WHY_FAULT};
    unsigned long code2 = 0;
    if (!guard_call(put_body, &pc, &code2)) {
        say("Putting everything back failed too (exception 0x%08lX, caught); the next frame tries again.", code2);
        post(WHY_FAULT);
    }
}

bool open() {
    if (!g_ready.load(std::memory_order_acquire)) {
        if (g_p) say("Director Mode is off (the lines above say why).");
        return false;
    }
    if (!on_game_thread()) {
        say("Director Mode opens only from its frame, on the game's thread.");
        return false;
    }
    const int m = g_mode.load();
    if (m != MODE_IDLE) {
        say(m == MODE_OPEN ? "Director Mode is already open." : "Director Mode is busy opening or closing.");
        return false;
    }
    if (const uint32_t owed = not_free()) {
        char names[256];
        list_holds(owed, names, sizeof names);
        say("Director Mode can't open yet: it is still giving back %s.", names);
        return false;
    }
    if (g_paused || !g_front || g_quiet > 0) {
        say("Director Mode doesn't open while the game is paused or in the background, or for a moment after.");
        return false;
    }
    World w{};
    unsigned long code = 0;
    if (!read_world_guarded(w, &code)) {
        say("Director Mode can't open: the game's state can't be read (not in the world yet, or loading).");
        return false;
    }
    const char* no = w.paused                        ? "the game is paused"
                   : !w.free_roam                    ? "it works in free roam only; finish or leave the event first"
                   : w.replay && !g_cfg.allow_replay ? "a replay or a rewind plays"
                   : w.photo_cam                     ? "photo mode is open"
                   : !w.view0_split                  ? "the game isn't showing its free-roam view"
                   : !working(HOOK_CAMERA)           ? "its camera hook is off"
                                                     : nullptr;
    if (no) {
        say("Director Mode can't open: %s.", no);
        return false;
    }
    int idle = MODE_IDLE;
    if (!g_mode.compare_exchange_strong(idle, MODE_OPENING)) return false;
    g_notice.store("");
    g_open_world = w;
    g_phase      = 1;
    g_phase_tick = g_ticks.load();
    g_keep_scene = false;
    set_phase(LEAVE_NONE);
    say("Director Mode is opening.");
    take_hold(HOLD_OPEN, Take{});
    if (!take_hold(HOLD_HUD, Take{}) && g_e[HOLD_HUD].state.load() == ST_FREE)
        say("The game's HUD stays on: the HUD layer refused the hold.");
    if (aborting()) return false;
    if (!take_hold(HOLD_CAMERA, Take{})) {
        fail_open(HOLD_CAMERA);
        return false;
    }
    bool hb_ok    = false;
    g_open_cam_hb = heartbeat_of(HOOK_CAMERA, &hb_ok);
    if (!hb_ok) { // without the count, phase 1 couldn't tell that the camera override reached the game
        say("Director Mode doesn't open: its camera hook's run count can't be read (an exception, caught).");
        put_back(WHY_OPEN_FAILED);
        return false;
    }
    if (aborting()) return false;
    return true;
}

bool leave() {
    if (!on_game_thread()) {
        request_put_back(WHY_LEAVE, false);
        return true;
    }
    switch (g_mode.load()) {
    case MODE_OPEN: {
        int m = MODE_OPEN;
        if (!g_mode.compare_exchange_strong(m, MODE_LEAVING)) return false;
        g_leave_t0      = now();
        g_leave_car_mps = g_open_world.speed_mps;
        // The leave input was pressed just now, and the tick's TickInfo.leave_held is a frame behind it: count it as
        // held until a tick says it's been let go (B7).
        g_leave_held = true;
        set_phase(LEAVE_RELEASE);
        say("Leaving Director Mode.");
        advance_leave();
        return true;
    }
    case MODE_OPENING:
    case MODE_AWAY: put_back(WHY_LEAVE); return true;
    case MODE_LEAVING: return true;
    default:
        if (not_free()) put_back(WHY_LEAVE);
        return false;
    }
}

bool take_lever(Hold h, const Take& t) {
    if (!g_ready.load() || !on_game_thread()) return false;
    const bool lever = (h >= HOLD_TRAFFIC && h <= HOLD_TIME) || h == HOLD_DVR;
    if (!lever) {
        say("That isn't one of Director Mode's scene rows.");
        return false;
    }
    if (g_mode.load() != MODE_OPEN) {
        say("Director Mode changes %s only while it's open.", kDef[h].name);
        return false;
    }
    if (!g_feat.hold[h] || (h == HOLD_DVR && !g_feat.hook[HOOK_DVR])) {
        say("Director Mode can't change %s: its code didn't match the game's at start-up, or that part is off.",
            kDef[h].name);
        return false;
    }
    const bool ok = take_hold(h, t);
    // A take that faulted or half worked counts as held: give it back now rather than at leaving.
    if (!ok && g_e[h].state.load() == ST_HELD && !t.again) step(h, true);
    return ok;
}

bool release_lever(Hold h) {
    if (!on_game_thread() || h < 0 || h >= HOLD_COUNT) return false;
    if (g_e[h].state.load() == ST_FREE) return true;
    step(h, true);
    return g_e[h].state.load() == ST_FREE;
}

bool change_speed(float v) {
    if (!g_ready.load() || !on_game_thread()) return false;
    if (g_mode.load() != MODE_OPEN) {
        say("The game speed rows work only while Director Mode is open.");
        return false;
    }
    if (!(v >= 0.0f) || !std::isfinite(v)) {
        say("Director Mode sets only a forward game speed.");
        return false;
    }
    World w{};
    unsigned long code = 0;
    if (!read_world_guarded(w, &code)) {
        say("Director Mode can't change the game speed: the game's state can't be read.");
        return false;
    }
    if (!(w.speed_mps < g_cfg.at_rest_mps)) { // D3: the game speed rows work only with the car at rest
        say("The game speed rows work only while the car is at rest (it's moving at %.1f m/s).", w.speed_mps);
        return false;
    }
    Take t{};
    t.value = v;
    return take_hold(HOLD_SPEED, t);
}

// 1.0 TAKES: a take's speed, whatever the car's speed (1.0 while it plays, the probe's pauses and slow motion, 0 to
// freeze it again at the end with the car still moving).
bool take_speed(float v) {
    if (!g_ready.load() || !on_game_thread() || g_mode.load() != MODE_OPEN) return false;
    if (!(v >= 0.0f) || !std::isfinite(v)) return false;
    Take t{};
    t.value = v;
    return take_hold(HOLD_SPEED, t);
}
// SPEC 26: the camera's focus and aperture, each open tick. An aperture above 0 takes the hold (or changes what it
// holds); 0, or anything that isn't a distance and an f-number, gives it back, so with the aperture off nothing of
// Director Mode's is written anywhere. Outside MODE_OPEN nothing is taken or changed: the ways out give it back.
bool set_focus(float focus_m, float aperture) {
    if (!g_ready.load() || !on_game_thread()) return false;
    if (!(aperture > 0.0f) || !std::isfinite(aperture) || !(focus_m > 0.0f) || !std::isfinite(focus_m)) {
        if (g_e[HOLD_FOCUS].state.load(std::memory_order_acquire) == ST_HELD) step(HOLD_FOCUS, true);
        return false;
    }
    if (g_mode.load() != MODE_OPEN) return false;
    Take t{};
    t.value    = focus_m;
    t.aperture = aperture;
    return focus_take(t);
}
bool focus_refused() { return g_focus_refused.load(std::memory_order_acquire); }

void set_take_relax(bool on) { g_take_relax.store(on, std::memory_order_relaxed); }
bool take_relaxed() { return g_take_relax.load(std::memory_order_relaxed); }

void set_keep_scene(bool keep) { g_keep_scene = keep; }

bool ready() { return g_ready.load(std::memory_order_acquire); }
bool holding(Hold h) {
    return h >= 0 && h < HOLD_COUNT && g_ready.load(std::memory_order_acquire) &&
           g_e[h].state.load(std::memory_order_acquire) == ST_HELD;
}
bool input_allowed() {
    return g_ready.load() && g_mode.load() == MODE_OPEN && !g_paused && g_front && g_quiet == 0 &&
           g_request.load() == 0;
}
bool open_allowed() {
    return g_ready.load() && g_mode.load() == MODE_IDLE && !g_paused && g_front && g_quiet == 0 && !not_free();
}
int mode() { return g_mode.load(std::memory_order_acquire); }
int state(Hold h) { return h >= 0 && h < HOLD_COUNT ? g_e[h].state.load(std::memory_order_acquire) : ST_FREE; }
bool feature(Hold h) { return h >= 0 && h < HOLD_COUNT && g_feat.hold[h]; }
const char* last_notice() { return g_notice.load(std::memory_order_acquire); }
const char* hold_name(Hold h) { return h >= 0 && h < HOLD_COUNT ? kDef[h].name : "?"; }
const char* why_text(Why w) { return w >= 0 && w < WHY_COUNT ? kWhy[w] : "?"; }
uint64_t ticks() { return g_ticks.load(std::memory_order_relaxed); }
uint32_t tick_thread() { return g_tick_tid.load(std::memory_order_acquire); }
int leave_phase() { return g_phase_pub.load(std::memory_order_acquire); }
int leave_countdown() { return g_count_pub.load(std::memory_order_acquire); }
int last_why() { return g_last_why.load(std::memory_order_acquire); }

} // namespace dm
