// Director Mode: input.cpp's taps, holds and presses on their own, with the pad given and the window in front.
// Owner: spine (SPEC.txt sections 5.2 and 15). The keyboard is read live, so nothing may be held on it while this
// runs. The case that matters most: a press that acted on its way down never acts again on its way up, even when
// the state gives that button a hold in between (the dry run's first A on an empty shot added two keys).
#include "director.hpp"

#include <cstdio>
#include <cstring>

namespace dm {
const Settings& settings() {
    static Settings s{};
    return s;
}
std::atomic<int>& live_tools() {
    static std::atomic<int> v{0};
    return v;
}
std::atomic<int>& live_look() {
    static std::atomic<int> v{0};
    return v;
}
} // namespace dm

namespace {
int g_fail = 0, g_cases = 0;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            std::printf("  FAIL ");                                                                                    \
            std::printf(__VA_ARGS__);                                                                                  \
            std::printf("\n");                                                                                         \
            ++g_fail;                                                                                                  \
        }                                                                                                              \
    } while (0)

constexpr uint16_t XB_A = 0x1000;
constexpr uint32_t A    = 1u << dm::BTN_A;

struct Run {
    uint64_t now = 1000;
    int pressed = 0, tapped = 0, held = 0;
    void frame(bool a_down, uint32_t mask, uint64_t step_ms = 16) {
        dm::PadState p{};
        p.buttons = a_down ? XB_A : 0;
        dm::InputFrame f{};
        dm::input_frame(&p, true, true, mask, now, f);
        pressed += (f.b.pressed & A) != 0;
        tapped += (f.b.tapped & A) != 0;
        held += (f.b.held & A) != 0;
        now += step_ms;
    }
};

void begin(const char* name) {
    ++g_cases;
    std::printf("== %s\n", name);
    dm::input_reset();
}
} // namespace

