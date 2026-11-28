// Director Mode: the pad and the keys to logical buttons, with the gating of mechanics item 5, the 0.6 s holds, the
// d-pad's repeat and the chord. Owner: spine (SPEC.txt section 17). What it does: SPEC.txt section 5 (5.1-5.5).
//
// The pad comes from ops_pad (the game's own pad read, else the controller's copy); the keys from GetAsyncKeyState;
// the mouse from GetCursorPos while its right button is held (MouseLook=1). Every source counts only with Azimuth's
// window in front. A press that starts while input isn't allowed (paused, in the background, the quiet frames after
// either, a put-back waiting) is ignored until it's let go, so the press that closed a menu never also acts here.
//
// Threads: input_frame, input_reset and input_leave_held on the game thread (the tick); input_set_chord from any
// thread (the hotkey's on_rebind runs on the game's UI thread), through atomics.
#include "director.hpp"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>

namespace dm {
namespace {

// XInput's button bits (the pad as ReadPad fills it).
constexpr uint16_t XB_UP = 0x0001, XB_DOWN = 0x0002, XB_LEFT = 0x0004, XB_RIGHT = 0x0008, XB_VIEW = 0x0020,
                   XB_L3 = 0x0040, XB_R3 = 0x0080, XB_LB = 0x0100, XB_RB = 0x0200, XB_A = 0x1000, XB_B = 0x2000,
                   XB_X = 0x4000, XB_Y = 0x8000;
constexpr uint16_t kPadBit[BTN_COUNT] = {XB_A, XB_B, XB_X, XB_Y, XB_LB, XB_RB, XB_VIEW, XB_L3, XB_R3,
                                         XB_UP, XB_DOWN, XB_LEFT, XB_RIGHT};

// The game's dead zones (CControllerManager::Update 0x141075C85-0x141075CE7; CamProbe mod_input.inc).
constexpr int kDzLeft = 7849, kDzRight = 8689, kDzTrigger = 30;

struct BtnState {
    bool down;
    uint64_t since;    // when it went down
    bool fired;        // its hold action ran this press
    bool ignore;       // this press doesn't count (started while input wasn't allowed, or after input_reset)
    bool other;        // LB/RB: the other bumper was down at some point during this press
    uint64_t next_rep; // the d-pad's next repeat
    bool kb;           // View: this press is the I key's (a tap hides the bar, a hold opens the card)
    // 0.2.1: what the press saw, for InputFrame::note
    bool masked0;
    uint16_t n_ticks, n_masked, n_not_allowed, n_no_pad;
};
BtnState g_b[BTN_COUNT];

std::atomic<uint32_t> g_chord_pad{XB_LB | XB_RB | XB_X}; // [Keys] OpenPad
std::atomic<uint32_t> g_open_vk{VK_F3};                  // [Keys] OpenKey
std::atomic<uint32_t> g_open_mods{0};                    // [Keys] OpenKeyMods

bool g_chord_was;
bool g_rb_was;
uint64_t g_rb_down_ms;
bool g_leave_held;
bool g_key_was[256];
POINT g_mouse_last;
bool g_mouse_was;
uint64_t g_last_pad_ms, g_last_key_ms;

bool key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
// A key's down edge this tick (keys are polled only from the tick, so one table is enough).
bool key_edge(int vk, bool down) {
    const bool was = g_key_was[vk & 0xFF];
    g_key_was[vk & 0xFF] = down;
    return down && !was;
}

double stick(int16_t v, int dz) {
    const int a = v < 0 ? -static_cast<int>(v) : v;
    if (a <= dz) return 0.0;
    const double s = static_cast<double>(a - dz) / static_cast<double>(32767 - dz);
    return (v < 0 ? -1.0 : 1.0) * (s > 1.0 ? 1.0 : s);
}
double trigger(uint8_t t) { return t <= kDzTrigger ? 0.0 : (t - kDzTrigger) / 225.0; }
double clamp1(double v) { return v < -1 ? -1 : v > 1 ? 1 : v; }

} // namespace

void input_set_chord(uint32_t pad_bits, uint32_t vk, uint32_t mods) {
    g_chord_pad.store(pad_bits, std::memory_order_relaxed);
    g_open_vk.store(vk, std::memory_order_relaxed);
    g_open_mods.store(mods, std::memory_order_relaxed);
}

void input_reset() {
    for (BtnState& b : g_b)
        if (b.down) b.ignore = true; // acts only when pressed again
    g_mouse_was = false;
}

bool input_leave_held() { return g_leave_held; }

void input_frame(const PadState* pad, bool front, bool allowed, uint32_t hold_mask, uint64_t now, InputFrame& out) {
    out          = InputFrame{};
    out.tab_jump = -1;
    out.hold_btn = -1;
    out.note.btn = -1;
    const uint16_t pb = front && pad ? pad->buttons : 0;
    const bool alt    = front && key(VK_MENU);
    const bool kb     = front && !alt; // the keyboard counts (Alt+Tab and the rest leave it alone)
    const bool ctrl = kb && key(VK_CONTROL), shift = kb && key(VK_SHIFT);

    // ---- the chord, from the game's own pad read (SPEC 5.5), and the leave input (B7) --------------------------
    const uint32_t cb = g_chord_pad.load(std::memory_order_relaxed);
    const bool rb_now = (pb & XB_RB) != 0;
    if (rb_now && !g_rb_was) g_rb_down_ms = now;
    g_rb_was             = rb_now;
    const bool chord_now = cb && (pb & cb) == cb;
    out.chord            = chord_now && !g_chord_was;
    if (out.chord) out.chord_rb_ms = (cb & XB_RB) ? g_rb_down_ms : now;
    g_chord_was        = chord_now;
    const uint32_t ovk = g_open_vk.load(std::memory_order_relaxed);
    out.leave_held     = front && ((pb & (cb | XB_B)) || key(VK_BACK) || (ovk && key(static_cast<int>(ovk & 0xFF))));
    g_leave_held       = out.leave_held;

    // ---- the keys, as the pad's buttons (SPEC 5.3) ----------------------------------------------------------------
    bool kdown[BTN_COUNT] = {};
    kdown[BTN_A]     = kb && key(VK_SPACE);
    kdown[BTN_B]     = kb && !ctrl && key(VK_BACK); // Ctrl+Backspace puts everything back instead
    kdown[BTN_Y]     = kb && !ctrl && key(VK_RETURN); // Ctrl+Enter is Action (1.0)
    const bool tab   = kb && key(VK_TAB);
    kdown[BTN_LB]    = tab && shift;
    kdown[BTN_RB]    = tab && !shift;
    kdown[BTN_VIEW]  = kb && key('I');
    kdown[BTN_UP]    = kb && key(VK_UP);
    kdown[BTN_DOWN]  = kb && key(VK_DOWN);
    kdown[BTN_LEFT]  = kb && key(VK_LEFT);
    kdown[BTN_RIGHT] = kb && key(VK_RIGHT);
    // Keys that are taps or holds by themselves: Ctrl+Z is X's tap, Delete X's hold; F is R3's tap, Home R3's hold.
    // 1.0: Ctrl+Shift+Z is redo, so Ctrl+Z is undo only without Shift (one key edge for both: 'Z' as it went down).
    const bool z_down   = key_edge('Z', kb && ctrl && key('Z'));
    const bool z_edge   = z_down && !shift;
    const bool redo     = z_down && shift;
    const bool del_edge = key_edge(VK_DELETE, kb && key(VK_DELETE));
    const bool f_edge   = key_edge('F', kb && !ctrl && key('F'));
    const bool home_edge = key_edge(VK_HOME, kb && key(VK_HOME));
    const bool act_edge  = key_edge(0xFF, kb && ctrl && key(VK_RETURN)); // its own slot: Enter's is Y's
    const bool level_edge = key_edge(VK_OEM_5, kb && key(VK_OEM_5));      // \ (1.0)
    const bool roll_keys  = kb && (key(VK_OEM_4) || key(VK_OEM_6));
    const bool k1 = key_edge('1', kb && key('1')), k2 = key_edge('2', kb && key('2')), k3 = key_edge('3', kb && key('3'));
    const bool k4 = key_edge('4', kb && key('4')), k5 = key_edge('5', kb && key('5')), k6 = key_edge('6', kb && key('6'));
    const bool minus = key_edge(VK_OEM_MINUS, kb && key(VK_OEM_MINUS)), plus = key_edge(VK_OEM_PLUS, kb && key(VK_OEM_PLUS));
    bool any_key = roll_keys || level_edge || act_edge || z_down || del_edge || f_edge || home_edge || k1 || k2 || k3 || k4 || k5 || k6 || minus || plus;
    for (bool d : kdown) any_key = any_key || d;

    // ---- the buttons: pressed, tapped, held, repeat (SPEC 5.2) ------------------------------------------------------
    const bool both_bumpers = ((pb & XB_LB) || kdown[BTN_LB]) && ((pb & XB_RB) || kdown[BTN_RB]);
    for (int i = 0; i < BTN_COUNT; ++i) {
        const Btn b       = static_cast<Btn>(i);
        const bool down   = (pb & kPadBit[i]) || kdown[i];
        BtnState& s       = g_b[i];
        const bool bumper = b == BTN_LB || b == BTN_RB;
        bool edge         = false;
        // View on a pad has no hold: holding it is Azimuth's own menu (its ring starts at the press, the menu opens
        // at 2 s; the 0.1.1 dry run), so it acts on its press. The I key keeps a hold: the controls card, which on a
        // pad is L3's hold, so I's hold is reported as L3's.
        const bool view_kb = b == BTN_VIEW && (down && !s.down ? kdown[i] && !(pb & kPadBit[i]) : s.kb);
        const bool masked  = b == BTN_VIEW ? view_kb : (hold_mask & bit(b)) != 0;
        const Btn held_as  = b == BTN_VIEW ? BTN_L3 : b;
        if (down && !s.down) {
            s        = BtnState{true, now, false, !allowed, false, now + kRepeatDelayMs, view_kb};
            edge     = true;
            s.masked0 = masked;
            // While LB and RB are both held, X does nothing (the chord's own X, SPEC 5.3).
            if (b == BTN_X && both_bumpers) s.ignore = true;
        }
        if (s.down && bumper && both_bumpers) s.other = true;
        if (!down && s.down) {
            if (!s.ignore && allowed) {
                if (bumper) {
                    if (!s.other) out.b.tapped |= bit(b); // a tab change, on release (SPEC 5.3)
                } else if (masked && !s.fired)
                    out.b.tapped |= bit(b);
            }
            if (b == BTN_A || b == BTN_X || b == BTN_Y || b == BTN_R3) {
                out.note = InputFrame::PressNote{b, static_cast<uint32_t>(now - s.since), s.n_ticks, s.n_masked,
                                                 s.n_not_allowed, s.n_no_pad, s.masked0, s.ignore, s.fired};
            }
            s = BtnState{};
            continue;
        }
        if (!down) continue;
        if (s.n_ticks < 0xFFFF) {
            ++s.n_ticks;
            s.n_masked += masked ? 1 : 0;
            s.n_not_allowed += allowed ? 0 : 1;
            s.n_no_pad += front && pad ? 0 : 1;
        }
        if (!allowed) s.ignore = true;
        if (s.ignore) continue;
        out.b.down |= bit(b);
        if (bumper) continue;
        if (masked) {
            if (!s.fired && now - s.since >= kHoldMs) {
                out.b.held |= bit(held_as);
                s.fired = true;
            } else if (!s.fired) {
                out.hold_btn = held_as;
                out.hold     = static_cast<float>(static_cast<double>(now - s.since) / kHoldMs);
            }
        } else if (edge) {
            out.b.pressed |= bit(b);
            // One action a press: if the state changes under the held button and gives it a hold (an empty shot's A
            // adds key 1, and then A has one), its release mustn't be a tap as well. The dry run's A added two keys.
            s.fired = true;
        }
        if (b >= BTN_UP && now >= s.next_rep) {
            out.b.repeat |= bit(b);
            s.next_rep = now + kRepeatMs;
            if (s.next_rep < s.since + kRepeatDelayMs) s.next_rep = s.since + kRepeatDelayMs;
        }
    }
    if (allowed) {
        const bool x_ok  = !both_bumpers;
        auto tap_or_press = [&](Btn b) {
            if (hold_mask & bit(b)) out.b.tapped |= bit(b);
            else out.b.pressed |= bit(b);
        };
        if (z_edge && x_ok) tap_or_press(BTN_X);
        out.redo = redo && x_ok;
        if (live_tools().load(std::memory_order_relaxed)) { // 1.0: Tools: Advanced
            out.roll  = (key(VK_OEM_6) ? 1 : 0) - (key(VK_OEM_4) ? 1 : 0); // ] and [
            out.level = level_edge;
        }
        out.action = act_edge;
        if (del_edge && x_ok) out.b.held |= bit(BTN_X);
        if (f_edge) tap_or_press(BTN_R3);
        if (home_edge) out.b.held |= bit(BTN_R3);
        out.tab_jump   = k1 ? TAB_RECIPES : k2 ? TAB_SHOT : k3 ? TAB_SCENE : k4 ? TAB_TAKES : k5 ? TAB_SAVED
                       : k6 ? TAB_LENS : -1; // 1.0: the session takes only a tab the bar shows
        out.speed_step = minus ? -1 : plus ? 1 : 0;
    }

    // ---- the sticks (SPEC 5.1): the pad's after the game's dead zones, W A S D and Q E, the mouse ----------------------
    const Settings& st = settings();
    Sticks& k          = out.s;
    bool any_pad       = pb != 0;
    if (pad && front) {
        k.lx = stick(pad->lx, kDzLeft);
        k.ly = stick(pad->ly, kDzLeft);
        k.rx = stick(pad->rx, kDzRight);
        k.ry = stick(pad->ry, kDzRight);
        k.lt = trigger(pad->lt);
        k.rt = trigger(pad->rt);
        any_pad = any_pad || k.lx || k.ly || k.rx || k.ry || k.lt || k.rt;
    }
    if (kb) {
        const double wx = (key('D') ? 1.0 : 0.0) - (key('A') ? 1.0 : 0.0);
        const double wy = (key('W') ? 1.0 : 0.0) - (key('S') ? 1.0 : 0.0);
        const bool flying = wx || wy || key('Q') || key('E');
        if (flying) any_key = true;
        k.lx = clamp1(k.lx + wx);
        k.ly = clamp1(k.ly + wy);
        if (key('Q')) k.lt = 1.0;
        if (key('E')) k.rt = 1.0;
        // Shift fast, Ctrl precise: keyboard flying only (SPEC 5.3), so Shift+Tab and Ctrl+Z never change a rate.
        out.fast    = allowed && flying && shift;
        out.precise = allowed && flying && ctrl;
    }
    const bool invert = live_look().load(std::memory_order_relaxed) != 0; // the Mods page's Look (1.0)
    if (invert) k.ry = -k.ry;
    const bool rmb = front && st.mouse_look && (GetAsyncKeyState(VK_RBUTTON) & 0x8000);
    POINT pt{};
    if (rmb && GetCursorPos(&pt)) {
        if (g_mouse_was) {
            const double dx = pt.x - g_mouse_last.x, dy = pt.y - g_mouse_last.y;
            k.mouse_yaw   = dx * 0.12 * st.look_speed;
            k.mouse_pitch = -dy * 0.12 * st.look_speed * (invert ? -1.0 : 1.0);
            if (dx || dy) any_key = true;
        }
        g_mouse_last = pt;
        g_mouse_was  = true;
    } else g_mouse_was = false;
    if (!allowed) k = Sticks{};

    if (any_pad) g_last_pad_ms = now;
    if (any_key) g_last_key_ms = now;
    out.keyboard = g_last_key_ms > g_last_pad_ms;
    out.any      = allowed && (out.b.down || out.b.pressed || out.b.tapped || out.b.held || k.lx || k.ly || k.rx || k.ry ||
                          k.lt || k.rt || k.mouse_yaw || k.mouse_pitch || out.tab_jump >= 0 || out.speed_step);
}

} // namespace dm