int main() {
    begin("A unmasked on the press, masked by its release: one press, no tap");
    {
        Run r;
        r.frame(true, 0);           // the press adds key 1 (empty shot: A has no hold)
        for (int i = 0; i < 8; ++i) // about 130 ms held, and the shot now gives A a hold
            r.frame(true, A);
        r.frame(false, A);
        r.frame(false, A);
        CHECK(r.pressed == 1 && r.tapped == 0 && r.held == 0, "pressed %d, tapped %d, held %d (want 1, 0, 0)",
              r.pressed, r.tapped, r.held);
    }

    begin("A unmasked on the press and held past 0.6 s once masked: no hold either");
    {
        Run r;
        r.frame(true, 0);
        for (int i = 0; i < 50; ++i) r.frame(true, A);
        r.frame(false, A);
        CHECK(r.pressed == 1 && r.tapped == 0 && r.held == 0, "pressed %d, tapped %d, held %d (want 1, 0, 0)",
              r.pressed, r.tapped, r.held);
    }

    begin("A masked throughout, released within 0.6 s: one tap");
    {
        Run r;
        for (int i = 0; i < 10; ++i) r.frame(true, A);
        r.frame(false, A);
        CHECK(r.pressed == 0 && r.tapped == 1 && r.held == 0, "pressed %d, tapped %d, held %d (want 0, 1, 0)",
              r.pressed, r.tapped, r.held);
    }

    begin("A masked throughout, held past 0.6 s: one hold, no tap on release");
    {
        Run r;
        for (int i = 0; i < 50; ++i) r.frame(true, A);
        r.frame(false, A);
        CHECK(r.pressed == 0 && r.tapped == 0 && r.held == 1, "pressed %d, tapped %d, held %d (want 0, 0, 1)",
              r.pressed, r.tapped, r.held);
    }

    begin("A unmasked throughout: one press a press, two presses two");
    {
        Run r;
        r.frame(true, 0);
        r.frame(true, 0);
        r.frame(false, 0);
        r.frame(true, 0);
        r.frame(false, 0);
        CHECK(r.pressed == 2 && r.tapped == 0 && r.held == 0, "pressed %d, tapped %d, held %d (want 2, 0, 0)",
              r.pressed, r.tapped, r.held);
    }

    begin("after the unmasked press, the next press is a tap again");
    {
        Run r;
        r.frame(true, 0);
        r.frame(true, A);
        r.frame(false, A);
        for (int i = 0; i < 3; ++i) r.frame(true, A);
        r.frame(false, A);
        CHECK(r.pressed == 1 && r.tapped == 1 && r.held == 0, "pressed %d, tapped %d, held %d (want 1, 1, 0)",
              r.pressed, r.tapped, r.held);
    }

    // 0.1.2: View on a pad has no hold (holding it is Azimuth's menu), whatever the mask says; L3 has the card's.
    begin("View on a pad: acts on its press, never a tap or a hold, even when held past 0.6 s");
    {
        uint64_t now = 1000;
        int pressed = 0, tapped = 0, held = 0, l3_held = 0;
        for (int i = 0; i < 60; ++i) {
            dm::PadState p{};
            p.buttons = i < 50 ? 0x0020 : 0; // XINPUT_GAMEPAD_BACK, the View button
            dm::InputFrame f{};
            dm::input_frame(&p, true, true, 1u << dm::BTN_VIEW, now, f);
            pressed += (f.b.pressed >> dm::BTN_VIEW) & 1;
            tapped += (f.b.tapped >> dm::BTN_VIEW) & 1;
            held += (f.b.held >> dm::BTN_VIEW) & 1;
            l3_held += (f.b.held >> dm::BTN_L3) & 1;
            now += 16;
        }
        CHECK(pressed == 1 && tapped == 0 && held == 0 && l3_held == 0,
              "pressed %d, tapped %d, held %d, L3 held %d (want 1, 0, 0, 0)", pressed, tapped, held, l3_held);
    }

    begin("L3 masked (the card's hold): a tap is the speed, a hold the card");
    {
        const uint32_t L3 = 1u << dm::BTN_L3;
        uint64_t now      = 1000;
        int tapped = 0, held = 0;
        auto run = [&](int frames_down) {
            for (int i = 0; i <= frames_down; ++i) {
                dm::PadState p{};
                p.buttons = i < frames_down ? 0x0040 : 0; // XINPUT_GAMEPAD_LEFT_THUMB
                dm::InputFrame f{};
                dm::input_frame(&p, true, true, L3, now, f);
                tapped += (f.b.tapped & L3) != 0;
                held += (f.b.held & L3) != 0;
                now += 16;
            }
        };
        run(5);  // a tap
        run(50); // a hold
        CHECK(tapped == 1 && held == 1, "tapped %d, held %d (want 1, 1)", tapped, held);
    }

    begin("0.2.1: the press note on release says what the press saw");
    {
        uint64_t now = 1000;
        dm::InputFrame last{};
        int notes = 0;
        // A down 20 ticks, masked for the first 12 only, then let go.
        for (int i = 0; i <= 20; ++i) {
            dm::PadState p{};
            p.buttons = i < 20 ? XB_A : 0;
            dm::InputFrame f{};
            dm::input_frame(&p, true, true, i < 12 ? A : 0u, now, f);
            if (f.note.btn >= 0) {
                ++notes;
                last = f;
            }
            now += 16;
        }
        const auto& n = last.note;
        CHECK(notes == 1 && n.btn == dm::BTN_A, "notes %d, btn %d (want 1 note for A)", notes, n.btn);
        CHECK(n.ms == 20 * 16 && n.ticks == 20 && n.masked == 12 && n.masked_at_press && !n.fired && !n.ignored &&
                  n.not_allowed == 0 && n.no_pad == 0,
              "ms %u ticks %u masked %u at press %d fired %d ignored %d not allowed %u no pad %u", n.ms, n.ticks,
              n.masked, n.masked_at_press, n.fired, n.ignored, n.not_allowed, n.no_pad);
        // B is never noted (only A, X, Y and R3).
        notes = 0;
        for (int i = 0; i <= 3; ++i) {
            dm::PadState p{};
            p.buttons = i < 3 ? 0x2000 : 0;
            dm::InputFrame f{};
            dm::input_frame(&p, true, true, 0u, now, f);
            notes += f.note.btn >= 0;
            now += 16;
        }
        CHECK(notes == 0, "B gave %d notes (want 0)", notes);
    }

    // 0.2.4 (SPEC 25). One button's presses, taps and holds over a script of (down, masked) ticks.
    struct Count {
        int pressed = 0, tapped = 0, held = 0;
    };
    uint64_t now = 100000;
    auto run = [&now](dm::Btn btn, uint16_t pad_bit, Count& c, int ticks, bool down, bool masked) {
        for (int i = 0; i < ticks; ++i) {
            dm::PadState p{};
            p.buttons = down ? pad_bit : 0;
            dm::InputFrame f{};
            dm::input_frame(&p, true, true, masked ? 1u << btn : 0u, now, f);
            c.pressed += (f.b.pressed >> btn) & 1;
            c.tapped += (f.b.tapped >> btn) & 1;
            c.held += (f.b.held >> btn) & 1;
            now += 16;
        }
    };
    constexpr uint16_t XB_X = 0x4000;

    begin("X on SHOT with a key (masked): a tap, on its release, is the session's undo; held 0.6 s it deletes");
    {
        Count c;
        run(dm::BTN_X, XB_X, c, 10, true, true); // 160 ms down: nothing yet
        CHECK(c.pressed == 0 && c.tapped == 0 && c.held == 0, "X acted while still down: pressed %d, tapped %d, held %d",
              c.pressed, c.tapped, c.held);
        run(dm::BTN_X, XB_X, c, 2, false, true);
        CHECK(c.pressed == 0 && c.tapped == 1 && c.held == 0, "a short X: pressed %d, tapped %d, held %d (want 0, 1, 0)",
              c.pressed, c.tapped, c.held);
        c = Count{};
        run(dm::BTN_X, XB_X, c, 37, true, true); // 592 ms: not yet
        CHECK(c.held == 0, "X's hold came before 0.6 s");
        run(dm::BTN_X, XB_X, c, 20, true, true);
        run(dm::BTN_X, XB_X, c, 2, false, true);
        CHECK(c.pressed == 0 && c.tapped == 0 && c.held == 1, "X held: pressed %d, tapped %d, held %d (want 0, 0, 1)",
              c.pressed, c.tapped, c.held);
        // On LENS (and an empty SHOT) X has no hold, so the same undo is its press, once however long it's held.
        c = Count{};
        run(dm::BTN_X, XB_X, c, 60, true, false);
        run(dm::BTN_X, XB_X, c, 2, false, false);
        CHECK(c.pressed == 1 && c.tapped == 0 && c.held == 0, "X unmasked: pressed %d, tapped %d, held %d (want 1, 0, 0)",
              c.pressed, c.tapped, c.held);
    }

    begin("0.2.4: A while a shot plays: the press pauses, and that press is neither the tap nor the hold of the pause");
    {
        Count c;
        run(dm::BTN_A, XB_A, c, 1, true, false); // playing: A has no hold, so it pauses on the way down
        CHECK(c.pressed == 1, "A didn't act on its press while playing");
        run(dm::BTN_A, XB_A, c, 60, true, true); // paused now: A has a hold, and the pausing press is still down
        run(dm::BTN_A, XB_A, c, 2, false, true);
        CHECK(c.pressed == 1 && c.tapped == 0 && c.held == 0,
              "the pausing press, held a second: pressed %d, tapped %d, held %d (want 1, 0, 0)", c.pressed, c.tapped, c.held);
        c = Count{};
        run(dm::BTN_A, XB_A, c, 1, true, false);
        run(dm::BTN_A, XB_A, c, 6, true, true); // let go soon after pausing
        run(dm::BTN_A, XB_A, c, 2, false, true);
        CHECK(c.pressed == 1 && c.tapped == 0 && c.held == 0,
              "the pausing press, let go at once: pressed %d, tapped %d, held %d (want 1, 0, 0)", c.pressed, c.tapped, c.held);
    }

    begin("the d-pad while a shot is paused (A's hold alone): one press, then its repeats, ten of them by 1.9 s");
    {
        // A paused playback's step (and LENS's TIME) is 0.1 s on the press and on each of the first ten repeats, then
        // 0.5 s a repeat: with the repeat's 0.4 s delay and 0.15 s rate that is from about 1.9 s into the hold.
        constexpr uint16_t XB_RIGHT = 0x0008;
        Count c;
        int repeats = 0, at_1_8 = 0;
        const uint64_t down = now;
        while (now - down <= 2000) {
            dm::PadState p{};
            p.buttons = XB_RIGHT;
            dm::InputFrame f{};
            dm::input_frame(&p, true, true, A, now, f);
            c.pressed += (f.b.pressed >> dm::BTN_RIGHT) & 1;
            c.tapped += (f.b.tapped >> dm::BTN_RIGHT) & 1;
            c.held += (f.b.held >> dm::BTN_RIGHT) & 1;
            repeats += (f.b.repeat >> dm::BTN_RIGHT) & 1;
            if (now - down <= 1800) at_1_8 = repeats;
            now += 10;
        }
        run(dm::BTN_RIGHT, XB_RIGHT, c, 2, false, false);
        CHECK(c.pressed == 1 && c.tapped == 0 && c.held == 0, "held right: pressed %d, tapped %d, held %d (want 1, 0, 0)", c.pressed,
              c.tapped, c.held);
        CHECK(at_1_8 == 10 && repeats == 11, "held right: %d repeats by 1.8 s and %d by 2 s (want 10 and 11)", at_1_8, repeats);
    }

    begin("0.2.4: A while paused: a tap (carry on) on its release, or one hold at 0.6 s (a key here) and no tap after");
    {
        Count c;
        run(dm::BTN_A, XB_A, c, 10, true, true);
        CHECK(c.pressed == 0 && c.tapped == 0 && c.held == 0, "A acted while still down, paused");
        run(dm::BTN_A, XB_A, c, 1, false, true);
        CHECK(c.pressed == 0 && c.tapped == 1 && c.held == 0, "a short A, paused: pressed %d, tapped %d, held %d (want 0, 1, 0)",
              c.pressed, c.tapped, c.held);
        // It plays again (no hold), A pauses once more (a press), and the next press is held: the key.
        run(dm::BTN_A, XB_A, c, 3, false, false);
        run(dm::BTN_A, XB_A, c, 1, true, false);
        run(dm::BTN_A, XB_A, c, 4, true, true);
        run(dm::BTN_A, XB_A, c, 3, false, true);
        CHECK(c.pressed == 1 && c.tapped == 1 && c.held == 0, "pausing again: pressed %d, tapped %d, held %d (want 1, 1, 0)",
              c.pressed, c.tapped, c.held);
        // The ring fills while it's held, then the hold comes once.
        float ring = 0;
        for (int i = 0; i < 30; ++i) {
            dm::PadState p{};
            p.buttons = XB_A;
            dm::InputFrame f{};
            dm::input_frame(&p, true, true, A, now, f);
            if (f.hold_btn == dm::BTN_A) ring = f.hold;
            c.held += (f.b.held & A) != 0;
            now += 16;
        }
        CHECK(c.held == 0 && ring > 0.7f && ring < 0.8f, "480 ms in: held %d, the ring at %.2f (want 0 and about 0.77)", c.held,
              static_cast<double>(ring));
        run(dm::BTN_A, XB_A, c, 30, true, true);
        // The key stopped the playback: SHOT on a key masks A as well, and the same press mustn't replace the new key.
        run(dm::BTN_A, XB_A, c, 60, true, true);
        run(dm::BTN_A, XB_A, c, 2, false, true);
        CHECK(c.pressed == 1 && c.tapped == 1 && c.held == 1, "the hold: pressed %d, tapped %d, held %d (want 1, 1, 1)", c.pressed,
              c.tapped, c.held);
    }

    // 0.3.0 TAKES (SPEC 27). The tab's hold mask: R3 always, X on a kept take, nothing else.
    constexpr uint16_t XB_Y = 0x8000, XB_LEFT = 0x0004, XB_UP = 0x0001;

    begin("0.3.0 TAKES on a drive: A (keep), Y (play) and X (the session's undo) act on the press, once however long held");
    {
        const struct {
            dm::Btn btn;
            uint16_t bit;
            const char* name;
        } b[] = {{dm::BTN_A, XB_A, "A"}, {dm::BTN_Y, XB_Y, "Y"}, {dm::BTN_X, XB_X, "X"}};
        for (const auto& x : b) {
            Count c;
            run(x.btn, x.bit, c, 1, true, false);
            CHECK(c.pressed == 1, "%s didn't act on its press", x.name);
            run(x.btn, x.bit, c, 70, true, false); // held more than a second
            run(x.btn, x.bit, c, 2, false, false);
            CHECK(c.pressed == 1 && c.tapped == 0 && c.held == 0, "%s held on a drive: pressed %d, tapped %d, held %d (want 1, 0, 0)",
                  x.name, c.pressed, c.tapped, c.held);
        }
    }

    begin("0.3.0 TAKES on a kept take: X held 0.6 s deletes, once, with its ring; a short X is a tap (undo); a press that "
          "began on a drive doesn't delete");
    {
        Count c;
        float ring = 0;
        for (int i = 0; i < 30; ++i) { // 480 ms down: nothing yet, the ring filling
            dm::PadState p{};
            p.buttons = XB_X;
            dm::InputFrame f{};
            dm::input_frame(&p, true, true, 1u << dm::BTN_X, now, f);
            if (f.hold_btn == dm::BTN_X) ring = f.hold;
            c.pressed += (f.b.pressed >> dm::BTN_X) & 1;
            c.held += (f.b.held >> dm::BTN_X) & 1;
            now += 16;
        }
        CHECK(c.pressed == 0 && c.held == 0 && ring > 0.7f && ring < 0.8f, "480 ms in: pressed %d, held %d, the ring at %.2f",
              c.pressed, c.held, static_cast<double>(ring));
        run(dm::BTN_X, XB_X, c, 60, true, true);
        run(dm::BTN_X, XB_X, c, 2, false, true);
        CHECK(c.pressed == 0 && c.tapped == 0 && c.held == 1, "X held: pressed %d, tapped %d, held %d (want 0, 0, 1)", c.pressed,
              c.tapped, c.held);
        c = Count{};
        run(dm::BTN_X, XB_X, c, 8, true, true);
        run(dm::BTN_X, XB_X, c, 2, false, true);
        CHECK(c.pressed == 0 && c.tapped == 1 && c.held == 0, "a short X: pressed %d, tapped %d, held %d (want 0, 1, 0)",
              c.pressed, c.tapped, c.held);
        // X went down on a drive (its press undid something), and the d-pad then moved onto a kept take with X still
        // down: that press is spent, so nothing is deleted.
        c = Count{};
        run(dm::BTN_X, XB_X, c, 3, true, false);
        run(dm::BTN_X, XB_X, c, 60, true, true);
        run(dm::BTN_X, XB_X, c, 2, false, true);
        CHECK(c.pressed == 1 && c.tapped == 0 && c.held == 0, "X carried onto a kept take: pressed %d, tapped %d, held %d (want 1, 0, 0)",
              c.pressed, c.tapped, c.held);
    }

    begin("0.3.0 a take playing: only R3 has a hold; A (pause), the d-pad (skip, camera) and Y (stop) act once a press; a "
          "held d-pad's repeats aren't presses");
    {
        Count c;
        run(dm::BTN_Y, XB_Y, c, 40, true, false); // the Y that started the take, still down while it loads and plays
        run(dm::BTN_Y, XB_Y, c, 2, false, false);
        CHECK(c.pressed == 1 && c.tapped == 0 && c.held == 0, "the starting Y: pressed %d, tapped %d, held %d (want 1, 0, 0)",
              c.pressed, c.tapped, c.held);
        c = Count{};
        run(dm::BTN_A, XB_A, c, 60, true, false);
        run(dm::BTN_A, XB_A, c, 2, false, false);
        run(dm::BTN_A, XB_A, c, 60, true, false);
        run(dm::BTN_A, XB_A, c, 2, false, false);
        CHECK(c.pressed == 2 && c.tapped == 0 && c.held == 0, "A twice (pause, carry on): pressed %d, tapped %d, held %d (want 2, 0, 0)",
              c.pressed, c.tapped, c.held);
        const struct {
            dm::Btn btn;
            uint16_t bit;
            const char* name;
        } d[] = {{dm::BTN_LEFT, XB_LEFT, "left"}, {dm::BTN_UP, XB_UP, "up"}};
        for (const auto& x : d) {
            int pressed = 0, repeats = 0;
            for (int i = 0; i < 70; ++i) { // 1.1 s held
                dm::PadState p{};
                p.buttons = x.bit;
                dm::InputFrame f{};
                dm::input_frame(&p, true, true, 0u, now, f);
                pressed += (f.b.pressed >> x.btn) & 1;
                repeats += (f.b.repeat >> x.btn) & 1;
                now += 16;
            }
            dm::PadState up{};
            dm::InputFrame f{};
            dm::input_frame(&up, true, true, 0u, now, f);
            now += 16;
            CHECK(pressed == 1 && repeats >= 3, "%s held 1.1 s: %d presses (want 1: one skip, one camera) and %d repeats", x.name,
                  pressed, repeats);
        }
    }

    std::printf("%d cases, %d failed\n", g_cases, g_fail);
    return g_fail ? 1 : 0;
}
