// Director Mode: every screen's FH2HudState checked against its limits and SCREENS-RC1.
// Owner: screens (SPEC.txt section 17). What it does: SPEC.txt section 15 (b): ui_build for every state of SPEC 11.2
// and the cards, the tour, every tip and refusal, the countdown, the clean frame and the fade, with the keyboard on
// and off; every string against its field's limit in UTF-16 units; SCREENS-RC1's decided strings field by field;
// prompts[0] is B wherever B shows; the change detection and the push order of ui_frame; SCENE's rows and levers.
// One line per case, then "N cases, M failed"; exit 1 on any failure.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "director.hpp"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <set>
#include <string>
#include <vector>

#define MID "\xC2\xB7"

// The stubs' controls (tests\ui_stubs.cpp).
namespace uistub {
void reset();
dm::Settings& settings_rw();
void set_feature(int h, bool on);
void set_take_ok(int h, bool ok);
void set_speed_ok(bool ok);
void set_scene_now(const dm::SceneNow& n, bool ok);
void set_hud_bits(uint32_t b);
void set_hud_present(bool on);
void set_now(uint64_t ms);
void set_follow(bool on);
int hud_calls();
int hud_kind(int i); // 1 set, 2 show, 3 value, 4 sound, 5 pulse
uint32_t hud_arg(int i);
float hud_val(int i);
const FH2HudState* hud_state(int i);
void hud_clear();
uint32_t shown_now();
const FH2HudState* last_state();
int lever_calls();
int lever_kind(int i); // 1 take, 2 release, 3 change_speed, 4 set_keep_scene
int lever_hold(int i);
float lever_value(int i);
int lever_choice(int i);
void lever_clear();
int keep_scene();
int undo_count();
int undo_what(int i);
dm::SceneValues undo_before(int i);
int cam_count(int which); // 0 fly, 1 follow, 2 back to the car, 3 speed
int cam_speed_last();
int log_count();
bool log_has(const char* part);
} // namespace uistub

using namespace dm;

namespace {

constexpr int K_SET = 1, K_SHOW = 2, K_VALUE = 3, K_SOUND = 4;
constexpr uint32_t BAR = FH2_HUD_PART_BAR, CHIPS = FH2_HUD_PART_CHIPS, TIP = FH2_HUD_PART_TIP,
                   PANEL = FH2_HUD_PART_PANEL, COUNTDOWN = FH2_HUD_PART_COUNTDOWN, INSTANT = FH2_HUD_PART_INSTANT;

// ---- the cases ------------------------------------------------------------------------------------------------------

int g_cases = 0, g_failed = 0, g_checks = 0;
const char* g_name = "";
int g_fails        = 0;

void fail_at(int line, const char* fmt, ...) {
    if (g_fails++ < 8) {
        char buf[1024];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(buf, sizeof buf, fmt, ap);
        va_end(ap);
        std::printf("      line %d: %s\n", line, buf);
    }
}
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        ++g_checks;                                                                                                    \
        if (!(c)) fail_at(__LINE__, __VA_ARGS__);                                                                      \
    } while (0)

struct Case {
    explicit Case(const char* name) {
        g_name  = name;
        g_fails = 0;
        ++g_cases;
    }
    ~Case() {
        if (g_fails) {
            ++g_failed;
            std::printf("FAIL %s (%d checks failed)\n", g_name, g_fails);
        } else {
            std::printf("ok   %s\n", g_name);
        }
    }
};

bool teq(const char* a, const char* b) {
    if (!a) a = "";
    if (!b) b = "";
    return std::strcmp(a, b) == 0;
}
const char* sz(const char* s) { return s ? s : "(null)"; }
#define CHECK_TEXT(got, want) CHECK(teq((got), (want)), "%s is \"%s\", not \"%s\"", #got, sz(got), sz(want))
#define CHECK_EQ(got, want)                                                                                            \
    CHECK((got) == (want), "%s is %lld, not %lld", #got, static_cast<long long>(got), static_cast<long long>(want))
#define CHECK_NEAR(got, want, tol)                                                                                     \
    CHECK(std::fabs(static_cast<double>(got) - static_cast<double>(want)) <= (tol), "%s is %g, not %g", #got,          \
          static_cast<double>(got), static_cast<double>(want))

// UTF-16 units of a UTF-8 text (what fh2mod_hud.h's limits count); *ok false if it isn't valid UTF-8 or has a
// control character in it (the layer turns those into spaces).
int u16len(const char* s, bool* ok) {
    *ok        = true;
    int n      = 0;
    const auto* p = reinterpret_cast<const unsigned char*>(s);
    while (*p) {
        const unsigned c = *p;
        int more         = 0;
        if (c < 0x20 || c == 0x7F) *ok = false;
        if (c < 0x80) more = 0;
        else if ((c & 0xE0) == 0xC0) more = 1;
        else if ((c & 0xF0) == 0xE0) more = 2;
        else if ((c & 0xF8) == 0xF0) more = 3;
        else {
            *ok = false;
            return n;
        }
        ++p;
        for (int i = 0; i < more; ++i, ++p)
            if ((*p & 0xC0) != 0x80) {
                *ok = false;
                return n;
            }
        n += more == 3 ? 2 : 1;
    }
    return n;
}

int g_strings_checked = 0;
void limit(const char* field, const char* s, int max) {
    if (!s) return;
    bool ok     = false;
    const int n = u16len(s, &ok);
    ++g_strings_checked;
    CHECK(ok, "%s \"%s\" isn't plain UTF-8 text", field, s);
    CHECK(n <= max, "%s \"%s\" is %d long, over its %d", field, s, n, max);
}

// ---- the drawn widths (the 0.1.1 dry run: three texts within their character limits were cut off on screen) ----
// The HUD layer's text is Anthem B at 22 (HudSmall) or 28 (HudMedium), each field with a MaxWidth in the HUD's
// 1280-wide units (preview 3's hud_template.cpp); the layer trims what doesn't fit with "...".
#include "hud_font.inc"

double hud_adv(uint32_t c) {
    size_t lo = 0, hi = sizeof kAnthemB / sizeof kAnthemB[0];
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (kAnthemB[mid].code < c) lo = mid + 1;
        else hi = mid;
    }
    if (lo < sizeof kAnthemB / sizeof kAnthemB[0] && kAnthemB[lo].code == c) return kAnthemB[lo].adv;
    return c == '?' ? 0.5 : hud_adv('?');
}
double text_w(const char* s, double size) {
    double w      = 0;
    const auto* p = reinterpret_cast<const unsigned char*>(s);
    while (p && *p) {
        uint32_t c = *p++;
        int more   = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (more) c &= 0x3F >> more;
        for (; more > 0 && (*p & 0xC0) == 0x80; --more) c = (c << 6) | (*p++ & 0x3F);
        w += hud_adv(c);
    }
    return w * size;
}
int g_widths_checked = 0;
std::set<std::string> g_too_wide; // each field and text reported once
void fits(const char* field, const char* s, double size, double max) {
    if (!s || !*s) return;
    ++g_widths_checked;
    const double w = text_w(s, size);
    if (w > max && g_too_wide.insert(std::string(field) + "|" + s).second)
        CHECK(false, "%s \"%s\" is %.0f wide on screen, over its %.0f", field, s, w, max);
}
// The tip card (Width 640, margins 16 and 12): the text halves share what the button leaves, each at most 280.
double tip_half(const FH2HudPrompt& b) {
    double pad = b.glyph ? 32.0 : 0.0;
    if (b.chord) pad += 64.0 + 2.0 * (text_w("+", 22) + 8.0);
    double keys = 0;
    if (b.key && *b.key) {
        const std::string k = b.key;
        const size_t slash  = k.find('/');
        auto cap = [](const std::string& t) { return std::max(28.0, text_w(t.c_str(), 22) + 12.0) + 4.0; };
        keys = slash == std::string::npos ? cap(k) : cap(k.substr(0, slash)) + text_w("/", 22) + 8.0 + cap(k.substr(slash + 1));
    }
    const double button = std::max(pad, keys);
    return std::min(280.0, (612.0 - button) / 2.0 - 8.0);
}

bool zero(const void* p, size_t n) {
    const auto* b = static_cast<const unsigned char*>(p);
    for (size_t i = 0; i < n; ++i)
        if (b[i]) return false;
    return true;
}

void check_prompt(const FH2HudPrompt& p, bool used, const char* what) {
    CHECK(zero(p.reserved, sizeof p.reserved), "%s: reserved isn't zero", what);
    if (!used) return;
    limit("prompt key", p.key, 12);
    limit("prompt label", p.label, 24);
    fits("prompt label", p.label, 22, 260);
    CHECK(p.glyph <= FH2_GLYPH_RS_LEFTRIGHT, "%s: glyph %u is unknown", what, p.glyph);
}

// Every field of SPEC 15 (b) against fh2mod_hud.h's limits, the counts, every `reserved` zero, size set.
void check_state(const FH2HudState& s) {
    CHECK(s.size == sizeof(FH2HudState), "size is %u", s.size);
    int tabs = 0;
    while (tabs < FH2_HUD_MAX_TABS && s.tabs[tabs] && *s.tabs[tabs]) {
        fits("tab", s.tabs[tabs], 22, 200);
        limit("tab", s.tabs[tabs++], 16);
    }
    CHECK(tabs == 0 || s.tab < static_cast<uint32_t>(tabs), "tab %u of %d", s.tab, tabs);
    limit("tab_keys", s.tab_keys[0], 12);
    limit("tab_keys", s.tab_keys[1], 12);
    CHECK(teq(s.tab_keys[0], "") == teq(s.tab_keys[1], ""), "tab_keys: both or neither");
    limit("line1", s.line1, 40);
    limit("line1_after", s.line1_after, 24);
    limit("line2", s.line2, 64);
    limit("strip_left", s.strip_left, 12);
    limit("strip_right", s.strip_right, 12);
    limit("strip_after", s.strip_after, 48);
    fits("line1", s.line1, 28, 520);
    fits("line1_after", s.line1_after, 28, 240);
    fits("line2", s.line2, 22, 600);
    fits("strip_left", s.strip_left, 22, 84);
    fits("strip_right", s.strip_right, 22, 84);
    fits("strip_after", s.strip_after, 22, 384);
    CHECK(s.mark_count <= FH2_HUD_MAX_MARKS, "%u marks", s.mark_count);
    if (s.strip == FH2_HUD_STRIP_DOTS && !s.strip_row)
        CHECK(s.mark_count <= FH2_HUD_MAX_DOTS, "%u dots at the end of line 2", s.mark_count);
    for (int i = 0; i < FH2_HUD_MAX_MARKS; ++i) {
        const FH2HudMark& m = s.marks[i];
        CHECK(m.reserved == 0, "mark %d: reserved isn't zero", i);
        if (i < static_cast<int>(s.mark_count)) {
            CHECK(m.at >= 0.0f && m.at <= 1.0f, "mark %d at %g", i, static_cast<double>(m.at));
            CHECK(m.shape <= FH2_HUD_MARK_DIAMOND && m.style <= FH2_HUD_MARK_DIM && m.number <= 999,
                  "mark %d: shape %d style %d number %d", i, m.shape, m.style, m.number);
        }
    }
    CHECK(s.prompt_count <= FH2_HUD_MAX_PROMPTS, "%u prompts", s.prompt_count);
    for (int i = 0; i < FH2_HUD_MAX_PROMPTS; ++i) check_prompt(s.prompts[i], i < static_cast<int>(s.prompt_count), "prompt");
    for (int i = 1; i < static_cast<int>(s.prompt_count) && i < FH2_HUD_MAX_PROMPTS; ++i)
        CHECK(s.prompts[i].glyph != FH2_GLYPH_B, "B is prompts[%d], not prompts[0]", i);
    check_prompt(s.tip_button, true, "tip_button");
    limit("tip_before", s.tip_before, 48);
    limit("tip_after", s.tip_after, 48);
    fits("tip_before", s.tip_before, 22, tip_half(s.tip_button));
    fits("tip_after", s.tip_after, 22, tip_half(s.tip_button));
    for (int i = 0; i < FH2_HUD_MAX_CHIPS; ++i) {
        const FH2HudChip& c = s.chips[i];
        limit("chip", c.text, 15);
        fits("chip", c.text, 22, 200);
        CHECK(c.dots <= FH2_HUD_MAX_CHIP_DOTS && c.dots_filled <= c.dots, "chip %d dots %d/%d", i, c.dots,
              c.dots_filled);
        CHECK(zero(c.reserved, sizeof c.reserved), "chip %d: reserved isn't zero", i);
    }
    limit("corner", s.corner.text, 24);
    fits("corner", s.corner.text, 22, 320);
    CHECK(zero(s.corner.reserved, sizeof s.corner.reserved), "corner: reserved isn't zero");
    CHECK(s.row_count <= FH2_HUD_MAX_ROWS, "%u rows", s.row_count);
    for (int i = 0; i < FH2_HUD_MAX_ROWS; ++i) {
        const FH2HudRow& r = s.rows[i];
        CHECK(zero(r.reserved, sizeof r.reserved), "row %d: reserved isn't zero", i);
        if (i < static_cast<int>(s.row_count)) {
            limit("row label", r.label, 32);
            limit("row value", r.value, 32);
            fits("row label", r.label, 22, 300);
            fits("row value", r.value, 22, 200);
            CHECK(r.style >= FH2_ROW_NORMAL && r.style <= FH2_ROW_HEADING, "row %d style %d", i, r.style);
        }
    }
    if (s.row_selected < s.row_count)
        CHECK(s.rows[s.row_selected].style != FH2_ROW_HEADING, "a heading is selected");
    limit("panel_footer", s.panel_footer, 96);
    fits("panel_footer", s.panel_footer, 22, 488);
    CHECK(s.countdown <= 999, "countdown %u", s.countdown);
    limit("countdown_label", s.countdown_label, 48);
    fits("countdown_label", s.countdown_label, 22, 600);
}

bool prompts_equal(const FH2HudPrompt& a, const FH2HudPrompt& b) {
    return a.glyph == b.glyph && a.chord == b.chord && teq(a.key, b.key) && teq(a.label, b.label) && a.hold == b.hold;
}
// The test's own deep comparison (independent of ui.cpp's).
bool states_equal(const FH2HudState& a, const FH2HudState& b) {
    for (int i = 0; i < FH2_HUD_MAX_TABS; ++i)
        if (!teq(a.tabs[i], b.tabs[i])) return false;
    if (a.size != b.size || a.tab != b.tab || !teq(a.tab_keys[0], b.tab_keys[0]) || !teq(a.tab_keys[1], b.tab_keys[1]))
        return false;
    if (!teq(a.line1, b.line1) || !teq(a.line1_after, b.line1_after) || a.line1_after_style != b.line1_after_style ||
        !teq(a.line2, b.line2) || a.centre != b.centre || a.strip != b.strip || a.strip_row != b.strip_row ||
        !teq(a.strip_left, b.strip_left) || !teq(a.strip_right, b.strip_right) || !teq(a.strip_after, b.strip_after) ||
        a.mark_count != b.mark_count || a.playhead != b.playhead || a.prompt_count != b.prompt_count)
        return false;
    for (int i = 0; i < FH2_HUD_MAX_MARKS; ++i)
        if (std::memcmp(&a.marks[i], &b.marks[i], sizeof a.marks[i]) != 0) return false;
    for (int i = 0; i < FH2_HUD_MAX_PROMPTS; ++i)
        if (!prompts_equal(a.prompts[i], b.prompts[i])) return false;
    for (int i = 0; i <= FH2_HUD_MAX_CHIPS; ++i) {
        const FH2HudChip& x = i < FH2_HUD_MAX_CHIPS ? a.chips[i] : a.corner;
        const FH2HudChip& y = i < FH2_HUD_MAX_CHIPS ? b.chips[i] : b.corner;
        if (!teq(x.text, y.text) || x.dots != y.dots || x.dots_filled != y.dots_filled) return false;
    }
    if (!teq(a.tip_before, b.tip_before) || !prompts_equal(a.tip_button, b.tip_button) || !teq(a.tip_after, b.tip_after))
        return false;
    for (int i = 0; i < FH2_HUD_MAX_ROWS; ++i)
        if (!teq(a.rows[i].label, b.rows[i].label) || !teq(a.rows[i].value, b.rows[i].value) ||
            a.rows[i].style != b.rows[i].style)
            return false;
    return a.row_count == b.row_count && a.row_selected == b.row_selected && teq(a.panel_footer, b.panel_footer) &&
           a.countdown == b.countdown && teq(a.countdown_label, b.countdown_label);
}

struct P {
    uint32_t glyph;
    const char* key;
    const char* label;
    int hold;
};
// SCREENS-RC1 lists prompts left to right; the state holds them reversed (prompts[0] is the rightmost).
void expect_prompts(const FH2HudState& s, std::initializer_list<P> left_to_right) {
    const int n = static_cast<int>(left_to_right.size());
    CHECK_EQ(static_cast<int>(s.prompt_count), n);
    int i = n - 1;
    for (const P& p : left_to_right) {
        if (i < 0 || i >= FH2_HUD_MAX_PROMPTS) break;
        const FH2HudPrompt& o = s.prompts[i];
        CHECK(o.glyph == p.glyph && teq(o.key, p.key) && teq(o.label, p.label) && o.hold == p.hold,
              "prompts[%d] is (%u, %s, %s, hold %d), not (%u, %s, %s, hold %d)", i, o.glyph, sz(o.key), sz(o.label),
              o.hold, p.glyph, p.key, p.label, p.hold);
        --i;
    }
}

void expect_tip(const FH2HudState& s, const char* before, uint32_t glyph, const char* key, const char* after) {
    CHECK_TEXT(s.tip_before, before);
    CHECK(s.tip_button.glyph == glyph, "tip button glyph %u, not %u", s.tip_button.glyph, glyph);
    CHECK_TEXT(s.tip_button.key, key);
    CHECK_TEXT(s.tip_after, after);
}

// ---- inputs ---------------------------------------------------------------------------------------------------------

constexpr float kTod1405 = 14 * 3600.0f + 5 * 60.0f + 12.0f;

UiInput base() {
    UiInput in{};
    in.now_ms      = 100000;
    in.tab         = TAB_RECIPES;
    in.hold_btn    = -1;
    in.follow      = true;
    in.speed       = SPEED_NORMAL;
    in.mm          = 35;
    in.rec_group   = GROUP_STILLS;
    in.shot_current = -1;
    in.scene       = SceneValues{0, 0, -1, WX_AS_IT_WAS, 0, 0, 0};
    in.scene_now   = SceneNow{true, kTod1405, false, 1, true, 0.0f, 0.0};
    return in;
}
UiInput shot(int count, int current, double length) {
    UiInput in      = base();
    in.tab          = TAB_SHOT;
    in.shot_count   = count;
    in.shot_current = current;
    in.shot_length  = length;
    for (int k = 0; k < count; ++k) in.key_t[k] = count > 1 ? static_cast<float>(length * k / (count - 1)) : 0.0f;
    return in;
}

// Everything back to a fresh session, in the mode, the tour done and no tips seen.
void fresh() {
    uistub::reset();
    ui_mode_closed();
    progress().tour = 5;
    ui_mode_opened();
    uistub::hud_clear();
}

HudFrame g_a, g_b;

const char* const kStillNames[6] = {"HERO", "REAR QUARTER", "PROFILE", "HEAD ON", "OVERHEAD", "LOW REAR"};
const char* const kStillLine2[6] = {"Front corner, low " MID " a still",        "Rear corner, eye level " MID " a still",
                                    "Side on, long lens " MID " a still",       "Straight ahead, low " MID " a still",
                                    "High above, looking down " MID " a still", "Behind, at ground level " MID " a still"};
const char* const kMoveNames[6]  = {"ORBIT", "PUSH IN", "PULL BACK", "CRANE UP", "SLIDE BY", "REVEAL"};
const char* const kMoveLine2[6]  = {"Half circle, clockwise " MID " 8 s " MID " makes 3 keys",
                                    "Slowly closer from the front " MID " 6 s " MID " makes 2 keys",
                                    "Rise and pull away " MID " 8 s " MID " makes 2 keys",
                                    "Straight up beside the car " MID " 6 s " MID " makes 2 keys",
                                    "Along the side, front to back " MID " 8 s " MID " makes 2 keys",
                                    "Turn from the road to the car " MID " 6 s " MID " makes 2 keys"};
const int kMoveLen[6]            = {8, 6, 8, 6, 8, 6};

void expect_shared(const FH2HudState& s, int tab) {
    CHECK_TEXT(s.tabs[0], "RECIPES");
    CHECK_TEXT(s.tabs[1], "SHOT");
    CHECK_TEXT(s.tabs[2], "SCENE");
    CHECK(s.tabs[3] == nullptr || !*s.tabs[3], "a fourth tab");
    CHECK_EQ(static_cast<int>(s.tab), tab);
    CHECK_TEXT(s.tab_keys[0], "Shift+Tab");
    CHECK_TEXT(s.tab_keys[1], "Tab");
}

// ---- the screens (SPEC 11.2; SCREENS-RC1 section 2) -------------------------------------------------------------

void test_s2_stills() {
    Case c("S2 RECIPES, a still (all six, pad and keys)");
    for (int kb = 0; kb < 2; ++kb)
        for (int i = 0; i < 6; ++i) {
            fresh();
            UiInput in   = base();
            in.keyboard  = kb != 0;
            in.rec_index = i;
            ui_build(in, g_a);
            const FH2HudState& s = g_a.state;
            check_state(s);
            expect_shared(s, TAB_RECIPES);
            CHECK_TEXT(s.line1, kStillNames[i]);
            char after[32];
            std::snprintf(after, sizeof after, "Stills %d of 6", i + 1);
            CHECK_TEXT(s.line1_after, after);
            CHECK_EQ(s.line1_after_style, FH2_HUD_TEXT_DIM);
            CHECK_TEXT(s.line2, kStillLine2[i]);
            CHECK_EQ(s.strip, FH2_HUD_STRIP_DOTS);
            CHECK_EQ(s.strip_row, 0);
            CHECK_EQ(static_cast<int>(s.mark_count), 6);
            for (int k = 0; k < 6; ++k)
                CHECK(s.marks[k].shape == FH2_HUD_MARK_DOT &&
                          s.marks[k].style == (k == i ? FH2_HUD_MARK_CURRENT : FH2_HUD_MARK_NORMAL),
                      "dot %d", k);
            expect_prompts(s, {{FH2_GLYPH_A, "Space", "Keep it", 0},
                               {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Recipe", 0},
                               {FH2_GLYPH_DPAD_DOWN, "Down", "Moves", 0},
                               {FH2_GLYPH_VIEW, "I", "Hide", 0},
                               {FH2_GLYPH_B, "Backspace", "Leave", 0}});
            CHECK_TEXT(s.chips[0].text, "FOLLOW CAR");
            CHECK(teq(s.chips[1].text, "") && s.chips[1].dots == 3 && s.chips[1].dots_filled == 2, "the speed dots");
            CHECK_TEXT(s.chips[2].text, "35 MM");
            CHECK_TEXT(s.chips[3].text, "WORLD FROZEN");
            CHECK_TEXT(s.corner.text, "");
            CHECK_EQ(g_a.parts, BAR | CHIPS);
            CHECK(!g_a.playhead && s.playhead == 0, "no playhead on a still");
            CHECK_EQ(s.centre, FH2_HUD_CENTRE_NORMAL);
            CHECK_EQ(static_cast<int>(s.row_count), 0);
        }
}

void test_s3_moves() {
    Case c("S3 RECIPES, a move (all six, playing and paused)");
    for (int i = 0; i < 6; ++i) {
        fresh();
        UiInput in     = base();
        in.rec_group   = GROUP_MOVES;
        in.rec_index   = i;
        in.rec_length  = kMoveLen[i];
        in.rec_t       = 3.4;
        in.rec_playing = true;
        ui_build(in, g_a);
        const FH2HudState& s = g_a.state;
        check_state(s);
        CHECK_TEXT(s.line1, kMoveNames[i]);
        char t[32];
        std::snprintf(t, sizeof t, "Moves %d of 6", i + 1);
        CHECK_TEXT(s.line1_after, t);
        CHECK_EQ(s.line1_after_style, FH2_HUD_TEXT_DIM);
        CHECK_TEXT(s.line2, kMoveLine2[i]);
        CHECK_EQ(s.strip, FH2_HUD_STRIP_RAIL);
        CHECK_TEXT(s.strip_left, "0:00");
        std::snprintf(t, sizeof t, "0:0%d", kMoveLen[i]);
        CHECK_TEXT(s.strip_right, t);
        std::snprintf(t, sizeof t, "0:03 / 0:0%d", kMoveLen[i]);
        CHECK_TEXT(s.strip_after, t);
        CHECK(s.playhead == 1 && g_a.playhead, "the playhead is on");
        CHECK_NEAR(g_a.playhead_at, 3.4 / kMoveLen[i], 1e-6);
        expect_prompts(s, {{FH2_GLYPH_A, "Space", "Use it", 0},
                           {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Recipe", 0},
                           {FH2_GLYPH_DPAD_UP, "Up", "Stills", 0},
                           {FH2_GLYPH_Y, "Enter", "Pause", 0},
                           {FH2_GLYPH_B, "Backspace", "Leave", 0}});
        in.rec_playing = false;
        ui_build(in, g_b);
        expect_prompts(g_b.state, {{FH2_GLYPH_A, "Space", "Use it", 0},
                                   {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Recipe", 0},
                                   {FH2_GLYPH_DPAD_UP, "Up", "Stills", 0},
                                   {FH2_GLYPH_Y, "Enter", "Play", 0},
                                   {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    }
    // The playhead is a value, never text: within one second the state stays the same (D-2).
    fresh();
    UiInput in     = base();
    in.rec_group   = GROUP_MOVES;
    in.rec_length  = 8;
    in.rec_playing = true;
    in.rec_t       = 3.05;
    ui_build(in, g_a);
    in.rec_t = 3.95;
    ui_build(in, g_b);
    CHECK(states_equal(g_a.state, g_b.state), "the state changed within a second");
    CHECK(g_a.playhead_at != g_b.playhead_at, "the playhead didn't move");
    // The loop's 0.5 s hold past the end shows the end.
    in.rec_t = 8.4;
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.strip_after, "0:08 / 0:08");
    CHECK_NEAR(g_a.playhead_at, 1.0, 1e-6);
}

void test_s4_shot() {
    Case c("S4 SHOT on key 2 of 3, moved and not; the hold ring");
    fresh();
    UiInput in    = shot(3, 1, 8.0);
    in.shot_moved = true;
    ui_build(in, g_a);
    const FH2HudState& s = g_a.state;
    check_state(s);
    expect_shared(s, TAB_SHOT);
    CHECK_TEXT(s.line1, "KEY 2 OF 3");
    CHECK_TEXT(s.line1_after, "MOVED");
    CHECK_EQ(s.line1_after_style, FH2_HUD_TEXT_WARN);
    CHECK_TEXT(s.line2, "The sticks never change a key");
    CHECK_EQ(s.strip, FH2_HUD_STRIP_RAIL);
    CHECK_TEXT(s.strip_left, "0:00");
    CHECK_TEXT(s.strip_right, "0:08");
    CHECK_TEXT(s.strip_after, "Shot 1 " MID " 0:08 " MID " Smooth");
    CHECK_EQ(static_cast<int>(s.mark_count), 3);
    const float at[3] = {0.0f, 0.5f, 1.0f};
    for (int k = 0; k < 3; ++k)
        CHECK(s.marks[k].shape == FH2_HUD_MARK_DIAMOND && s.marks[k].number == k + 1 &&
                  std::fabs(s.marks[k].at - at[k]) < 1e-6f &&
                  s.marks[k].style == (k == 1 ? FH2_HUD_MARK_CURRENT : FH2_HUD_MARK_NORMAL),
              "key %d's diamond", k + 1);
    CHECK(s.playhead == 0 && !g_a.playhead, "no playhead on a key");
    expect_prompts(s, {{FH2_GLYPH_A, "Space", "Replace key 2", 1},
                       {FH2_GLYPH_A, "Space", "Add key", 0},
                       {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0},
                       {FH2_GLYPH_Y, "Enter", "Play " MID " hold: Action", 0},
                       {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    CHECK_TEXT(s.chips[2].text, "35 MM");
    CHECK_EQ(g_a.hold, 0.0f);
    // The ring only through HudFrame.hold, only for A here (X's and View's holds have no prompt).
    in.hold_btn = BTN_A;
    in.hold     = 0.5f;
    ui_build(in, g_b);
    CHECK_NEAR(g_b.hold, 0.5, 1e-6);
    CHECK(states_equal(g_a.state, g_b.state), "the hold changed the state");
    in.hold_btn = BTN_X;
    ui_build(in, g_b);
    CHECK_EQ(g_b.hold, 0.0f);
    in.hold_btn = BTN_VIEW;
    ui_build(in, g_b);
    CHECK_EQ(g_b.hold, 0.0f);
    // Not moved: no MOVED, line 2 empty.
    in          = shot(3, 2, 8.0);
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.line1, "KEY 3 OF 3");
    CHECK_TEXT(g_a.state.line1_after, "");
    CHECK_TEXT(g_a.state.line2, "");
    CHECK(g_a.state.marks[2].style == FH2_HUD_MARK_CURRENT, "key 3 is current");
}

void test_s4_empty_one() {
    Case c("S4 SHOT empty and with one key");
    fresh();
    UiInput in = shot(0, -1, 0.0);
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.line1, "SHOT");
    CHECK_TEXT(g_a.state.line1_after, "No keys yet");
    CHECK_TEXT(g_a.state.line2, "Fly the camera, then press A to add key 1");
    CHECK_EQ(g_a.state.strip, FH2_HUD_STRIP_NONE);
    CHECK_EQ(static_cast<int>(g_a.state.mark_count), 0);
    expect_prompts(g_a.state, {{FH2_GLYPH_A, "Space", "Add key", 0}, {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    in = shot(1, 0, 0.0);
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.line1, "KEY 1 OF 1");
    CHECK_TEXT(g_a.state.line2, "Add one more key to play");
    CHECK_EQ(static_cast<int>(g_a.state.mark_count), 1);
    CHECK_EQ(g_a.state.marks[0].at, 0.0f);
    CHECK_TEXT(g_a.state.strip_right, "0:00");
    expect_prompts(g_a.state, {{FH2_GLYPH_A, "Space", "Replace key 1", 1},
                               {FH2_GLYPH_A, "Space", "Add key", 0},
                               {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0},
                               {FH2_GLYPH_Y, "Enter", "Play " MID " hold: Action", 0},
                               {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    in.shot_moved = true; // MOVED wins line 2
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.line2, "The sticks never change a key");
    CHECK_TEXT(g_a.state.line1_after, "MOVED");
}

void test_s4_playing() {
    Case c("S4 SHOT playing, paused, holding the end; playing from SCENE");
    fresh();
    UiInput in    = shot(3, 1, 8.0);
    in.play_state = PLAY_PLAYING;
    in.play_t     = 2.5;
    ui_build(in, g_a);
    const FH2HudState& s = g_a.state;
    check_state(s);
    CHECK_TEXT(s.line1, "PLAYING");
    CHECK_TEXT(s.line1_after, "0:02 / 0:08");
    CHECK(s.playhead == 1 && g_a.playhead, "the playhead is on");
    CHECK_NEAR(g_a.playhead_at, 2.5 / 8.0, 1e-6);
    for (int k = 0; k < 3; ++k) CHECK(s.marks[k].style == FH2_HUD_MARK_DIM, "mark %d isn't dim", k);
    expect_prompts(s, {{FH2_GLYPH_A, "Space", "Pause", 0},
                       {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Shorter / longer", 0},
                       {FH2_GLYPH_Y, "Enter", "Stop", 0},
                       {FH2_GLYPH_B, "Backspace", "Stop", 0}});
    CHECK_TEXT(s.corner.text, "");
    CHECK_EQ(g_a.parts, BAR | CHIPS);
    in.play_state = PLAY_PAUSED;
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.line1, "PAUSED");
    // Paused, left and right step the playhead 0.1 s (SPEC 25.3), so the time shows tenths and the playhead follows.
    CHECK_TEXT(g_a.state.line1_after, "0:02.5 / 0:08");
    CHECK(g_a.state.playhead == 1 && g_a.playhead, "no playhead while paused");
    CHECK_NEAR(g_a.playhead_at, 2.5 / 8.0, 1e-6);
    // 0.2.4: paused, A held adds a key at that moment: the hold prompt first, and its ring.
    check_state(g_a.state);
    expect_prompts(g_a.state, {{FH2_GLYPH_A, "Space", "Key here", 1},
                               {FH2_GLYPH_A, "Space", "Play on", 0},
                               {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Step", 0},
                               {FH2_GLYPH_Y, "Enter", "Stop", 0},
                               {FH2_GLYPH_B, "Backspace", "Stop", 0}});
    struct Tenths {
        double t;
        const char* text;
    };
    // The step's own times (a float's 4.1 s, a tenth less a rounding), and the ends.
    const Tenths tenths[] = {{0.0, "0:00.0 / 0:08"}, {0.1, "0:00.1 / 0:08"}, {4.1f, "0:04.1 / 0:08"}, {4.0999999, "0:04.1 / 0:08"},
                             {7.96, "0:07.9 / 0:08"}, {8.0, "0:08.0 / 0:08"}, {99.0, "0:08.0 / 0:08"}};
    for (const Tenths& x : tenths) {
        in.play_t = x.t;
        ui_build(in, g_b);
        check_state(g_b.state);
        CHECK_TEXT(g_b.state.line1_after, x.text);
    }
    in.play_t = 2.5;
    CHECK_EQ(g_a.hold, 0.0f);
    in.hold_btn = BTN_A;
    in.hold     = 0.25f;
    ui_build(in, g_b);
    CHECK_NEAR(g_b.hold, 0.25, 1e-6);
    CHECK(states_equal(g_a.state, g_b.state), "the hold changed the paused state");
    in.play_state = PLAY_PLAYING; // no hold while it plays: A pauses at once
    ui_build(in, g_b);
    CHECK_EQ(g_b.hold, 0.0f);
    // A saved slot paused isn't the player's shot: no "Key here", no ring.
    in.play_state = PLAY_PAUSED;
    in.play_slot  = 2;
    ui_build(in, g_b);
    check_state(g_b.state);
    expect_prompts(g_b.state, {{FH2_GLYPH_A, "Space", "Play on", 0},
                               {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Step", 0},
                               {FH2_GLYPH_Y, "Enter", "Stop", 0},
                               {FH2_GLYPH_B, "Backspace", "Stop", 0}});
    CHECK_TEXT(g_b.state.line1_after, "0:02.5 / 0:08");
    CHECK_EQ(g_b.hold, 0.0f);
    in.play_slot = 0;
    in.hold_btn  = -1;
    in.play_state = PLAY_END_HOLD;
    in.play_t     = 8.0;
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.line1, "PLAYING");
    CHECK_TEXT(g_a.state.line1_after, "0:08 / 0:08");
    // SCENE's Y shows SHOT's playing screen, without the panel.
    in                 = shot(3, 1, 8.0);
    in.tab             = TAB_SCENE;
    in.play_from_scene = true;
    in.play_state      = PLAY_PLAYING;
    in.play_t          = 1.0;
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.line1, "PLAYING");
    CHECK_EQ(g_a.parts & PANEL, 0u);
    // The longest: 16 keys, 2:00 (lengths-spec.py).
    in            = shot(16, 15, 120.0);
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.line1, "KEY 16 OF 16");
    CHECK_TEXT(g_a.state.prompts[4].label, "Replace key 16");
    CHECK_TEXT(g_a.state.strip_right, "2:00");
    CHECK_TEXT(g_a.state.strip_after, "Shot 1 " MID " 2:00 " MID " Smooth");
    CHECK_EQ(static_cast<int>(g_a.state.mark_count), 16);
    in.play_state = PLAY_PLAYING;
    in.play_t     = 120.0;
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.line1_after, "2:00 / 2:00");
    in.play_state = PLAY_PAUSED; // the widest paused time
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.line1_after, "2:00.0 / 2:00");
}

void set_rows_dim(UiInput& in, int row) {
    for (bool& d : in.row_dim) d = false;
    if (row >= 0) in.row_dim[row] = true;
}

// 1.0: [S8] SAVED, the slots on the panel 8 at a time, an empty and a used slot's line 1, 2 and prompts.
void test_s8_saved() {
    Case c("S8 SAVED: the slots window, empty and used, line 1 and 2, the footer, prompts, playing a slot");
    fresh();
    static SlotInfo slots[kMaxSlots];
    for (SlotInfo& x : slots) x = SlotInfo{};
    slots[0].used = true;
    std::snprintf(slots[0].name, sizeof slots[0].name, "Sample: Golden orbit");
    std::snprintf(slots[0].made, sizeof slots[0].made, "6 Nov 2026 18:30");
    slots[0].shot.count      = 3;
    slots[0].shot.keys[2].t  = 8.0f;
    slots[13].used = true;
    std::snprintf(slots[13].name, sizeof slots[13].name, "Golden hour");
    std::snprintf(slots[13].made, sizeof slots[13].made, "28 Dec 2026 23:59");
    slots[13].shot.count     = 2;
    slots[13].shot.keys[1].t = 125.0f;
    UiInput in   = base();
    in.tab       = TAB_SAVED;
    in.tab_count = 4;
    in.tabs[0] = TAB_RECIPES, in.tabs[1] = TAB_SHOT, in.tabs[2] = TAB_SCENE, in.tabs[3] = TAB_SAVED;
    in.slots      = slots;
    in.slot_count = 10;
    in.slot_sel   = 1;
    ui_build(in, g_a);
    const FH2HudState& s = g_a.state;
    check_state(s);
    CHECK_TEXT(s.tabs[3], "SAVED");
    CHECK_EQ(static_cast<int>(s.tab), 3);
    CHECK_TEXT(s.line1, "SAVED " MID " SLOT 2");
    CHECK_TEXT(s.line1_after, "Empty");
    CHECK_TEXT(s.line2, "Saves your shot and scene " MID " plays round your car");
    CHECK_EQ(static_cast<int>(s.row_count), 8);
    CHECK_TEXT(s.rows[0].label, "1  Sample: Golden orbit");
    CHECK_TEXT(s.rows[0].value, "0:08");
    CHECK_EQ(s.rows[0].style, FH2_ROW_NORMAL);
    CHECK_TEXT(s.rows[1].label, "2  (empty)");
    CHECK_EQ(s.rows[1].style, FH2_ROW_DIM);
    CHECK_EQ(static_cast<int>(s.row_selected), 1);
    CHECK_TEXT(s.panel_footer, "10 slots " MID " more after a restart (DirectorMode.ini)");
    CHECK_EQ(g_a.parts, BAR | CHIPS | PANEL);
    expect_prompts(s, {{FH2_GLYPH_A, "Space", "Save here", 0},
                       {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Slot", 0},
                       {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0},
                       {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    // A used slot past the first window: 20 slots, slot 14 selected, the window round it.
    in.slot_count = 20;
    in.slot_sel   = 13;
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.line1, "SAVED " MID " SLOT 14");
    CHECK_TEXT(g_a.state.line1_after, "2:05");
    CHECK_TEXT(g_a.state.line2, "Golden hour " MID " made 28 Dec 2026 23:59");
    CHECK_TEXT(g_a.state.rows[g_a.state.row_selected].label, "14  Golden hour");
    CHECK_EQ(static_cast<int>(g_a.state.row_selected), 4);
    CHECK_TEXT(g_a.state.rows[0].label, "10  (empty)");
    CHECK_TEXT(g_a.state.panel_footer, "20 slots " MID " more after a restart (DirectorMode.ini)");
    expect_prompts(g_a.state, {{FH2_GLYPH_A, "Space", "Replace slot 14", 1},
                               {FH2_GLYPH_A, "Space", "Use it", 0},
                               {FH2_GLYPH_Y, "Enter", "Play " MID " hold: Action", 0},
                               {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0},
                               {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    // The last slot: the window ends at it.
    in.slot_sel = 19;
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.rows[7].label, "20  (empty)");
    CHECK_EQ(static_cast<int>(g_a.state.row_selected), 7);
    // Playing slot 1 on SHOT's playing screen: the strip names the slot.
    in.tab             = TAB_SHOT;
    in.play_state      = PLAY_PLAYING;
    in.play_from_scene = true;
    in.play_slot       = 1;
    in.shot_count      = 3;
    in.shot_length     = 8.0;
    in.key_t[1] = 4.0f, in.key_t[2] = 8.0f;
    in.input_ms = in.now_ms;
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.strip_after, "Slot 1 " MID " 0:08");
    CHECK_TEXT(g_a.state.line1, "PLAYING");
}

// 1.0: [S5] Action: the countdown alone with its label and beeps, then nothing on screen while it plays.
void test_s5_action() {
    Case c("S5 Action: 3-2-1 alone with its label and beeps, then nothing of Director Mode's on screen");
    fresh();
    UiInput in         = shot(3, 2, 8.0);
    in.action_countdown = 3;
    in.action_len      = 8.0;
    ui_frame(in);
    const FH2HudState* s = uistub::last_state();
    CHECK(s != nullptr, "no state pushed");
    if (s) {
        CHECK_EQ(static_cast<int>(s->countdown), 3);
        CHECK_TEXT(s->countdown_label, "ACTION " MID " Shot 1 " MID " 0:08");
    }
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_EQ(g_a.parts, FH2_HUD_PART_COUNTDOWN | FH2_HUD_PART_INSTANT);
    in.play_slot = 2;
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.countdown_label, "ACTION " MID " Slot 2 " MID " 0:08");
    in.play_slot        = 0;
    in.action_countdown = 0;
    in.action           = true;
    in.play_state       = PLAY_PLAYING;
    ui_build(in, g_a);
    CHECK_EQ(g_a.parts, FH2_HUD_PART_INSTANT);
}

// 1.0: LENS (Tools: Advanced): the zoom and the roll on the panel, the roll on the focal length's chip.
void test_lens() {
    Case c("LENS: the zoom and roll rows, their footers and prompts, the roll on the chip");
    fresh();
    UiInput in   = base();
    in.tab       = TAB_LENS;
    in.tab_count = 5;
    in.tabs[0] = TAB_RECIPES, in.tabs[1] = TAB_SHOT, in.tabs[2] = TAB_LENS, in.tabs[3] = TAB_SCENE, in.tabs[4] = TAB_SAVED;
    in.mm        = 50;
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.tabs[2], "LENS");
    CHECK_EQ(static_cast<int>(g_a.state.tab), 2);
    CHECK_TEXT(g_a.state.line1, "LENS " MID " 50 MM " MID " LEVEL");
    CHECK_TEXT(g_a.state.line2, "A key you add or replace on SHOT keeps this");
    // SPEC 26: FOCUS and APERTURE under them (test_lens_focus); SPEC 25.1: then the key's three (test_lens_keys)
    CHECK_EQ(static_cast<int>(g_a.state.row_count), 7);
    CHECK_TEXT(g_a.state.rows[0].label, "ZOOM");
    CHECK_TEXT(g_a.state.rows[0].value, "50 mm");
    CHECK_TEXT(g_a.state.rows[1].label, "ROLL");
    CHECK_TEXT(g_a.state.rows[1].value, "Level");
    CHECK_TEXT(g_a.state.chips[2].text, "50 MM");
    CHECK_TEXT(g_a.state.panel_footer, "Left and right zoom in steps; hold to keep zooming.");
    CHECK_EQ(g_a.parts, BAR | CHIPS | PANEL);
    expect_prompts(g_a.state, {{FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Row", 0},
                               {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Zoom", 0},
                               {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    in.lens_row = LENS_ROLL;
    in.roll     = -12.4;
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.line1, "LENS " MID " 50 MM " MID " ROLL -12\xC2\xB0");
    CHECK_TEXT(g_a.state.rows[1].value, "-12\xC2\xB0");
    CHECK_TEXT(g_a.state.chips[2].text, "50 MM -12\xC2\xB0");
    CHECK_EQ(static_cast<int>(g_a.state.row_selected), 1);
    CHECK_TEXT(g_a.state.panel_footer, "Tilts the picture a degree a step; A levels it.");
    expect_prompts(g_a.state, {{FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Row", 0},
                               {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Roll", 0},
                               {FH2_GLYPH_A, "Space", "Level", 0},
                               {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    in.roll = 90.0;
    in.mm   = 200;
    ui_build(in, g_a);
    check_state(g_a.state); // the widest chip and line 1
    CHECK_TEXT(g_a.state.chips[2].text, "200 MM +90\xC2\xB0");
}

// SPEC 26: LENS's FOCUS and APERTURE rows: their values, footers and prompts; the aperture on line 1 and the chip;
// grey when the game's depth of field can't be used; every text within its width.
void test_lens_focus() {
    Case c("LENS: the focus and aperture rows, their values, footers, prompts and widths; grey when off");
    fresh();
    UiInput in   = base();
    in.tab       = TAB_LENS;
    in.tab_count = 5;
    in.tabs[0] = TAB_RECIPES, in.tabs[1] = TAB_SHOT, in.tabs[2] = TAB_LENS, in.tabs[3] = TAB_SCENE, in.tabs[4] = TAB_SAVED;
    in.mm        = 50;
    in.far_m     = 6.24; // the camera's distance to the car
    in.lens_row  = LENS_FOCUS;
    ui_build(in, g_a);
    const FH2HudState& s = g_a.state;
    check_state(s);
    // Off and on the car, the default: nothing on line 1 or the chip.
    CHECK_TEXT(s.rows[2].label, "FOCUS");
    CHECK_TEXT(s.rows[2].value, "On the car (6.2 m)");
    CHECK_TEXT(s.rows[3].label, "APERTURE");
    CHECK_TEXT(s.rows[3].value, "Off");
    CHECK(s.rows[2].style == FH2_ROW_NORMAL && s.rows[3].style == FH2_ROW_NORMAL, "a row is grey by default");
    CHECK_EQ(static_cast<int>(s.row_selected), 2);
    CHECK_TEXT(s.line1, "LENS " MID " 50 MM " MID " LEVEL");
    CHECK_TEXT(s.chips[2].text, "50 MM");
    CHECK_TEXT(s.panel_footer, "Follows your car. Nothing blurs until APERTURE is on.");
    CHECK_EQ(g_a.parts, BAR | CHIPS | PANEL);
    expect_prompts(s, {{FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Row", 0},
                       {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Nearer / further", 0},
                       {FH2_GLYPH_A, "Space", "On the car", 0},
                       {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    in.lens_row = LENS_APERTURE;
    ui_build(in, g_a);
    check_state(s);
    CHECK_TEXT(s.panel_footer, "Off: everything is sharp. A lower f-number blurs more.");
    expect_prompts(s, {{FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Row", 0},
                       {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Aperture", 0},
                       {FH2_GLYPH_A, "Space", "On / off", 0},
                       {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    // On: the f-number on the row, line 1 and the chip, and what such a lens keeps sharp (50 mm, f/8, 5.00 m: the
    // thin-lens sums of shot_test, 3.39 m to 9.53 m).
    in.aperture = 8.0;
    in.focus_m  = 5.0;
    ui_build(in, g_a);
    check_state(s);
    CHECK_TEXT(s.rows[2].value, "5.00 m");
    CHECK_TEXT(s.rows[3].value, "f/8");
    CHECK_TEXT(s.line1, "LENS " MID " 50 MM " MID " LEVEL " MID " F/8");
    CHECK_TEXT(s.chips[2].text, "50 MM F/8");
    CHECK_TEXT(s.panel_footer, "A lower f-number blurs more. Sharp from 3.4 m to 9.5 m.");
    in.lens_row = LENS_FOCUS;
    ui_build(in, g_a);
    CHECK_TEXT(s.panel_footer, "Sharpest at this distance. A puts it back on your car.");
    in.focus_m = 0.0;
    ui_build(in, g_a);
    CHECK_TEXT(s.rows[2].value, "On the car (6.2 m)");
    CHECK_TEXT(s.panel_footer, "Follows your car. Left and right set a distance instead.");
    in.aperture = 0.0;
    in.focus_m  = 4.8;
    ui_build(in, g_a);
    CHECK_TEXT(s.rows[2].value, "4.80 m");
    CHECK_TEXT(s.panel_footer, "Sharpest at this distance. Nothing blurs until APERTURE is on.");
    // A wide lens stopped down: sharp to the horizon (24 mm, f/8, on the car 20 m away: from 2.1 m).
    in.lens_row = LENS_APERTURE;
    in.mm       = 24;
    in.aperture = 8.0;
    in.focus_m  = 0.0;
    in.far_m    = 20.0;
    ui_build(in, g_a);
    check_state(s);
    CHECK_TEXT(s.rows[2].value, "On the car (20 m)");
    CHECK_TEXT(s.panel_footer, "A lower f-number blurs more. Sharp from 2.1 m to the horizon.");
    // The f-numbers as they are written, the distances' digits, and the roll beside the aperture on the chip.
    struct F {
        double a;
        const char* text;
    };
    const F fs[] = {{1.0, "f/1"}, {1.4, "f/1.4"}, {2.0, "f/2"}, {2.8, "f/2.8"}, {4.0, "f/4"}, {5.6, "f/5.6"}, {8.0, "f/8"},
                    {11.0, "f/11"}, {16.0, "f/16"}, {22.0, "f/22"}, {3.36, "f/3.4"}, {9.97, "f/10"}, {44.9, "f/45"}};
    for (const F& f : fs) {
        in.aperture = f.a;
        ui_build(in, g_a);
        check_state(s);
        CHECK_TEXT(s.rows[3].value, f.text);
    }
    struct D {
        double m;
        const char* text;
    };
    const D ds[] = {{0.5, "0.50 m"}, {9.994, "9.99 m"}, {12.34, "12.3 m"}, {140.4, "140 m"}, {2000.0, "2000 m"}};
    for (const D& d : ds) {
        in.focus_m = d.m;
        ui_build(in, g_a);
        check_state(s);
        CHECK_TEXT(s.rows[2].value, d.text);
    }
    in.mm = 200, in.roll = -90.0, in.aperture = 5.6, in.focus_m = 0.0, in.far_m = 2999.0;
    ui_build(in, g_a);
    check_state(s); // the widest line 1, chip and focus value
    CHECK_TEXT(s.line1, "LENS " MID " 200 MM " MID " ROLL -90\xC2\xB0 " MID " F/5.6");
    CHECK_TEXT(s.chips[2].text, "200 -90\xC2\xB0 F/5.6");
    CHECK_TEXT(s.rows[2].value, "On the car (2000 m)");
    // Every zoom stop, f-number and distance: each text within its length and its drawn width.
    in.roll = 0.0;
    for (int mm : {14, 18, 24, 28, 35, 50, 70, 85, 105, 135, 200})
        for (const F& f : fs)
            for (double m : {0.5, 0.94, 3.07, 9.96, 47.3, 99.96, 512.0, 1999.6})
                for (int row : {LENS_FOCUS, LENS_APERTURE})
                    for (int fixed = 0; fixed < 2; ++fixed) {
                        in.mm = mm, in.aperture = f.a, in.lens_row = row;
                        in.focus_m = fixed ? m : 0.0;
                        in.far_m   = m;
                        ui_build(in, g_a);
                        check_state(s);
                    }
    // Grey: the checks failed at start-up (or Focus=0), and the game's refusal when the aperture was turned on. The
    // aperture then shows nowhere, whatever the camera holds.
    in = base();
    in.tab = TAB_LENS, in.mm = 50, in.far_m = 6.24, in.lens_row = LENS_APERTURE, in.aperture = 2.8;
    for (int off = 1; off <= 2; ++off) {
        in.lens_off = off;
        for (int row : {LENS_FOCUS, LENS_APERTURE}) {
            in.lens_row = row;
            ui_build(in, g_a);
            check_state(s);
            CHECK(s.rows[2].style == FH2_ROW_DIM && s.rows[3].style == FH2_ROW_DIM, "the rows aren't grey (off %d)", off);
            CHECK(s.rows[0].style == FH2_ROW_NORMAL && s.rows[1].style == FH2_ROW_NORMAL, "ZOOM or ROLL is grey");
            CHECK_TEXT(s.rows[3].value, "Off");
            CHECK_TEXT(s.line1, "LENS " MID " 50 MM " MID " LEVEL");
            CHECK_TEXT(s.chips[2].text, "50 MM");
            CHECK_TEXT(s.panel_footer, off == 1 ? "Off this time: the game's code didn't match. See the log."
                                                : "Off this time: the game didn't take it. See the log.");
        }
        in.lens_row = LENS_ZOOM;
        ui_build(in, g_a);
        CHECK_TEXT(s.panel_footer, "Left and right zoom in steps; hold to keep zooming.");
    }
    // The aperture shows on the chip on every tab (SHOT here), as the zoom and the roll do.
    UiInput sh  = shot(2, 0, 4.0);
    sh.mm       = 85;
    sh.aperture = 1.4;
    ui_build(sh, g_a);
    check_state(s);
    CHECK_TEXT(s.chips[2].text, "85 MM F/1.4");
    // (LENS's controls card, with A's rows for the two: test_lens_keys.)
    // The aperture's hint is once a launch (LENS posts it once), not once ever: showing it marks nothing as seen.
    fresh();
    in          = base();
    in.tab      = TAB_LENS;
    in.aperture = 2.8;
    tip_post(TIP_APERTURE_HINT);
    for (uint64_t t = 1000; t <= 3000; t += 100) {
        in.now_ms = t;
        ui_frame(in);
    }
    CHECK(uistub::last_state() && teq(uistub::last_state()->tip_before, "A long zoom or a low f-number"), "the hint isn't on the card");
    CHECK(progress().tips_seen == 0 && progress().tips_seen_hi == 0, "the hint was kept as seen");
    // It goes when the aperture goes off again (or the game refused it: the session then shows no aperture).
    in.aperture = 0.0;
    in.now_ms   = 3100;
    ui_frame(in);
    CHECK(uistub::last_state() && teq(uistub::last_state()->tip_before, ""), "the hint stayed with the aperture off");
}

void test_s6_scene() {
    Case c("S6 SCENE: rows, values, footers, line 1, prompts");
    fresh();
    UiInput in = base();
    in.tab     = TAB_SCENE;
    in.scene   = SceneValues{1, 1, 18 * 60 + 30, WX_CLEAR, 1, 0, 0};
    ui_build(in, g_a);
    const FH2HudState& s = g_a.state;
    check_state(s);
    expect_shared(s, TAB_SCENE);
    CHECK_TEXT(s.line1, "SCENE " MID " 18:30 " MID " CLEAR " MID " NO TRAFFIC");
    CHECK_TEXT(s.line2, "Applies to the whole shot");
    const char* labels[7] = {"LOOK", "TRAFFIC", "TIME", "WEATHER", "CLOCK", "GAME SPEED", "WHEN YOU LEAVE"};
    const char* values[7] = {"Golden hour " MID " 18:30, clear", "Off", "18:30", "Clear", "Stopped", "Frozen",
                             "Put the world back"};
    CHECK_EQ(static_cast<int>(s.row_count), 7);
    for (int r = 0; r < 7; ++r) {
        CHECK_TEXT(s.rows[r].label, labels[r]);
        CHECK_TEXT(s.rows[r].value, values[r]);
        CHECK_EQ(s.rows[r].style, FH2_ROW_NORMAL);
    }
    CHECK_EQ(static_cast<int>(s.row_selected), 0);
    CHECK_TEXT(s.panel_footer, "Sets the time and weather together.");
    CHECK_EQ(g_a.parts, BAR | CHIPS | PANEL);
    expect_prompts(s, {{FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Row", 0},
                       {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Change", 0},
                       {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0},
                       {FH2_GLYPH_Y, "Enter", "Play " MID " hold: Action", 0},
                       {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    const char* footers[7] = {
        "Sets the time and weather together.",
        "Off clears the cars and drivatars until you leave.",
        "Hold left or right to run the time of day in 15-minute steps.",
        "Weather cuts straight over; it doesn't blend.",
        "Stopped holds the time; Running lets it move with the world.",
        "Frozen holds the world. Faster needs the car standing still.",
        "Keep this scene keeps the time and weather; traffic comes back."};
    for (int r = 0; r < 7; ++r) {
        in.scene_row = r;
        ui_build(in, g_a);
        CHECK_EQ(static_cast<int>(g_a.state.row_selected), r);
        CHECK_TEXT(g_a.state.panel_footer, footers[r]);
    }
    in.scene.leave = 1;
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.rows[6].value, "Keep this scene");
    // GAME SPEED grey: with the car moving the decided footer; a lever off: "Not available this time".
    in.scene_row         = ROW_SPEED;
    in.scene_now.car_mps = 5.0;
    set_rows_dim(in, ROW_SPEED);
    ui_build(in, g_a);
    CHECK_EQ(g_a.state.rows[ROW_SPEED].style, FH2_ROW_DIM);
    CHECK_TEXT(g_a.state.panel_footer, "Game speed works with the car standing still. Stop the car to change it.");
    in.scene_now.car_mps = 0.0;
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.panel_footer, "Off this time: the game's code didn't match. See the log.");
    in.scene_row = ROW_TRAFFIC;
    set_rows_dim(in, ROW_TRAFFIC);
    ui_build(in, g_a);
    CHECK_EQ(g_a.state.rows[ROW_TRAFFIC].style, FH2_ROW_DIM);
    CHECK_TEXT(g_a.state.panel_footer, "Off this time: the game's code didn't match. See the log.");
}

void test_scene_values() {
    Case c("SCENE: every value of every row, As it was and Custom");
    fresh();
    UiInput in = base();
    in.tab     = TAB_SCENE;
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.rows[0].value, "As it was");
    CHECK_TEXT(g_a.state.rows[1].value, "On");
    CHECK_TEXT(g_a.state.rows[2].value, "As it was " MID " 14:05");
    CHECK_TEXT(g_a.state.rows[3].value, "As it was " MID " Cloudy");
    CHECK_TEXT(g_a.state.rows[4].value, "Running");
    CHECK_TEXT(g_a.state.line1, "SCENE " MID " 14:05 " MID " CLOUDY");
    const char* looks[8] = {"As it was",
                            "Golden hour " MID " 18:30, clear",
                            "Midday " MID " 12:00, clear",
                            "Overcast " MID " 14:00, cloudy",
                            "Dusk " MID " 20:30, clear",
                            "Night " MID " 23:00, clear",
                            "Storm " MID " 16:00, storm",
                            "Dawn " MID " 06:30, clear"};
    for (int k = 0; k < 8; ++k) {
        in.scene.look = k;
        ui_build(in, g_a);
        CHECK_TEXT(g_a.state.rows[0].value, looks[k]);
    }
    in.scene.look = -1;
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.rows[0].value, "Custom");
    const char* wx[5] = {"As it was " MID " Cloudy", "Clear", "Cloudy", "Threatening", "Storm"};
    for (int w = 0; w < 5; ++w) {
        in.scene.weather = w;
        ui_build(in, g_a);
        CHECK_TEXT(g_a.state.rows[3].value, wx[w]);
    }
    const char* speeds[5] = {"Frozen", "One tenth", "Quarter speed", "Half speed", "Normal speed"};
    for (int v = 0; v < 5; ++v) {
        in.scene.speed = v;
        ui_build(in, g_a);
        CHECK_TEXT(g_a.state.rows[5].value, speeds[v]);
    }
    in.scene.time_min = 0;
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.rows[2].value, "00:00");
    in.scene.time_min = 23 * 60 + 45;
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.rows[2].value, "23:45");
    // The longest line 1 (lengths-spec.py): 40.
    in.scene = SceneValues{-1, 1, 18 * 60 + 30, WX_THREATENING, 1, 0, 0};
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.line1, "SCENE " MID " 18:30 " MID " THREATENING " MID " NO TRAFFIC");
    // Nothing known of the game's own scene: "As it was" alone.
    in.scene           = SceneValues{0, 0, -1, WX_AS_IT_WAS, 0, 0, 0};
    in.scene_now.valid = false;
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.rows[2].value, "As it was");
    CHECK_TEXT(g_a.state.rows[3].value, "As it was");
    CHECK_TEXT(g_a.state.line1, "SCENE");
    // The game's own weather by severity, in line 1 in capitals.
    in.scene_now       = SceneNow{true, 6 * 3600.0f, false, 3, true, 0.0f, 0.0};
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.rows[3].value, "As it was " MID " Storm");
    CHECK_TEXT(g_a.state.line1, "SCENE " MID " 06:00 " MID " STORM");
}

// SPEC 25.1: LENS's KEY, TIME and MOTION rows, under the camera's four (0.2.4 had them on a panel of SHOT's).
void test_lens_keys() {
    Case c("LENS's key rows: values, footers, line 2 and prompts; key 1 and no key grey; every motion; the widest");
    fresh();
    UiInput in      = shot(5, 2, 20.0);
    const float t[] = {0.0f, 8.0f, 12.8f, 16.0f, 20.0f};
    for (int k = 0; k < 5; ++k) in.key_t[k] = t[k];
    in.tab       = TAB_LENS;
    in.tab_count = 5;
    in.tabs[0] = TAB_RECIPES, in.tabs[1] = TAB_SHOT, in.tabs[2] = TAB_LENS, in.tabs[3] = TAB_SCENE, in.tabs[4] = TAB_SAVED;
    in.mm        = 50;
    in.far_m     = 6.24;
    in.lens_row  = LENS_KEY;
    ui_build(in, g_a);
    const FH2HudState& s = g_a.state;
    check_state(s);
    CHECK_EQ(g_a.parts, BAR | CHIPS | PANEL);
    CHECK_TEXT(s.line1, "LENS " MID " 50 MM " MID " LEVEL");
    CHECK_TEXT(s.line1_after, "");
    CHECK_TEXT(s.line2, "TIME and MOTION change key 3 itself, at once");
    CHECK_EQ(s.strip, FH2_HUD_STRIP_NONE);
    CHECK_EQ(static_cast<int>(s.row_count), 7);
    const char* labels[7] = {"ZOOM", "ROLL", "FOCUS", "APERTURE", "KEY", "TIME", "MOTION"};
    for (int r = 0; r < 7; ++r) {
        CHECK_TEXT(s.rows[r].label, labels[r]);
        CHECK_EQ(s.rows[r].style, FH2_ROW_NORMAL);
    }
    CHECK_TEXT(s.rows[4].value, "3 of 5");
    CHECK_TEXT(s.rows[5].value, "4.8 s after key 2");
    CHECK_TEXT(s.rows[6].value, "Smooth");
    CHECK_EQ(static_cast<int>(s.row_selected), 4);
    CHECK_TEXT(s.panel_footer, "Left and right go to the key before or after.");
    expect_prompts(s, {{FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Row", 0},
                       {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Key", 0},
                       {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0},
                       {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    in.hold_btn = BTN_A; // no hold prompt on these rows, so no ring
    in.hold     = 0.5f;
    ui_build(in, g_b);
    CHECK_EQ(g_b.hold, 0.0f);
    in.hold_btn = -1;
    // On one of the camera's four rows line 2 is theirs, and the key's rows read the same.
    in.lens_row = LENS_ROLL;
    ui_build(in, g_a);
    check_state(s);
    CHECK_TEXT(s.line2, "A key you add or replace on SHOT keeps this");
    CHECK_TEXT(s.rows[4].value, "3 of 5");
    CHECK_TEXT(s.rows[5].value, "4.8 s after key 2");
    CHECK_TEXT(s.rows[6].value, "Smooth");
    // TIME's footer has the key's own time; MOTION's says what the choice does.
    in.lens_row = LENS_TIME;
    ui_build(in, g_a);
    check_state(s);
    CHECK_EQ(static_cast<int>(s.row_selected), 5);
    CHECK_TEXT(s.line2, "TIME and MOTION change key 3 itself, at once");
    CHECK_TEXT(s.panel_footer, "Key 3 arrives 12.8 s into the shot; the later keys move with it.");
    expect_prompts(s, {{FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Row", 0},
                       {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Earlier / later", 0},
                       {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0},
                       {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    const char* names[MOTION_COUNT] = {"Smooth", "Linear", "Ease in", "Ease out", "Ease in and out", "Cut"};
    const char* says[MOTION_COUNT]  = {"Smooth glides here and on through the keys without a stop.",
                                       "Linear moves here at a steady speed.",
                                       "Ease in starts slowly, then speeds up all the way here.",
                                       "Ease out slows down and settles onto this key.",
                                       "Ease in and out starts slowly and settles onto this key.",
                                       "Cut stays on the key before, then jumps here at this key's time."};
    in.lens_row = LENS_MOTION;
    for (int m = 0; m < MOTION_COUNT; ++m) {
        in.key_motion[2] = static_cast<uint8_t>(m);
        ui_build(in, g_a);
        check_state(s);
        CHECK_EQ(static_cast<int>(s.row_selected), 6);
        CHECK_TEXT(s.rows[6].value, names[m]);
        CHECK_TEXT(s.panel_footer, says[m]);
    }
    expect_prompts(s, {{FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Row", 0},
                       {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Motion", 0},
                       {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0},
                       {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    in.key_motion[2] = 200; // a motion this build doesn't know reads as Smooth
    ui_build(in, g_a);
    CHECK_TEXT(s.rows[6].value, "Smooth");
    in.key_motion[2] = 0;
    // Key 1: always at 0:00 and nothing moves into it, both grey.
    in.shot_current = 0;
    for (int row = LENS_KEY; row <= LENS_MOTION; ++row) {
        in.lens_row = row;
        ui_build(in, g_a);
        check_state(s);
        CHECK_TEXT(s.line2, "Key 1 starts the shot at 0:00");
        CHECK_TEXT(s.rows[4].value, "1 of 5");
        CHECK_TEXT(s.rows[5].value, "0:00 " MID " the start");
        CHECK_TEXT(s.rows[6].value, "None");
        CHECK(s.rows[4].style == FH2_ROW_NORMAL && s.rows[5].style == FH2_ROW_DIM && s.rows[6].style == FH2_ROW_DIM,
              "key 1's TIME and MOTION aren't grey");
        CHECK_TEXT(s.panel_footer, row == LENS_KEY    ? "Left and right go to the key before or after."
                                   : row == LENS_TIME ? "Key 1 is always at 0:00, the start of the shot."
                                                      : "Key 1 starts the shot, so nothing moves into it.");
    }
    // The camera off the current key (SHOT's MOVED) changes nothing here: the rows still act on that key.
    in.shot_current = 2;
    in.lens_row     = LENS_TIME;
    ui_build(in, g_a);
    in.shot_moved = true;
    ui_build(in, g_b);
    CHECK(states_equal(g_a.state, g_b.state), "MOVED changed LENS");
    in.shot_moved = false;
    // FOCUS and APERTURE grey (the game's depth of field is off): the key's rows aren't.
    in.lens_off = 1;
    ui_build(in, g_a);
    check_state(s);
    CHECK(s.rows[2].style == FH2_ROW_DIM && s.rows[3].style == FH2_ROW_DIM && s.rows[4].style == FH2_ROW_NORMAL &&
              s.rows[5].style == FH2_ROW_NORMAL && s.rows[6].style == FH2_ROW_NORMAL,
          "with the focus off the wrong rows are grey");
    CHECK_TEXT(s.panel_footer, "Key 3 arrives 12.8 s into the shot; the later keys move with it.");
    in.lens_off = 0;
    // Far from the car: the alert in the middle, the row's own prompts and the panel (as SCENE).
    in.far_warn = true;
    in.far_m    = 700.0;
    ui_build(in, g_a);
    check_state(s);
    CHECK_TEXT(s.line1, "FAR FROM YOUR CAR");
    CHECK_TEXT(s.prompts[2].label, "Earlier / later");
    CHECK_EQ(g_a.parts, BAR | CHIPS | PANEL);
    in.far_warn = false;
    in.far_m    = 6.24;
    // No key yet: the three rows grey, and line 2 and the footer say where keys come from.
    in.shot_count   = 0;
    in.shot_current = -1;
    for (int row = LENS_KEY; row <= LENS_MOTION; ++row) {
        in.lens_row = row;
        ui_build(in, g_a);
        check_state(s);
        CHECK_EQ(static_cast<int>(s.row_count), 7);
        CHECK_TEXT(s.rows[4].value, "None yet");
        CHECK_TEXT(s.rows[5].value, "");
        CHECK_TEXT(s.rows[6].value, "");
        CHECK(s.rows[4].style == FH2_ROW_DIM && s.rows[5].style == FH2_ROW_DIM && s.rows[6].style == FH2_ROW_DIM,
              "with no key the key's rows aren't grey");
        CHECK_TEXT(s.line2, "No keys yet. Add one on SHOT, then set it here");
        CHECK_TEXT(s.panel_footer, "Add a key on SHOT first: these three rows are for the shot's keys.");
        CHECK_EQ(static_cast<int>(s.prompt_count), 4);
    }
    in.lens_row = LENS_ZOOM;
    ui_build(in, g_a);
    CHECK_TEXT(s.line2, "A key you add or replace on SHOT keeps this");
    CHECK_TEXT(s.rows[4].value, "None yet");
    // The widest: key 16 of 16 at 2:00, the longest gap, with key caps, every row and motion.
    in = shot(16, 15, 120.0);
    for (int k = 0; k < 15; ++k) in.key_t[k] = 0.1f * static_cast<float>(k);
    in.key_t[15] = 119.9f;
    in.tab       = TAB_LENS;
    in.keyboard  = true;
    in.mm = 200, in.roll = -90.0, in.aperture = 5.6, in.far_m = 2999.0;
    for (int row = 0; row < LENS_ROW_COUNT; ++row)
        for (int m = 0; m < MOTION_COUNT; ++m) {
            in.lens_row       = row;
            in.key_motion[15] = static_cast<uint8_t>(m);
            ui_build(in, g_a);
            check_state(s);
        }
    CHECK_TEXT(s.rows[4].value, "16 of 16");
    CHECK_TEXT(s.rows[5].value, "118.5 s after key 15");
    CHECK_TEXT(s.line2, "TIME and MOTION change key 16 itself, at once");
    in.lens_row = LENS_TIME;
    ui_build(in, g_a);
    check_state(s);
    CHECK_TEXT(s.panel_footer, "Key 16 arrives 119.9 s into the shot; the later keys move with it.");
    // SHOT itself has no panel any more, whatever its keys: the bar, the chips and the rail.
    in = shot(3, 1, 8.0);
    ui_build(in, g_a);
    CHECK_EQ(g_a.parts, BAR | CHIPS);
    CHECK_EQ(static_cast<int>(s.row_count), 0);
    CHECK_EQ(s.strip, FH2_HUD_STRIP_RAIL);
    // The rail's last word on SHOT: the one motion every key after the first has, else "Mixed"; key 1's is never read.
    in = shot(5, 2, 20.0);
    for (int m = 0; m < MOTION_COUNT; ++m) {
        in.key_motion[2] = static_cast<uint8_t>(m);
        ui_build(in, g_a);
        check_state(s);
        CHECK_TEXT(s.strip_after, m ? "Shot 1 " MID " 0:20 " MID " Mixed" : "Shot 1 " MID " 0:20 " MID " Smooth");
        for (int k = 1; k < 5; ++k) in.key_motion[k] = static_cast<uint8_t>(m);
        ui_build(in, g_a);
        check_state(s);
        CHECK(std::string(s.strip_after) == std::string("Shot 1 " MID " 0:20 " MID " ") + names[m], "the rail says %s", s.strip_after);
        for (int k = 1; k < 5; ++k) in.key_motion[k] = 0;
    }
    in.key_motion[0] = MOTION_CUT;
    ui_build(in, g_a);
    CHECK_TEXT(s.strip_after, "Shot 1 " MID " 0:20 " MID " Smooth");
    // LENS's controls card over a key row: the card's rows (the d-pad's one row, A's three, the key's three), the
    // row's own prompts under it.
    in          = shot(5, 2, 20.0);
    in.tab      = TAB_LENS;
    in.lens_row = LENS_MOTION;
    ui_build(in, g_b);
    in.card = true;
    for (int kb = 0; kb < 2; ++kb) {
        in.keyboard = kb != 0;
        ui_build(in, g_a);
        check_state(s);
        CHECK_EQ(static_cast<int>(s.row_count), 8);
        CHECK_TEXT(s.rows[0].label, "LENS " MID " CONTROLS");
        CHECK_TEXT(s.rows[1].label, kb ? "ARROWS" : "D-PAD");
        CHECK_TEXT(s.rows[1].value, "Row " MID " left / right: change");
        CHECK_TEXT(s.rows[2].label, kb ? "SPACE " MID " ROLL" : "A " MID " ROLL");
        CHECK_TEXT(s.rows[3].label, kb ? "SPACE " MID " FOCUS" : "A " MID " FOCUS");
        CHECK_TEXT(s.rows[3].value, "Back on the car");
        CHECK_TEXT(s.rows[4].label, kb ? "SPACE " MID " APERTURE" : "A " MID " APERTURE");
        CHECK_TEXT(s.rows[4].value, "Off / on");
        CHECK_TEXT(s.rows[5].label, kb ? "ARROWS " MID " KEY" : "D-PAD " MID " KEY");
        CHECK_TEXT(s.rows[5].value, "The key before or after");
        CHECK_TEXT(s.rows[6].label, kb ? "ARROWS " MID " TIME" : "D-PAD " MID " TIME");
        CHECK_TEXT(s.rows[6].value, "Earlier / later " MID " hold: faster");
        CHECK_TEXT(s.rows[7].label, kb ? "ARROWS " MID " MOTION" : "D-PAD " MID " MOTION");
        CHECK_TEXT(s.rows[7].value, "How the camera arrives");
        for (int i = 0; i < FH2_HUD_MAX_PROMPTS; ++i)
            CHECK(prompts_equal(s.prompts[i], g_b.state.prompts[i]), "the card changed the row's prompt %d", i);
    }
    // The tip for Tools: Basic (no LENS) is once a launch, not once ever: showing it marks nothing as seen.
    fresh();
    in = shot(3, 1, 8.0);
    tip_post(TIP_LENS_KEYS);
    for (uint64_t now = 1000; now <= 3000; now += 100) {
        in.now_ms = now;
        ui_frame(in);
    }
    CHECK(uistub::last_state() && teq(uistub::last_state()->tip_before, "A key's time and motion are on LENS."),
          "the LENS tip isn't on the card");
    CHECK(progress().tips_seen == 0 && progress().tips_seen_hi == 0, "the LENS tip was kept as seen");
}

void test_s10_far() {
    Case c("S10 far from the car, on SHOT and SCENE");
    fresh();
    UiInput in = shot(3, 1, 8.0);
    in.far_warn = true;
    in.far_m    = 1234.0;
    ui_build(in, g_a);
    const FH2HudState& s = g_a.state;
    check_state(s);
    CHECK_EQ(s.centre, FH2_HUD_CENTRE_ALERT);
    CHECK_TEXT(s.line1, "FAR FROM YOUR CAR");
    CHECK_TEXT(s.line1_after, "1.2 km");
    CHECK_TEXT(s.line2, "Detail drops out here");
    expect_prompts(s, {{FH2_GLYPH_R3, "Home", "Back to car", 1},
                       {FH2_GLYPH_A, "Space", "Add key", 0},
                       {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0},
                       {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    in.hold_btn = BTN_R3;
    in.hold     = 0.7f;
    ui_build(in, g_b);
    CHECK_NEAR(g_b.hold, 0.7, 1e-6);
    in.hold_btn = BTN_A;
    ui_build(in, g_b);
    CHECK_EQ(g_b.hold, 0.0f);
    in.hold_btn = -1;
    in.far_m    = 1299.9;
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.line1_after, "1.2 km");
    in.far_m = 1300.0;
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.line1_after, "1.3 km");
    // With no key yet the prompts are the same four.
    in          = shot(0, -1, 0.0);
    in.far_warn = true;
    in.far_m    = 800.0;
    ui_build(in, g_a);
    check_state(g_a.state);
    expect_prompts(g_a.state, {{FH2_GLYPH_R3, "Home", "Back to car", 1},
                               {FH2_GLYPH_A, "Space", "Add key", 0},
                               {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0},
                               {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    // SCENE keeps its own prompts and its panel.
    in          = base();
    in.tab      = TAB_SCENE;
    in.far_warn = true;
    in.far_m    = 612.0;
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_EQ(g_a.state.centre, FH2_HUD_CENTRE_ALERT);
    CHECK_TEXT(g_a.state.line1, "FAR FROM YOUR CAR");
    CHECK_TEXT(g_a.state.line1_after, "0.6 km");
    CHECK_TEXT(g_a.state.prompts[3].label, "Change");
    CHECK_EQ(g_a.parts, BAR | CHIPS | PANEL);
}

void test_s9_cards() {
    Case c("S9 the controls cards, pad and keys");
    struct Row {
        const char* pad;
        const char* keys;
        const char* value;
    };
    const char* heads[3]    = {"RECIPES " MID " CONTROLS", "SHOT " MID " CONTROLS", "SCENE " MID " CONTROLS"};
    const Row cards[3][7] = {
        {{"LEFT STICK", "W A S D", "Circle " MID " closer and further"},
         {"RIGHT STICK", "MOUSE (RIGHT BUTTON)", "Where the car sits"},
         {"LT / RT", "Q / E", "Lower / higher"},
         {"LB / RB", "SHIFT+TAB / TAB", "Tab"},
         {"L3", "- / =", "Camera speed"},
         {"X", "CTRL+Z", "Undo"},
         {"D-PAD", "ARROWS", "Recipe " MID " down: moves"}},
        {{"LEFT STICK", "W A S D", "Move"},
         {"RIGHT STICK", "MOUSE (RIGHT BUTTON)", "Look"},
         {"LT / RT", "Q / E", "Down / up"},
         {"LB / RB", "SHIFT+TAB / TAB", "Tab"},
         {"L3", "- / =", "Camera speed"},
         {"R3", "F / HOME", "Follow " MID " hold: back to car"},
         {"D-PAD", "ARROWS", "Keys " MID " up and down: zoom"}},
        {{"D-PAD UP / DOWN", "UP / DOWN", "Row"},
         {"D-PAD LEFT / RIGHT", "LEFT / RIGHT", "Change " MID " hold: repeat"},
         {"X", "CTRL+Z", "Undo"},
         {"Y", "ENTER", "Play " MID " hold: Action"},
         {"LEFT STICK", "W A S D", "Move"},
         {"RIGHT STICK", "MOUSE (RIGHT BUTTON)", "Look"},
         {"LB / RB", "SHIFT+TAB / TAB", "Tab"}}};
    for (int tab = 0; tab < 3; ++tab)
        for (int kb = 0; kb < 2; ++kb) {
            fresh();
            UiInput in  = tab == TAB_SHOT ? shot(3, 1, 8.0) : base();
            in.tab      = tab;
            in.keyboard = kb != 0;
            ui_build(in, g_b); // the same tab without the card
            in.card = true;
            ui_build(in, g_a);
            const FH2HudState& s = g_a.state;
            check_state(s);
            CHECK_EQ(static_cast<int>(s.row_count), 8);
            CHECK_TEXT(s.rows[0].label, heads[tab]);
            CHECK_EQ(s.rows[0].style, FH2_ROW_HEADING);
            for (int r = 0; r < 7; ++r) {
                CHECK_TEXT(s.rows[r + 1].label, kb ? cards[tab][r].keys : cards[tab][r].pad);
                CHECK_TEXT(s.rows[r + 1].value, cards[tab][r].value);
            }
            CHECK(s.row_selected >= s.row_count, "a card row is selected");
            CHECK_TEXT(s.panel_footer, kb ? "F3 or Ctrl+Backspace puts everything back " MID " I closes this"
                                          : "LB + RB + X puts everything back " MID " L3 or B closes this");
            CHECK(g_a.parts & PANEL, "the card is on the panel");
            CHECK(g_a.parts & BAR, "the bar stays with the card");
            CHECK_EQ(static_cast<int>(s.prompt_count), static_cast<int>(g_b.state.prompt_count));
            for (int i = 0; i < FH2_HUD_MAX_PROMPTS; ++i)
                CHECK(prompts_equal(s.prompts[i], g_b.state.prompts[i]), "the card changed prompt %d", i);
        }
}

void test_chips() {
    Case c("Chips: Follow, the speed dots, the focal length, the world");
    fresh();
    UiInput in = shot(2, 0, 4.0);
    in.follow  = false;
    in.speed   = SPEED_SLOW;
    in.mm      = 200;
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.chips[0].text, "FREE");
    CHECK_EQ(g_a.state.chips[1].dots_filled, 1);
    CHECK_TEXT(g_a.state.chips[2].text, "200 MM");
    in.speed = SPEED_FAST;
    in.mm    = 14;
    const char* world[5] = {"WORLD FROZEN", "SLOW MOTION", "SLOW MOTION", "SLOW MOTION", "WORLD RUNNING"};
    for (int w = 0; w < 5; ++w) {
        in.world_speed = w;
        ui_build(in, g_a);
        CHECK_TEXT(g_a.state.chips[3].text, world[w]);
        CHECK_EQ(g_a.state.chips[1].dots_filled, 3);
        CHECK_TEXT(g_a.state.chips[2].text, "14 MM");
    }
}

// ---- messages (SPEC 11.3, 11.4; SCREENS-RC1 section 3) ----------------------------------------------------------

void test_tour() {
    Case c("The tour: five steps, their tabs, Tips Off, events, reset");
    struct Step {
        const char* before;
        uint32_t glyph;
        const char* key;
        const char* after;
        int tab;
    };
    const Step steps[5] = {{"1 of 4 " MID " Press", FH2_GLYPH_DPAD_RIGHT, "Right", "to try another recipe", TAB_RECIPES},
                           {"2 of 4 " MID " Push", FH2_GLYPH_LS, "W", "to move round your car", TAB_RECIPES},
                           {"3 of 4 " MID " Press", FH2_GLYPH_DPAD_DOWN, "Down", "for moving shots", TAB_RECIPES},
                           {"4 of 4 " MID " Press", FH2_GLYPH_A, "Space", "to keep this one as your shot", TAB_RECIPES},
                           {"That's your shot. Press", FH2_GLYPH_Y, "Enter", "to play it", TAB_SHOT}};
    for (int t = 0; t < 5; ++t) {
        fresh();
        progress().tour = t;
        UiInput in      = steps[t].tab == TAB_SHOT ? shot(3, 2, 8.0) : base();
        ui_build(in, g_a);
        check_state(g_a.state);
        expect_tip(g_a.state, steps[t].before, steps[t].glyph, steps[t].key, steps[t].after);
        CHECK(g_a.parts & TIP, "the tip card is shown");
        in.tab = steps[t].tab == TAB_SHOT ? TAB_RECIPES : TAB_SHOT; // the other tab: no step
        ui_build(in, g_a);
        CHECK_TEXT(g_a.state.tip_before, "");
        CHECK_EQ(g_a.parts & TIP, 0u);
        in.tab = steps[t].tab;
        live_tips().store(0);
        ui_build(in, g_a);
        CHECK_TEXT(g_a.state.tip_before, "");
        live_tips().store(1);
    }
    fresh();
    progress().tour = 0;
    tour_event(TOUR_RECIPE_CHANGED);
    CHECK_EQ(progress().tour, 0);
    tour_event(TOUR_RECIPE_CHANGED);
    CHECK_EQ(progress().tour, 1);
    tour_event(TOUR_STICKS);
    CHECK_EQ(progress().tour, 2);
    tour_event(TOUR_MOVES);
    CHECK_EQ(progress().tour, 3);
    tour_event(TOUR_KEPT);
    CHECK_EQ(progress().tour, 4);
    tour_event(TOUR_MOVES); // an earlier step's event changes nothing
    CHECK_EQ(progress().tour, 4);
    tour_event(TOUR_PLAYED);
    CHECK_EQ(progress().tour, 5);
    tour_reset();
    CHECK_EQ(progress().tour, 0);
    tour_event(TOUR_KEPT); // finishes its own step and every one before it
    CHECK_EQ(progress().tour, 4);
    // A kept still is one key: SHOT's tour card waits for a second (line 2 says to add one), and doesn't offer Y.
    {
        fresh();
        progress().tour = 0;
        tour_event(TOUR_KEPT);
        CHECK_EQ(progress().tour, 4);
        UiInput one = shot(1, 0, 0.0);
        ui_build(one, g_a);
        CHECK(std::strcmp(g_a.state.tip_before ? g_a.state.tip_before : "", "That's your shot. Press") != 0,
              "the tour offers Y on a one-key shot");
        CHECK_TEXT(g_a.state.line2, "Add one more key to play");
        UiInput two = shot(2, 1, 4.0);
        ui_build(two, g_a);
        expect_tip(g_a.state, steps[4].before, steps[4].glyph, steps[4].key, steps[4].after);
    }
    // Done: nothing on either tab.
    progress().tour = 5;
    UiInput in      = base();
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.tip_before, "");
}

struct TipCase {
    TipId id;
    int a, b;
    const char* before;
    uint32_t glyph;
    const char* key;
    const char* after;
};

void tip_input(TipId id, UiInput& in) {
    switch (id) {
    case TIP_ONE_MORE_KEY: in = shot(1, 0, 0.0); break;
    case TIP_STICKS:
        in            = shot(3, 1, 8.0);
        in.shot_moved = true;
        break;
    case TIP_FAR:
        in          = shot(3, 1, 8.0);
        in.far_warn = true;
        in.far_m    = 800;
        break;
    case TIP_SHOW_BAR: in.bar_hidden = true; break;
    case TIP_APERTURE_HINT: // SPEC 26: on LENS with the aperture just turned on
        in.tab      = TAB_LENS;
        in.aperture = 2.8;
        break;
    default: break;
    }
}

void test_every_tip() {
    Case c("Every message in the mode: texts, buttons, the card shown");
    const TipCase tips[] = {
        {TIP_REFUSE, REFUSE_EVENT, 0, "Director Mode works in free roam.", 0, "", "Finish or leave the event first."},
        {TIP_WORLD_CHANGED, 0, 0, "Director Mode closed: the world", 0, "", "changed. Your work is kept."},
        {TIP_KEY_LIMIT, 0, 0, "A shot holds up to 16 keys", 0, "", ""},
        {TIP_LENGTH_LIMIT, 0, 0, "A shot is 2:00 at most", 0, "", ""},
        {TIP_PLAY_REFUSED, 1, 0, "Add one more key to play", 0, "", ""},
        {TIP_PLAY_REFUSED, 0, 0, "Add 2 keys on SHOT to play", 0, "", ""},
        {TIP_NOTHING_TO_UNDO, 0, 0, "Nothing to undo", 0, "", ""},
        {TIP_NOTHING_TO_REDO, 0, 0, "Nothing to redo", 0, "", ""},
        {TIP_REDONE, UNDO_KEY_DELETED, 16, "Redone: key 16 deleted", 0, "", ""},
        {TIP_REDONE, UNDO_LEAVE, 0, "Redone: when you leave", 0, "", ""},
        {TIP_REDONE, UNDO_SPEED, 0, "Redone: game speed", 0, "", ""},
        {TIP_SAVED, 2, 0, "Saved to slot 2", 0, "", ""},
        {TIP_SLOT_REPLACED, 3, 0, "Slot 3 replaced. Press", FH2_GLYPH_X, "Ctrl+Z", "to undo"},
        {TIP_SLOT_DELETED, 10, 0, "Slot 10 emptied. Press", FH2_GLYPH_X, "Ctrl+Z", "to undo"},
        {TIP_SAVE_REFUSED, 1, 0, "Add one more key to save", 0, "", ""},
        {TIP_SAVE_REFUSED, 0, 0, "Add 2 keys on SHOT to save", 0, "", ""},
        {TIP_SLOT_USED, 20, 0, "Slot 20 is used. Hold", FH2_GLYPH_A, "Space", "to replace it"},
        {TIP_SLOT_EMPTY, 4, 0, "Slot 4 is empty: nothing to play", 0, "", ""},
        {TIP_ACTION_HINT, 0, 0, "Hold", FH2_GLYPH_Y, "Ctrl+Enter", "for Action: a clean take"},
        {TIP_UNDONE, UNDO_SLOT_SAVED, 2, "Undone: slot 2 saved", 0, "", ""},
        {TIP_UNDONE, UNDO_SLOT_REPLACED, 20, "Undone: slot 20 replaced", 0, "", ""},
        {TIP_REDONE, UNDO_SLOT_DELETED, 7, "Redone: slot 7 emptied", 0, "", ""},
        {TIP_NEEDS_REST, 0, 0, "Stop the car to change game speed", 0, "", ""},
        {TIP_ROW_OFF, ROW_TRAFFIC, 0, "Traffic is off; the log says why", 0, "", ""},
        {TIP_ROW_OFF, ROW_TIME, 0, "Time is off; the log says why", 0, "", ""},
        {TIP_ROW_OFF, ROW_WEATHER, 0, "Weather is off; the log says why", 0, "", ""},
        {TIP_ROW_OFF, ROW_CLOCK, 0, "Clock is off; the log says why", 0, "", ""},
        {TIP_ROW_OFF, ROW_SPEED, 0, "Game speed is off; the log says why", 0, "", ""},
        {TIP_NO_BAR, 0, 0, "Director Mode closed: no room", 0, "", "for its bar. Your work is kept."},
        {TIP_KEPT, 3, 0, "Kept: Shot 1 " MID " 3 keys", 0, "", ""},
        {TIP_KEPT, 1, 0, "Kept: Shot 1 " MID " 1 key", 0, "", ""},
        {TIP_KEPT, 16, 0, "Kept: Shot 1 " MID " 16 keys", 0, "", ""},
        {TIP_UNDONE, UNDO_KEY_ADDED, 3, "Undone: key 3 added", 0, "", ""},
        {TIP_UNDONE, UNDO_KEY_REPLACED, 2, "Undone: key 2 replaced", 0, "", ""},
        {TIP_UNDONE, UNDO_KEY_DELETED, 16, "Undone: key 16 deleted", 0, "", ""},
        {TIP_UNDONE, UNDO_RECIPE_KEPT, 0, "Undone: recipe kept", 0, "", ""},
        {TIP_UNDONE, UNDO_LENGTH, 0, "Undone: shot length", 0, "", ""},
        {TIP_UNDONE, UNDO_LOOK, 0, "Undone: look", 0, "", ""},
        {TIP_UNDONE, UNDO_TRAFFIC, 0, "Undone: traffic", 0, "", ""},
        {TIP_UNDONE, UNDO_TIME, 0, "Undone: time", 0, "", ""},
        {TIP_UNDONE, UNDO_WEATHER, 0, "Undone: weather", 0, "", ""},
        {TIP_UNDONE, UNDO_CLOCK, 0, "Undone: clock", 0, "", ""},
        {TIP_UNDONE, UNDO_SPEED, 0, "Undone: game speed", 0, "", ""},
        {TIP_UNDONE, UNDO_LEAVE, 0, "Undone: when you leave", 0, "", ""},
        {TIP_REPLACED, 2, 0, "Key 2 replaced. Press", FH2_GLYPH_X, "Ctrl+Z", "to undo"},
        {TIP_REPLACED, 16, 0, "Key 16 replaced. Press", FH2_GLYPH_X, "Ctrl+Z", "to undo"},
        {TIP_DELETED, 2, 0, "Key 2 deleted. Press", FH2_GLYPH_X, "Ctrl+Z", "to undo"},
        {TIP_UNDONE, UNDO_KEY_TIME, 3, "Undone: key 3 time", 0, "", ""},
        {TIP_UNDONE, UNDO_KEY_MOTION, 16, "Undone: key 16 motion", 0, "", ""},
        {TIP_REDONE, UNDO_KEY_TIME, 16, "Redone: key 16 time", 0, "", ""},
        {TIP_REDONE, UNDO_KEY_MOTION, 2, "Redone: key 2 motion", 0, "", ""},
        {TIP_KEY_HERE, 0, 0, "A key is already here.", 0, "", "Play on a little, then try again."},
        {TIP_KEY_HERE, 20, 0, "Slot 20 isn't your shot.", 0, "", "Play your own shot to add keys."},
        {TIP_BACK_AT_CAR, 0, 0, "Back at your car", 0, "", ""},
        {TIP_BACK_TO_DRIVING, 0, 0, "Back to driving " MID " Your work is kept", 0, "", ""},
        {TIP_ONE_MORE_KEY, 0, 0, "Add one more key to play", 0, "", ""},
        {TIP_STICKS, 2, 0, "The sticks never change a key. Hold", FH2_GLYPH_A, "Space", "to replace key 2"},
        {TIP_STICKS, 16, 0, "The sticks never change a key. Hold", FH2_GLYPH_A, "Space", "to replace key 16"},
        {TIP_STILLS, 0, 0, "Stills don't move: press", FH2_GLYPH_VIEW, "I", "then take your screenshot"},
        {TIP_WEATHER, 0, 0, "Weather changes cut over;", 0, "", "they don't blend"},
        {TIP_SLOWMO, 0, 0, "Slow motion doesn't slow", 0, "", "the engine sound"},
        {TIP_FAR, 0, 0, "Detail drops out this far. Hold", FH2_GLYPH_R3, "Home", "to go back"},
        {TIP_HOLD_VIEW, 0, 0, "Hold", FH2_GLYPH_L3, "I", "to see every control"},
        {TIP_SHOW_BAR, 0, 0, "", FH2_GLYPH_VIEW, "I", "Show the bar"},
        {TIP_PUT_BACK_DONE, 0, 0, "Everything is back " MID " Your work is kept", 0, "", ""},
        {TIP_TOUR_RESET, 0, 0, "The tour starts the next time", 0, "", "you open Director Mode."},
        {TIP_TOUR_RESET, 1, 0, "The tour is ready, but Tips", 0, "", "is Off. Turn Tips on to see it."},
        {TIP_WATCH_STOP, 2, 0, "Stop the car to watch slot 2", 0, "", "It plays round your car"},
        {TIP_SLOT_FINISHED, 20, 0, "Slot 20 finished " MID " back to driving", 0, "", ""},
        // SPEC 26: the aperture's hint, and a press on a grey FOCUS or APERTURE row
        {TIP_APERTURE_HINT, 0, 0, "A long zoom or a low f-number", 0, "", "blurs the background most"},
        {TIP_FOCUS_OFF, 0, 0, "Focus and aperture are off;", 0, "", "the log says why"},
        {TIP_FOCUS_OFF, 1, 0, "The game didn't take the focus,", 0, "", "so it's off. The log says why."},
        // 0.3.0 TAKES: every refusal, the confirmations, the two tips, and their undo and redo cards
        {TIP_TAKE_REFUSED, TR_NO_DRIVE, 0, "No drive of 2 s or more yet.", 0, "", "Leave, drive, then come back."},
        {TIP_TAKE_REFUSED, TR_CINEMATIC, 0, "Another cinematic is playing.", 0, "", "Try again when it has ended."},
        {TIP_TAKE_REFUSED, TR_OTHER_MAP, 0, "This take is from the other map.", 0, "", "Go there to play it."},
        {TIP_TAKE_REFUSED, TR_TOO_FAR, 21, "This take starts 2.1 km away.", 0, "", "Drive nearer its start to play it."},
        {TIP_TAKE_REFUSED, TR_TOO_FAR, 5000, "This take starts 99.9 km away.", 0, "", "Drive nearer its start to play it."},
        {TIP_TAKE_REFUSED, TR_FILES, 0, "The game can't see the take's files.", 0, "", "The log says why."},
        {TIP_TAKE_REFUSED, TR_SHOT_PLAYING, 0, "A shot is playing.", 0, "", "Stop it, then play the take."},
        {TIP_TAKE_REFUSED, TR_FULL, 0, "All 8 takes are used. Hold", FH2_GLYPH_X, "Delete", "on one to delete it"},
        {TIP_TAKE_REFUSED, TR_FAILED, 0, "The take couldn't play.", 0, "", "The log says why."},
        {TIP_TAKE_KEPT, 1, 0, "Kept as take 1", 0, "", ""},
        {TIP_TAKE_KEPT, 8, 0, "Kept as take 8", 0, "", ""},
        {TIP_TAKE_DELETED, 8, 0, "Take 8 deleted. Press", FH2_GLYPH_X, "Ctrl+Z", "to undo"},
        {TIP_TAKE_ENDED, 0, 0, "Your car is where the take ended.", 0, "", ""},
        {TIP_JUST_DROVE, 0, 0, "You just drove: watch it on TAKES", 0, "", ""},
        {TIP_UNDONE, UNDO_TAKE_KEPT, 8, "Undone: take 8 kept", 0, "", ""},
        {TIP_UNDONE, UNDO_TAKE_DELETED, 8, "Undone: take 8 deleted", 0, "", ""},
        {TIP_REDONE, UNDO_TAKE_KEPT, 1, "Redone: take 1 kept", 0, "", ""},
        {TIP_REDONE, UNDO_TAKE_DELETED, 3, "Redone: take 3 deleted", 0, "", ""},
        // SPEC 25.1: with Tools: Basic there is no LENS
        {TIP_LENS_KEYS, 0, 0, "A key's time and motion are on LENS.", 0, "", "Set Tools to Advanced to see it."},
        // 0.3.4: SAVED's A on a used slot makes it the shot
        {TIP_SLOT_OPENED, 3, 0, "Slot 3 is your shot now. Press", FH2_GLYPH_X, "Ctrl+Z", "to undo"},
        {TIP_UNDONE, UNDO_SLOT_OPENED, 3, "Undone: slot 3 as your shot", 0, "", ""},
    };
    bool covered[TIP_COUNT] = {};
    for (const TipCase& t : tips) {
        for (int kb = 0; kb < 2; ++kb) {
            fresh();
            UiInput in  = base();
            in.keyboard = kb != 0;
            tip_input(t.id, in);
            tip_post(t.id, t.a, t.b);
            ui_build(in, g_a);
            check_state(g_a.state);
            expect_tip(g_a.state, t.before, t.glyph, t.key, t.after);
            CHECK(g_a.parts & TIP, "tip %d isn't shown", t.id);
            if (t.id == TIP_SHOW_BAR) CHECK_EQ(g_a.parts, TIP | INSTANT);
        }
        covered[t.id] = true;
    }
    for (int i = 0; i < TIP_COUNT; ++i) CHECK(covered[i], "TipId %d has no case", i);
    // A row with no lever, a Refusal that is logged only and a take's refusal that doesn't exist say nothing.
    fresh();
    tip_post(TIP_ROW_OFF, ROW_LEAVE);
    tip_post(TIP_REFUSE, REFUSE_PAUSED);
    tip_post(TIP_TAKE_REFUSED, TR_COUNT);
    UiInput in = base();
    ui_build(in, g_a);
    CHECK_TEXT(g_a.state.tip_before, "");
}

// Runs ui_frame every `step` ms from `from` for `ms`, with `in` (now_ms advanced). Returns the last now.
uint64_t run(UiInput& in, uint64_t from, uint64_t ms, uint64_t step = 100) {
    uint64_t t = from;
    for (; t <= from + ms; t += step) {
        in.now_ms = t;
        ui_frame(in);
    }
    return t - step;
}
// What the layer has now: the last state set and the parts last shown (kept by the stub across hud_clear).
const FH2HudState* last_set() { return uistub::last_state(); }
uint32_t last_show() { return uistub::shown_now(); }
int count_kind(int kind, uint32_t arg) {
    int n = 0;
    for (int i = 0; i < uistub::hud_calls(); ++i)
        if (uistub::hud_kind(i) == kind && uistub::hud_arg(i) == arg) ++n;
    return n;
}
const char* shown_tip() {
    const FH2HudState* s = last_set();
    if (!s || !(last_show() & TIP)) return "";
    return s->tip_before ? s->tip_before : "";
}

// 0.3.0: [S7] TAKES. The list on the panel and its window, lines 1 and 2, the footers and prompts on a drive, on a kept
// take and with no drive yet; the bar with the extra tab; a take playing and paused, its rail, playhead, prompts with
// and without Pause and Skip, the fade to the corner chip; the controls card.
UiInput takes_in(int count, int sel) {
    UiInput in   = base();
    in.tab       = TAB_TAKES;
    in.tab_count = 5;
    in.tabs[0] = TAB_RECIPES, in.tabs[1] = TAB_SHOT, in.tabs[2] = TAB_SCENE, in.tabs[3] = TAB_TAKES, in.tabs[4] = TAB_SAVED;
    in.take_count = count;
    in.take_sel   = sel;
    for (int k = 0; k < count; ++k) {
        TakeRow& r = in.take_rows[k];
        r.kind     = static_cast<uint8_t>(k == 0 ? TAKE_ROW_LAST : k == 1 ? TAKE_ROW_BEFORE : TAKE_ROW_KEPT);
        r.number   = static_cast<uint8_t>(k < 2 ? 0 : count - k); // newest first: TAKE 8 .. TAKE 1 with ten rows
        r.length   = k == 0 ? 20.4f : k == 1 ? 60.0f : 30.0f + k;
        if (k >= 2) std::snprintf(r.when, sizeof r.when, "%s", k % 2 ? "9 Nov" : "18:30");
    }
    in.take_can_pause = in.take_can_skip = true;
    return in;
}
void test_s7_takes() {
    Case c("S7 TAKES: the list and its window, the camera line, drives and kept takes, a take playing, its fade, the card");
    fresh();
    // The last drive selected, of two drives and two kept takes.
    UiInput in = takes_in(4, 0);
    ui_build(in, g_a);
    const FH2HudState& s = g_a.state;
    check_state(s);
    CHECK_TEXT(s.tabs[3], "TAKES");
    CHECK_TEXT(s.tabs[4], "SAVED");
    CHECK(s.tabs[5] == nullptr || !*s.tabs[5], "a sixth tab");
    CHECK_EQ(static_cast<int>(s.tab), 3);
    CHECK_TEXT(s.line1, "TAKES " MID " LAST DRIVE " MID " 0:20");
    CHECK_TEXT(s.line2, "Camera  < Chase >");
    CHECK_EQ(static_cast<int>(s.row_count), 4);
    CHECK_TEXT(s.rows[0].label, "LAST DRIVE");
    CHECK_TEXT(s.rows[0].value, "0:20");
    CHECK_TEXT(s.rows[1].label, "DRIVE BEFORE");
    CHECK_TEXT(s.rows[1].value, "1:00");
    CHECK_TEXT(s.rows[2].label, "TAKE 2");
    CHECK_TEXT(s.rows[2].value, "0:32 " MID " 18:30");
    CHECK_TEXT(s.rows[3].label, "TAKE 1");
    CHECK_TEXT(s.rows[3].value, "0:33 " MID " 9 Nov");
    for (int r = 0; r < 4; ++r) CHECK_EQ(s.rows[r].style, FH2_ROW_NORMAL);
    CHECK_EQ(static_cast<int>(s.row_selected), 0);
    CHECK_TEXT(s.panel_footer, "What you drove before opening Director Mode, a minute at most.");
    CHECK_EQ(g_a.parts, BAR | CHIPS | PANEL);
    CHECK_EQ(static_cast<int>(s.strip), 0);
    expect_prompts(s, {{FH2_GLYPH_A, "Space", "Keep it", 0},
                       {FH2_GLYPH_Y, "Enter", "Play", 0},
                       {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Choose", 0},
                       {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Camera", 0},
                       {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    // The drive before, and each camera's name on line 2.
    in.take_sel = 1;
    const char* const cams[TSTYLE_COUNT] = {"Camera  < Chase >",      "Camera  < Low chase >", "Camera  < Helicopter >",
                                            "Camera  < Orbit >",      "Camera  < Your shot >", "Camera  < Free >"};
    for (int k = 0; k < TSTYLE_COUNT; ++k) {
        in.take_style = k;
        ui_build(in, g_a);
        check_state(g_a.state);
        CHECK_TEXT(g_a.state.line2, cams[k]);
    }
    in.take_style = TSTYLE_CHASE;
    CHECK_TEXT(g_a.state.line1, "TAKES " MID " DRIVE BEFORE " MID " 1:00");
    CHECK_TEXT(g_a.state.panel_footer, "The drive before that one. A keeps either as a take.");
    // A kept take: X held deletes it (the ring on its prompt), and the footer says when it was kept.
    in.take_sel = 3;
    in.hold_btn = BTN_X;
    in.hold     = 0.5f;
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.line1, "TAKES " MID " TAKE 1 " MID " 0:33");
    CHECK_TEXT(g_a.state.panel_footer, "Kept 9 Nov. It stays here until you delete it.");
    CHECK_EQ(static_cast<int>(g_a.state.row_selected), 3);
    expect_prompts(g_a.state, {{FH2_GLYPH_X, "Delete", "Delete take 1", 1},
                               {FH2_GLYPH_Y, "Enter", "Play", 0},
                               {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Choose", 0},
                               {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Camera", 0},
                               {FH2_GLYPH_B, "Backspace", "Leave", 0}});
    CHECK_NEAR(g_a.hold, 0.5, 1e-6);
    in.hold_btn = BTN_A; // only X's hold fills that ring
    ui_build(in, g_a);
    CHECK_NEAR(g_a.hold, 0.0, 1e-6);
    in.hold_btn = -1;
    // Ten rows (two drives, eight takes): the panel shows 8, the window round the selected one.
    in = takes_in(10, 0);
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_EQ(static_cast<int>(g_a.state.row_count), 8);
    CHECK_TEXT(g_a.state.rows[0].label, "LAST DRIVE");
    CHECK_TEXT(g_a.state.rows[7].label, "TAKE 3");
    CHECK_EQ(static_cast<int>(g_a.state.row_selected), 0);
    in.take_sel = 6; // TAKE 4: the window has moved on by two
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.rows[0].label, "TAKE 8");
    CHECK_TEXT(g_a.state.rows[7].label, "TAKE 1");
    CHECK_EQ(static_cast<int>(g_a.state.row_selected), 4);
    CHECK_TEXT(g_a.state.rows[4].label, "TAKE 4");
    CHECK_TEXT(g_a.state.line1, "TAKES " MID " TAKE 4 " MID " 0:36");
    in.take_sel = 9; // the last row: the window ends at it
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.rows[7].label, "TAKE 1");
    CHECK_EQ(static_cast<int>(g_a.state.row_selected), 7);
    // No drive yet: one grey row, nothing selected, line 2 says what to do.
    in = takes_in(0, 0);
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.line1, "TAKES " MID " NO DRIVE YET");
    CHECK_TEXT(g_a.state.line2, "Drive, stop, then open Director Mode: your drive is here");
    CHECK_EQ(static_cast<int>(g_a.state.row_count), 1);
    CHECK_TEXT(g_a.state.rows[0].label, "NO DRIVE YET");
    CHECK_EQ(g_a.state.rows[0].style, FH2_ROW_DIM);
    CHECK(g_a.state.row_selected >= g_a.state.row_count, "the grey row is selected");
    CHECK_TEXT(g_a.state.panel_footer, "The last minute you drive is recorded by itself.");
    expect_prompts(g_a.state, {{FH2_GLYPH_B, "Backspace", "Leave", 0}});
    CHECK_EQ(g_a.parts, BAR | CHIPS | PANEL);
    // The bar with six tabs (Tools: Advanced): RECIPES, SHOT, LENS, SCENE, TAKES, SAVED.
    in           = takes_in(2, 0);
    in.tab_count = 6;
    in.tabs[0] = TAB_RECIPES, in.tabs[1] = TAB_SHOT, in.tabs[2] = TAB_LENS, in.tabs[3] = TAB_SCENE, in.tabs[4] = TAB_TAKES,
    in.tabs[5] = TAB_SAVED;
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.tabs[2], "LENS");
    CHECK_TEXT(g_a.state.tabs[4], "TAKES");
    CHECK_TEXT(g_a.state.tabs[5], "SAVED");
    CHECK_EQ(static_cast<int>(g_a.state.tab), 4);
    // Far from the car the alert has the middle and the list stays, as on SAVED.
    in.far_warn = true;
    in.far_m    = 800;
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.line1, "FAR FROM YOUR CAR");
    CHECK_EQ(static_cast<int>(g_a.state.row_count), 2);

    // A take playing: SHOT's playing screen with the take's own strip and prompts, and no panel.
    in            = takes_in(4, 1);
    in.take_play  = TAKE_PLAYING;
    in.take_now   = in.take_rows[1];
    in.take_t     = 7.2;
    in.take_style = TSTYLE_HELICOPTER;
    in.input_ms   = in.now_ms;
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.line1, "PLAYING");
    CHECK_TEXT(g_a.state.line1_after, "0:07 / 1:00");
    CHECK_EQ(g_a.state.line1_after_style, FH2_HUD_TEXT_DIM);
    CHECK_TEXT(g_a.state.line2, "Camera  < Helicopter >");
    CHECK_EQ(static_cast<int>(g_a.state.strip), static_cast<int>(FH2_HUD_STRIP_RAIL));
    CHECK_TEXT(g_a.state.strip_left, "0:00");
    CHECK_TEXT(g_a.state.strip_right, "1:00");
    CHECK_TEXT(g_a.state.strip_after, "Drive before " MID " 1:00");
    CHECK_EQ(static_cast<int>(g_a.state.mark_count), 0);
    CHECK(g_a.state.playhead == 1 && g_a.playhead, "no playhead on the rail");
    CHECK_NEAR(g_a.playhead_at, 7.2 / 60.0, 1e-6);
    CHECK_EQ(g_a.parts, BAR | CHIPS);
    CHECK_TEXT(g_a.state.corner.text, "");
    expect_prompts(g_a.state, {{FH2_GLYPH_A, "Space", "Pause", 0},
                               {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Skip 5 s", 0},
                               {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Camera", 0},
                               {FH2_GLYPH_Y, "Enter", "Stop", 0},
                               {FH2_GLYPH_B, "Backspace", "Stop", 0}});
    // 0.3.9, a far take's car being brought to its start: LOADING at 0:00, and only the camera and Stop are offered.
    in.take_play = TAKE_LOADING;
    in.take_t    = 0;
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.line1, "LOADING");
    CHECK_TEXT(g_a.state.line1_after, "0:00 / 1:00");
    CHECK_EQ(g_a.parts, BAR | CHIPS);
    expect_prompts(g_a.state, {{FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Camera", 0},
                               {FH2_GLYPH_Y, "Enter", "Stop", 0},
                               {FH2_GLYPH_B, "Backspace", "Stop", 0}});
    // Paused: A carries on. A kept take's name on the strip.
    in.take_play = TAKE_PAUSED;
    in.take_now  = in.take_rows[2];
    in.take_t    = 99; // past its end: the last second
    ui_build(in, g_a);
    check_state(g_a.state);
    CHECK_TEXT(g_a.state.line1, "PAUSED");
    CHECK_TEXT(g_a.state.line1_after, "0:32 / 0:32");
    CHECK_TEXT(g_a.state.strip_after, "Take 2 " MID " 0:32");
    CHECK_NEAR(g_a.playhead_at, 1.0, 1e-6);
    CHECK_TEXT(g_a.state.prompts[4].label, "Carry on");
    // TakePause=0 and TakeSkip=Off: their prompts go, the others stay in order.
    in.take_play      = TAKE_PLAYING;
    in.take_can_pause = false;
    ui_build(in, g_a);
    check_state(g_a.state);
    expect_prompts(g_a.state, {{FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Skip 5 s", 0},
                               {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Camera", 0},
                               {FH2_GLYPH_Y, "Enter", "Stop", 0},
                               {FH2_GLYPH_B, "Backspace", "Stop", 0}});
    in.take_can_skip = false;
    ui_build(in, g_a);
    expect_prompts(g_a.state, {{FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Camera", 0},
                               {FH2_GLYPH_Y, "Enter", "Stop", 0},
                               {FH2_GLYPH_B, "Backspace", "Stop", 0}});
    in.take_can_pause = true;
    in.take_can_skip  = false;
    ui_build(in, g_a);
    expect_prompts(g_a.state, {{FH2_GLYPH_A, "Space", "Pause", 0},
                               {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Camera", 0},
                               {FH2_GLYPH_Y, "Enter", "Stop", 0},
                               {FH2_GLYPH_B, "Backspace", "Stop", 0}});

    // The fade: as SHOT's playback, the bar goes after 1 s without input and the corner chip carries the time; a
    // paused take never fades; input brings the bar back.
    fresh();
    in           = takes_in(4, 0);
    uint64_t t   = run(in, 1000, 300);
    CHECK_EQ(last_show(), BAR | CHIPS | PANEL);
    in.take_play = TAKE_PLAYING;
    in.take_now  = in.take_rows[0];
    in.take_t    = 7.0;
    in.input_ms  = t + 100; // Y's press
    t            = run(in, t + 100, 800);
    CHECK_EQ(last_show(), BAR | CHIPS); // the list has gone, the bar is still up
    t = run(in, t + 100, 400);
    CHECK_EQ(last_show(), CHIPS);
    const FH2HudState* ls = last_set();
    CHECK_TEXT(ls ? ls->corner.text : "", "PLAYING 0:07 / 0:20");
    in.take_play = TAKE_PAUSED;
    t            = run(in, t + 100, 3000);
    CHECK_EQ(last_show(), BAR | CHIPS);
    ls = last_set();
    CHECK_TEXT(ls ? ls->corner.text : "x", "");
    in.take_play = TAKE_PLAYING;
    t            = run(in, t + 100, 1200);
    CHECK_EQ(last_show(), CHIPS);
    in.input_ms = t + 100; // a stick, for the Free camera
    t           = run(in, t + 100, 0);
    CHECK_EQ(last_show(), BAR | CHIPS);
    // While it has faded no message shows; the end's tip shows once the list is back.
    t = run(in, t + 100, 1300);
    CHECK_EQ(last_show(), CHIPS);
    tip_post(TIP_TAKE_ENDED);
    t = run(in, t + 100, 200);
    CHECK_EQ(last_show(), CHIPS);
    in.take_play = TAKE_IDLE;
    t            = run(in, t + 100, 300);
    CHECK_EQ(last_show(), BAR | CHIPS | PANEL | TIP);
    CHECK_TEXT(shown_tip(), "Your car is where the take ended.");
    CHECK(progress().tips_seen_hi & (1u << (TIP_TAKE_ENDED - 32)), "TIP_TAKE_ENDED isn't recorded as seen");
    // ... once ever; a refusal always, with the ERROR sound; the milestone again whenever it's posted (takes.cpp
    // posts it once a launch), but not with Tips off.
    t = run(in, t + 100, 6200);
    CHECK_TEXT(shown_tip(), "");
    tip_post(TIP_TAKE_ENDED);
    t = run(in, t + 100, 300);
    CHECK_TEXT(shown_tip(), "");
    uistub::hud_clear();
    tip_post(TIP_TAKE_REFUSED, TR_TOO_FAR, 34);
    t = run(in, t + 100, 2800);
    CHECK_TEXT(shown_tip(), "This take starts 3.4 km away.");
    CHECK_EQ(count_kind(K_SOUND, FH2_SOUND_ERROR), 1);
    t = run(in, t + 100, 300);
    CHECK_TEXT(shown_tip(), "");
    tip_post(TIP_TAKE_KEPT, 3);
    t = run(in, t + 100, 1800);
    CHECK_TEXT(shown_tip(), "Kept as take 3");
    t = run(in, t + 100, 400);
    CHECK_TEXT(shown_tip(), "");
    for (int again = 0; again < 2; ++again) {
        tip_post(TIP_JUST_DROVE);
        t = run(in, t + 100, 300);
        CHECK_TEXT(shown_tip(), "You just drove: watch it on TAKES");
        t = run(in, t + 100, 6000);
        CHECK_TEXT(shown_tip(), "");
    }
    live_tips().store(0);
    tip_post(TIP_JUST_DROVE);
    t = run(in, t + 100, 300);
    CHECK_TEXT(shown_tip(), "");
    live_tips().store(1);

    // The controls card, pad and keys; the bar's prompts stay.
    struct Row {
        const char* pad;
        const char* keys;
        const char* value;
    };
    const Row card[7] = {{"D-PAD UP / DOWN", "UP / DOWN", "Choose " MID " playing: camera"},
                         {"D-PAD LEFT / RIGHT", "LEFT / RIGHT", "Camera " MID " playing: skip 5 s"},
                         {"A", "SPACE", "Keep " MID " playing: pause"},
                         {"X", "CTRL+Z", "Undo " MID " hold: delete take"},
                         {"Y", "ENTER", "Play " MID " playing: stop"},
                         {"STICKS " MID " LT / RT", "W A S D " MID " MOUSE " MID " Q / E", "Fly the camera"},
                         {"LB / RB", "SHIFT+TAB / TAB", "Tab"}};
    for (int kb = 0; kb < 2; ++kb)
        for (int playing = 0; playing < 2; ++playing) {
            fresh();
            in           = takes_in(4, 2);
            in.keyboard  = kb != 0;
            in.take_play = playing ? TAKE_PLAYING : TAKE_IDLE;
            in.take_now  = in.take_rows[2];
            in.input_ms  = in.now_ms;
            ui_build(in, g_b);
            in.card = true;
            ui_build(in, g_a);
            check_state(g_a.state);
            CHECK_EQ(static_cast<int>(g_a.state.row_count), 8);
            CHECK_TEXT(g_a.state.rows[0].label, "TAKES " MID " CONTROLS");
            CHECK_EQ(g_a.state.rows[0].style, FH2_ROW_HEADING);
            for (int r = 0; r < 7; ++r) {
                CHECK_TEXT(g_a.state.rows[r + 1].label, kb ? card[r].keys : card[r].pad);
                CHECK_TEXT(g_a.state.rows[r + 1].value, card[r].value);
            }
            CHECK(g_a.state.row_selected >= g_a.state.row_count, "a card row is selected");
            CHECK_EQ(g_a.parts, BAR | CHIPS | PANEL);
            for (int i = 0; i < FH2_HUD_MAX_PROMPTS; ++i)
                CHECK(prompts_equal(g_a.state.prompts[i], g_b.state.prompts[i]), "the card changed prompt %d", i);
        }
}

void test_tip_timing() {
    Case c("Tips: their times, once each, done, Tips Off, the ERROR sound");
    fresh();
    UiInput in = base();
    run(in, 1000, 300);
    tip_post(TIP_KEPT, 3);
    uint64_t t = run(in, 1400, 1800);
    CHECK_TEXT(shown_tip(), "Kept: Shot 1 " MID " 3 keys");
    t = run(in, t + 100, 400);
    CHECK_TEXT(shown_tip(), "");
    CHECK_EQ(last_show() & TIP, 0u);
    // A refusal: 3 s and the ERROR sound.
    uistub::hud_clear();
    tip_post(TIP_NOTHING_TO_UNDO);
    t = run(in, t + 100, 2800);
    CHECK_TEXT(shown_tip(), "Nothing to undo");
    CHECK_EQ(count_kind(K_SOUND, FH2_SOUND_ERROR), 1);
    t = run(in, t + 100, 300);
    CHECK_TEXT(shown_tip(), "");
    // A contextual tip: 6 s, seen once, then never again.
    tip_post(TIP_WEATHER);
    t = run(in, t + 100, 5800);
    CHECK_TEXT(shown_tip(), "Weather changes cut over;");
    CHECK(progress().tips_seen & (1u << TIP_WEATHER), "TIP_WEATHER isn't recorded as seen");
    t = run(in, t + 100, 300);
    CHECK_TEXT(shown_tip(), "");
    tip_post(TIP_WEATHER);
    t = run(in, t + 100, 300);
    CHECK_TEXT(shown_tip(), "");
    // Until done: the far tip goes the frame the camera comes back.
    in.tab        = TAB_SHOT;
    in.shot_count = 0;
    in.far_warn   = true;
    in.far_m      = 700;
    tip_post(TIP_FAR);
    t = run(in, t + 100, 500);
    CHECK_TEXT(shown_tip(), "Detail drops out this far. Hold");
    in.far_warn = false;
    t      = run(in, t + 100, 100);
    CHECK_TEXT(shown_tip(), "");
    // Tips Off: no contextual tip, but "Add one more key" still sounds the ERROR.
    live_tips().store(0);
    uistub::hud_clear();
    in = shot(1, 0, 0.0);
    tip_post(TIP_ONE_MORE_KEY);
    tip_post(TIP_SLOWMO);
    t = run(in, t + 100, 300);
    CHECK_TEXT(shown_tip(), "");
    CHECK_EQ(count_kind(K_SOUND, FH2_SOUND_ERROR), 1);
    live_tips().store(1);
    // Seen already: the same.
    progress().tips_seen |= 1u << TIP_ONE_MORE_KEY;
    uistub::hud_clear();
    tip_post(TIP_ONE_MORE_KEY);
    run(in, t + 100, 300);
    CHECK_TEXT(shown_tip(), "");
    CHECK_EQ(count_kind(K_SOUND, FH2_SOUND_ERROR), 1);
    // The third opening: "Hold (View) to see every control".
    fresh();
    progress().opens = 2;
    ui_mode_opened();
    in = base();
    run(in, 1000, 200);
    CHECK_TEXT(shown_tip(), "Hold");
    in.card = true; // done
    run(in, 1300, 100);
    CHECK_TEXT(shown_tip(), "");
}

void test_precedence() {
    Case c("Precedence: refusal, confirmation, tip, tour; the lower comes back");
    fresh();
    progress().tour = 0;
    UiInput in      = base();
    uint64_t t      = run(in, 1000, 200);
    CHECK_TEXT(shown_tip(), "1 of 4 " MID " Press");
    tip_post(TIP_STILLS);
    t = run(in, t + 100, 200);
    CHECK_TEXT(shown_tip(), "Stills don't move: press");
    tip_post(TIP_KEPT, 1);
    t = run(in, t + 100, 200);
    CHECK_TEXT(shown_tip(), "Kept: Shot 1 " MID " 1 key");
    tip_post(TIP_NOTHING_TO_UNDO);
    t = run(in, t + 100, 2900);
    CHECK_TEXT(shown_tip(), "Nothing to undo");
    // The refusal ends; the confirmation comes back with what it had left (about 1.7 s).
    t = run(in, t + 100, 1400);
    CHECK_TEXT(shown_tip(), "Kept: Shot 1 " MID " 1 key");
    t = run(in, t + 100, 500);
    CHECK_TEXT(shown_tip(), "Stills don't move: press");
    t = run(in, t + 100, 5500);
    CHECK_TEXT(shown_tip(), "1 of 4 " MID " Press");
    (void)t;
}

void test_refusals_closed() {
    Case c("Every refusal out of the mode: the tip card alone, 3 s, the ERROR sound");
    const char* befores[REFUSE_COUNT] = {nullptr,
                                         "Director Mode is off for this copy",
                                         "Director Mode is offline only.",
                                         nullptr,
                                         nullptr,
                                         "No Director Mode during a replay.",
                                         "No Director Mode while rewinding.",
                                         "No Director Mode while loading.",
                                         "Director Mode works in free roam.",
                                         "Director Mode works in free roam.",
                                         "No Director Mode during a cutscene.",
                                         "The game has your car just now.",
                                         "Director Mode isn't ready yet.",
                                         "Director Mode works on the main map",
                                         "Director Mode can't read the game.",
                                         nullptr,
                                         "Director Mode is still busy.",
                                         "Director Mode stopped after a fault."};
    const char* afters[REFUSE_COUNT] = {nullptr,
                                        "of the game. The log says why.",
                                        "Start without FH2MP's launcher.",
                                        nullptr,
                                        nullptr,
                                        "Close the replay first.",
                                        "Finish the rewind first.",
                                        "Wait until you're driving again.",
                                        "Leave the car meet and drive off first.",
                                        "Finish or leave the event first.",
                                        "Wait until you're back in control.",
                                        "Try again in a moment.",
                                        "Drive for a moment, then try again.",
                                        "and Storm Island only.",
                                        "Try again in a few seconds.",
                                        nullptr,
                                        "Try again in a moment.",
                                        "Your work is kept. See the log."};
    for (int r = 0; r < REFUSE_COUNT; ++r) {
        fresh();
        ui_mode_closed();
        uistub::hud_clear();
        tip_post(TIP_REFUSE, r);
        ui_closed_frame(5000);
        if (!befores[r]) {
            CHECK(uistub::hud_calls() == 0, "refusal %d is shown, but it's logged only", r);
            continue;
        }
        CHECK(uistub::hud_calls() >= 3 && uistub::hud_kind(0) == K_SET && uistub::hud_kind(1) == K_SHOW &&
                  uistub::hud_arg(1) == TIP && uistub::hud_kind(2) == K_SOUND && uistub::hud_arg(2) == FH2_SOUND_ERROR,
              "refusal %d: not set, show(TIP), ERROR", r);
        const FH2HudState* s = uistub::hud_state(0);
        if (s) {
            check_state(*s);
            CHECK_TEXT(s->tip_before, befores[r]);
            CHECK_TEXT(s->tip_after, afters[r]);
            CHECK(s->prompt_count == 0 && !s->tabs[0] && !s->line1 && !s->chips[0].text, "refusal %d: not the tip alone", r);
        }
        ui_closed_frame(7999);
        CHECK_EQ(last_show(), TIP);
        ui_closed_frame(8000);
        CHECK_EQ(last_show(), 0u);
    }
    // The gate's log line quotes the same card as one line (ui_refusal_text), and nothing for the logged-only ones.
    for (int r = 0; r < REFUSE_COUNT; ++r) {
        char got[160]    = "x";
        char want[160]   = "";
        const bool shown = ui_refusal_text(static_cast<Refusal>(r), got, sizeof got);
        if (befores[r] && afters[r]) std::snprintf(want, sizeof want, "%s %s", befores[r], afters[r]);
        else if (befores[r]) std::snprintf(want, sizeof want, "%s", befores[r]);
        CHECK(shown == (befores[r] != nullptr), "ui_refusal_text(%d) says %s", r, shown ? "shown" : "not shown");
        CHECK_TEXT(got, want);
    }
    // The world-changed close and "Back to driving" (no sound: it's a confirmation).
    fresh();
    ui_mode_closed();
    uistub::hud_clear();
    tip_post(TIP_WORLD_CHANGED);
    ui_closed_frame(100);
    CHECK_TEXT(shown_tip(), "Director Mode closed: the world");
    CHECK_TEXT(last_set() ? last_set()->tip_after : "", "changed. Your work is kept.");
    tip_post(TIP_BACK_TO_DRIVING); // a newer message replaces it
    uistub::hud_clear();
    ui_closed_frame(200);
    CHECK_TEXT(shown_tip(), "Back to driving " MID " Your work is kept");
    CHECK_EQ(count_kind(K_SOUND, FH2_SOUND_ERROR), 0);
    // The Mods page's confirmations go out of the mode too (they're posted in the pause menu), with no sound, and
    // the log quotes the card when it shows.
    fresh();
    ui_mode_closed();
    uistub::hud_clear();
    tip_post(TIP_PUT_BACK_DONE);
    ui_closed_frame(100);
    CHECK_TEXT(shown_tip(), "Everything is back " MID " Your work is kept");
    CHECK_EQ(count_kind(K_SOUND, FH2_SOUND_ERROR), 0);
    CHECK(uistub::log_has("The tip card says \"Everything is back"), "the shown page card isn't in the log");
    fresh();
    ui_mode_closed();
    uistub::hud_clear();
    tip_post(TIP_TOUR_RESET, 1);
    ui_closed_frame(100);
    CHECK_TEXT(shown_tip(), "The tour is ready, but Tips");
    CHECK_TEXT(last_set() ? last_set()->tip_after : "", "is Off. Turn Tips on to see it.");
    // Contextual tips and the other confirmations have nowhere to go out of the mode.
    fresh();
    ui_mode_closed();
    uistub::hud_clear();
    tip_post(TIP_WEATHER);
    tip_post(TIP_KEPT, 2);
    ui_closed_frame(100);
    CHECK_EQ(uistub::hud_calls(), 0);
}

void test_out_waits() {
    Case c("Out of the mode: a message waits up to 3 s for the layer (NO_BAR longer), then is dropped");
    fresh();
    ui_mode_closed();
    uistub::hud_clear();
    uistub::set_hud_bits(FH2_HUD_AVAILABLE);
    tip_post(TIP_REFUSE, REFUSE_CAR_MEET);
    for (uint64_t t = 1000; t <= 3900; t += 100) ui_closed_frame(t);
    CHECK_EQ(uistub::hud_calls(), 0);
    uistub::set_hud_bits(FH2_HUD_AVAILABLE | FH2_HUD_ON_SCREEN);
    ui_closed_frame(4000);
    CHECK_TEXT(shown_tip(), "Director Mode works in free roam.");
    // Not back in time: dropped, and the log has it.
    fresh();
    ui_mode_closed();
    uistub::hud_clear();
    uistub::set_hud_bits(FH2_HUD_AVAILABLE);
    tip_post(TIP_REFUSE, REFUSE_REPLAY);
    for (uint64_t t = 1000; t <= 4200; t += 100) ui_closed_frame(t);
    uistub::set_hud_bits(FH2_HUD_AVAILABLE | FH2_HUD_ON_SCREEN);
    ui_closed_frame(4300);
    CHECK_EQ(uistub::hud_calls(), 0);
    CHECK(uistub::log_has("No Director Mode during a replay."), "the dropped message isn't in the log");
    // TIP_NO_BAR waits for the layer (the telemetry HUD may be up for a while).
    fresh();
    ui_mode_closed();
    uistub::hud_clear();
    uistub::set_hud_bits(FH2_HUD_AVAILABLE);
    tip_post(TIP_NO_BAR);
    for (uint64_t t = 1000; t <= 40000; t += 500) ui_closed_frame(t);
    CHECK_EQ(uistub::hud_calls(), 0);
    uistub::set_hud_bits(FH2_HUD_AVAILABLE | FH2_HUD_ON_SCREEN);
    ui_closed_frame(40100);
    CHECK_TEXT(shown_tip(), "Director Mode closed: no room");
    // TIP_WORLD_CHANGED too: after fast travel the HUD page comes back long after 3 s (the 0.1.2 dry run's arrival
    // took 13 s), and the card is what tells the player why Director Mode isn't there any more.
    fresh();
    ui_mode_closed();
    uistub::hud_clear();
    uistub::set_hud_bits(FH2_HUD_AVAILABLE);
    tip_post(TIP_WORLD_CHANGED);
    for (uint64_t t = 1000; t <= 20000; t += 500) ui_closed_frame(t);
    CHECK_EQ(uistub::hud_calls(), 0);
    uistub::set_hud_bits(FH2_HUD_AVAILABLE | FH2_HUD_ON_SCREEN);
    ui_closed_frame(20100);
    CHECK_TEXT(shown_tip(), "Director Mode closed: the world");
    // The Mods page's cards are posted with the pause menu up, and wait as long as the player stays in the menus
    // (10 minutes at most): here 9 minutes, then the HUD is back.
    fresh();
    ui_mode_closed();
    uistub::hud_clear();
    uistub::set_hud_bits(FH2_HUD_AVAILABLE);
    tip_post(TIP_PUT_BACK_DONE);
    for (uint64_t t = 1000; t <= 540000; t += 5000) ui_closed_frame(t);
    CHECK_EQ(uistub::hud_calls(), 0);
    uistub::set_hud_bits(FH2_HUD_AVAILABLE | FH2_HUD_ON_SCREEN);
    ui_closed_frame(540100);
    CHECK_TEXT(shown_tip(), "Everything is back " MID " Your work is kept");
    // ... and past 10 minutes it's dropped, with the log saying so.
    fresh();
    ui_mode_closed();
    uistub::hud_clear();
    uistub::set_hud_bits(FH2_HUD_AVAILABLE);
    tip_post(TIP_TOUR_RESET);
    for (uint64_t t = 1000; t <= 606000; t += 5000) ui_closed_frame(t);
    uistub::set_hud_bits(FH2_HUD_AVAILABLE | FH2_HUD_ON_SCREEN);
    ui_closed_frame(606100);
    CHECK_EQ(uistub::hud_calls(), 0);
    CHECK(uistub::log_has("The tour starts the next time you open Director Mode."), "the dropped card isn't in the log");
    // Another mod's layer took the screen (TAKEN stays until Director Mode shows its own again): a card would hide
    // that layer for good, so the message goes to the log, and a refusal sounds; nothing is shown or set.
    fresh();
    ui_mode_closed();
    uistub::hud_clear();
    uistub::set_hud_bits(FH2_HUD_AVAILABLE | FH2_HUD_ON_SCREEN | FH2_HUD_TAKEN);
    tip_post(TIP_REFUSE, REFUSE_EVENT);
    ui_closed_frame(1000);
    CHECK(uistub::hud_calls() == 1 && uistub::hud_kind(0) == K_SOUND && uistub::hud_arg(0) == FH2_SOUND_ERROR,
          "with another layer on screen: not the ERROR sound alone");
    CHECK(uistub::log_has("because another mod's HUD layer has the screen"), "the dropped message isn't in the log");
    uistub::hud_clear();
    tip_post(TIP_BACK_TO_DRIVING);
    ui_closed_frame(1100);
    CHECK_EQ(uistub::hud_calls(), 0);
    uistub::set_hud_bits(FH2_HUD_AVAILABLE | FH2_HUD_ON_SCREEN);
    // While the mode is only away (paused), the closed frame leaves the mode's screens alone.
    fresh();
    UiInput in = base();
    run(in, 1000, 100);
    uistub::hud_clear();
    ui_closed_frame(2000);
    CHECK_EQ(uistub::hud_calls(), 0);
}

void test_countdown() {
    Case c("Leaving: the bar goes, then 3-2-1 alone with its beeps");
    fresh();
    UiInput in = base();
    run(in, 1000, 100);
    uistub::hud_clear();
    in.leaving = true;
    in.now_ms  = 1200;
    ui_frame(in);
    CHECK(uistub::hud_calls() >= 1 && uistub::hud_kind(0) == K_SHOW && uistub::hud_arg(0) == 0,
          "the bar doesn't go first");
    const int sounds[3]    = {FH2_SOUND_TICK, FH2_SOUND_TICK, FH2_SOUND_TICK_END};
    for (int n = 3; n >= 1; --n) {
        uistub::hud_clear();
        in.leave_countdown = n;
        in.now_ms += 600;
        ui_frame(in);
        const FH2HudState* s = last_set();
        CHECK(s && s->countdown == static_cast<uint32_t>(n), "countdown %d isn't set", n);
        if (s) {
            check_state(*s);
            CHECK_TEXT(s->countdown_label, "BACK TO DRIVING");
            CHECK(s->prompt_count == 0 && !s->line1, "the bar's in the countdown state");
        }
        CHECK_EQ(last_show(), COUNTDOWN);
        CHECK_EQ(count_kind(K_SOUND, static_cast<uint32_t>(sounds[3 - n])), 1);
        if (n == 3) {
            // Coming in: set before show.
            CHECK(uistub::hud_kind(0) == K_SET && uistub::hud_kind(1) == K_SHOW, "the countdown isn't set first");
        }
    }
    uistub::hud_clear();
    in.now_ms += 100; // the same number again: nothing
    ui_frame(in);
    CHECK_EQ(uistub::hud_calls(), 0);
}

void test_clean_frame() {
    Case c("The clean frame: everything out at once; Show the bar three times, 1.5 s");
    fresh();
    UiInput in = shot(3, 1, 8.0);
    uint64_t t = run(in, 1000, 100);
    for (int round = 0; round < 4; ++round) {
        uistub::hud_clear();
        in.bar_hidden = true;
        // The session's View tap (main.cpp, SPEC 6.4): it posts the hint and counts it, the first three times.
        if (progress().clean_hints < 3) {
            tip_post(TIP_SHOW_BAR);
            progress().clean_hints += 1;
        }
        const int hints = progress().clean_hints;
        in.now_ms       = t += 100;
        ui_frame(in);
        CHECK(uistub::hud_calls() >= 1 && uistub::hud_kind(0) == K_SHOW &&
                  uistub::hud_arg(0) == (0u | INSTANT),
              "round %d: not show(INSTANT) first", round);
        if (round < 3) {
            CHECK_TEXT(shown_tip(), "");
            CHECK_TEXT(last_set() ? last_set()->tip_after : "", "Show the bar");
            CHECK_EQ(last_show(), TIP);
            t = run(in, t + 100, 1300);
            CHECK_EQ(last_show(), TIP);
            t = run(in, t + 100, 300);
            CHECK_EQ(last_show() & TIP, 0u);
        } else {
            CHECK_EQ(last_show(), 0u | INSTANT);
            CHECK_EQ(count_kind(K_SHOW, TIP), 0);
        }
        CHECK_EQ(progress().clean_hints, hints); // the screens never count it themselves
        CHECK_EQ(hints, round < 3 ? round + 1 : 3);
        // View again: the bar back, the state unchanged.
        uistub::hud_clear();
        in.bar_hidden = false;
        in.now_ms     = t += 100;
        ui_frame(in);
        CHECK_EQ(last_show(), BAR | CHIPS);
        CHECK_EQ(count_kind(K_SET, 0), 0);
    }
    // Tips Off: the hint isn't shown.
    fresh();
    live_tips().store(0);
    in = shot(3, 1, 8.0);
    t  = run(in, 1000, 100);
    in.bar_hidden = true;
    tip_post(TIP_SHOW_BAR);
    run(in, t + 100, 200);
    CHECK_EQ(count_kind(K_SHOW, TIP), 0);
    live_tips().store(1);
}

void test_fade() {
    Case c("Playing: the bar fades to the corner chip after 1 s; input brings it back");
    fresh();
    UiInput in = shot(3, 1, 8.0);
    uint64_t t = run(in, 1000, 300);
    uistub::hud_clear();
    in.play_state = PLAY_PLAYING;
    in.play_t     = 0;
    for (t += 100; t <= 2300; t += 100) {
        in.now_ms = t;
        in.play_t = (t - 1400) / 1000.0;
        ui_frame(in);
        if (t < 2400) CHECK(last_show() & BAR, "the bar faded at %llu ms", static_cast<unsigned long long>(t));
    }
    in.now_ms = t;
    in.play_t = (t - 1400) / 1000.0;
    ui_frame(in); // 1 s after the play began
    CHECK_EQ(last_show(), CHIPS);
    const FH2HudState* s = last_set();
    CHECK_TEXT(s ? s->corner.text : "", "PLAYING 0:01 / 0:08");
    // A press (here: pause) brings the bar back, the corner empty.
    in.play_state = PLAY_PAUSED;
    in.now_ms     = t + 100;
    ui_frame(in);
    CHECK_EQ(last_show(), BAR | CHIPS);
    s = last_set();
    CHECK_TEXT(s ? s->corner.text : "x", "");
    // Paused, it never fades.
    t = run(in, t + 200, 3000);
    CHECK_EQ(last_show(), BAR | CHIPS);
    // Playing again it fades, and UiInput.input_ms alone (a stick or a press that changes nothing while it plays)
    // brings the bar back, then it fades again 1 s after.
    in.play_state = PLAY_PLAYING;
    t             = run(in, t + 100, 1200);
    CHECK_EQ(last_show(), CHIPS);
    in.input_ms = t + 100;
    t           = run(in, t + 100, 0);
    CHECK_EQ(last_show(), BAR | CHIPS);
    t = run(in, t + 100, 800);
    CHECK_EQ(last_show(), BAR | CHIPS);
    run(in, t + 100, 300);
    CHECK_EQ(last_show(), CHIPS);
}

void test_change_detection() {
    Case c("Change detection: the same input sends nothing; any change sends one state");
    fresh();
    UiInput in = shot(3, 1, 8.0);
    in.now_ms  = 1000;
    ui_frame(in);
    CHECK_EQ(count_kind(K_SET, 0), 1);
    CHECK(uistub::hud_kind(0) == K_SET && uistub::hud_kind(1) == K_SHOW && uistub::hud_arg(1) == (BAR | CHIPS),
          "the first frame isn't set, then show");
    uistub::hud_clear();
    in.now_ms = 1100;
    ui_frame(in);
    CHECK_EQ(uistub::hud_calls(), 0);
    in.mm     = 50;
    in.now_ms = 1200;
    ui_frame(in);
    CHECK(uistub::hud_calls() == 1 && uistub::hud_kind(0) == K_SET, "one change, not one set");
    // The hold ring and the playhead are values: no state.
    uistub::hud_clear();
    in.hold_btn = BTN_A;
    in.hold     = 0.3f;
    in.now_ms   = 1300;
    ui_frame(in);
    CHECK(uistub::hud_calls() == 1 && uistub::hud_kind(0) == K_VALUE && uistub::hud_arg(0) == FH2_HUD_HOLD,
          "the ring isn't one set_hud_value");
    // ui_build: the same input twice is the same frame, and each field below changes it.
    struct Mut {
        const char* name;
        void (*f)(UiInput&);
    };
    const Mut muts[] = {
        {"tab", [](UiInput& i) { i.tab = TAB_SCENE; }},
        {"keyboard on the card", [](UiInput& i) { i.card = true, i.keyboard = true; }},
        {"bar hidden", [](UiInput& i) { i.bar_hidden = true; }},
        {"card", [](UiInput& i) { i.card = true; }},
        {"follow", [](UiInput& i) { i.follow = false; }},
        {"speed", [](UiInput& i) { i.speed = SPEED_FAST; }},
        {"mm", [](UiInput& i) { i.mm = 85; }},
        {"far", [](UiInput& i) { i.far_warn = true, i.far_m = 900; }},
        {"world speed", [](UiInput& i) { i.world_speed = 2; }},
        {"shot count", [](UiInput& i) { i.shot_count = 2; }},
        {"current key", [](UiInput& i) { i.shot_current = 0; }},
        {"moved", [](UiInput& i) { i.shot_moved = true; }},
        {"a key's time", [](UiInput& i) { i.key_t[1] = 3.0f; }},
        {"length", [](UiInput& i) { i.shot_length = 9.0; }},
        {"playing", [](UiInput& i) { i.play_state = PLAY_PLAYING; }},
        {"leaving", [](UiInput& i) { i.leaving = true, i.leave_countdown = 3; }},
        {"a key's motion", [](UiInput& i) { i.key_motion[2] = MOTION_CUT; }},                           // 0.2.4
        {"the aperture", [](UiInput& i) { i.aperture = 2.8; }},                                         // SPEC 26
    };
    {
        UiInput p = shot(3, 1, 8.0), q; // LENS's key rows: the selected row, and each of the key's own fields
        p.tab      = TAB_LENS;
        p.lens_row = LENS_KEY;
        ui_build(p, g_a);
        q          = p;
        q.lens_row = LENS_TIME;
        ui_build(q, g_b);
        CHECK(!states_equal(g_a.state, g_b.state), "LENS's row changed nothing");
        q              = p;
        q.shot_current = 2;
        ui_build(q, g_b);
        CHECK(!states_equal(g_a.state, g_b.state), "the current key changed nothing on LENS");
        q          = p;
        q.key_t[1] = 3.0f;
        ui_build(q, g_b);
        CHECK(!states_equal(g_a.state, g_b.state), "the current key's time changed nothing on LENS");
        q               = p;
        q.key_motion[1] = MOTION_EASE_OUT;
        ui_build(q, g_b);
        CHECK(!states_equal(g_a.state, g_b.state), "the current key's motion changed nothing on LENS");
    }
    UiInput b = shot(3, 1, 8.0);
    ui_build(b, g_a);
    ui_build(b, g_b);
    CHECK(states_equal(g_a.state, g_b.state) && g_a.parts == g_b.parts, "the same input built two frames");
    for (const Mut& m : muts) {
        UiInput x = b;
        m.f(x);
        ui_build(x, g_b);
        CHECK(!states_equal(g_a.state, g_b.state) || g_a.parts != g_b.parts, "changing %s changed nothing", m.name);
    }
    UiInput r = base(); // RECIPES' own fields
    ui_build(r, g_a);
    r.rec_index = 3;
    ui_build(r, g_b);
    CHECK(!states_equal(g_a.state, g_b.state), "the recipe's index changed nothing");
    r.rec_group = GROUP_MOVES;
    ui_build(r, g_a);
    CHECK(!states_equal(g_a.state, g_b.state), "the recipe's group changed nothing");
    UiInput sc = base(); // SCENE's
    sc.tab     = TAB_SCENE;
    ui_build(sc, g_a);
    const SceneValues values[] = {{1, 0, -1, 0, 0, 0, 0}, {0, 1, -1, 0, 0, 0, 0}, {-1, 0, 600, 0, 0, 0, 0},
                                  {-1, 0, -1, 2, 0, 0, 0}, {0, 0, -1, 0, 1, 0, 0}, {0, 0, -1, 0, 0, 2, 0},
                                  {0, 0, -1, 0, 0, 0, 1}};
    for (const SceneValues& v : values) {
        UiInput x = sc;
        x.scene   = v;
        ui_build(x, g_b);
        CHECK(!states_equal(g_a.state, g_b.state), "a SCENE value changed nothing");
    }
    UiInput x  = sc;
    x.scene_row = 3;
    ui_build(x, g_b);
    CHECK(!states_equal(g_a.state, g_b.state), "the selected row changed nothing");
}

void test_order() {
    Case c("Push order: parts in = set then show; parts out = show then set");
    fresh();
    UiInput in = shot(3, 1, 8.0);
    run(in, 1000, 100);
    uistub::hud_clear();
    in.tab    = TAB_SCENE; // PANEL comes in
    in.now_ms = 1200;
    ui_frame(in);
    CHECK(uistub::hud_calls() == 2 && uistub::hud_kind(0) == K_SET && uistub::hud_kind(1) == K_SHOW &&
              uistub::hud_arg(1) == (BAR | CHIPS | PANEL),
          "SCENE's panel coming in isn't set then show");
    uistub::hud_clear();
    in.tab    = TAB_SHOT; // PANEL goes out
    in.now_ms = 1300;
    ui_frame(in);
    CHECK(uistub::hud_calls() == 2 && uistub::hud_kind(0) == K_SHOW && uistub::hud_arg(0) == (BAR | CHIPS) &&
              uistub::hud_kind(1) == K_SET,
          "SCENE's panel going out isn't show then set");
    // Both at once (the panel goes, the tip comes): show what stays, set, show it all.
    uistub::hud_clear();
    in.tab = TAB_SCENE;
    in.now_ms = 1400;
    ui_frame(in);
    uistub::hud_clear();
    tip_post(TIP_KEPT, 3);
    in.tab    = TAB_SHOT;
    in.now_ms = 1500;
    ui_frame(in);
    CHECK(uistub::hud_calls() == 3 && uistub::hud_kind(0) == K_SHOW && uistub::hud_arg(0) == (BAR | CHIPS) &&
              uistub::hud_kind(1) == K_SET && uistub::hud_kind(2) == K_SHOW &&
              uistub::hud_arg(2) == (BAR | CHIPS | TIP),
          "out and in together aren't show, set, show");
    // The mode closes: everything hidden.
    uistub::hud_clear();
    ui_mode_closed();
    CHECK(uistub::hud_calls() == 1 && uistub::hud_kind(0) == K_SHOW && uistub::hud_arg(0) == 0, "closing doesn't hide");
}

void test_sweep() {
    Case c("Every state within its limits (a sweep of tabs, keys, flags and messages)");
    int states = 0;
    for (int tab = 0; tab < TAB_COUNT; ++tab)
        for (int count : {0, 1, 2, 3, 16})
            for (int flags = 0; flags < 64; ++flags)
                for (int play : {PLAY_NONE, PLAY_PLAYING, PLAY_PAUSED, PLAY_END_HOLD}) {
                    fresh();
                    UiInput in       = shot(count, count - 1, count ? 120.0 * (count - 1) / 15.0 : 0.0);
                    in.tab           = tab;
                    in.keyboard      = flags & 1;
                    in.far_warn      = flags & 2;
                    in.far_m         = 2999.0;
                    in.card          = flags & 4;
                    in.bar_hidden    = flags & 8;
                    in.shot_moved    = flags & 16;
                    in.rec_group     = (flags & 32) ? GROUP_MOVES : GROUP_STILLS;
                    in.rec_index     = count % 6;
                    in.rec_length    = 8;
                    in.rec_t         = 7.9;
                    in.play_state    = count >= 2 ? play : PLAY_NONE;
                    in.play_t        = in.shot_length;
                    in.mm            = 200;
                    in.world_speed   = flags % 5;
                    in.scene         = SceneValues{-1, 1, 18 * 60 + 30, WX_THREATENING, 1, 4, 1};
                    in.scene_row     = flags % ROW_COUNT;
                    in.hold_btn      = BTN_A;
                    in.hold          = 0.5f;
                    in.shot_current  = count ? (flags >> 1) % count : -1; // every motion, for LENS's MOTION row
                    for (int k = 0; k < count; ++k) in.key_motion[k] = static_cast<uint8_t>((flags + k * (flags & 1)) % 7);
                    // SPEC 26: LENS's rows (25.1: the key's three too), the aperture and the roll on the chip and line 1,
                    // the rows grey
                    static const double kF[7] = {0.0, 1.0, 1.4, 2.8, 5.6, 22.0, 44.9};
                    in.lens_row      = flags % LENS_ROW_COUNT;
                    in.aperture      = kF[flags % 7];
                    in.focus_m       = flags & 4 ? 0.0 : flags & 8 ? 1999.9 : 4.8;
                    in.lens_off      = (flags >> 4) % 3;
                    in.roll          = flags & 2 ? -90.0 : 0.0;
                    // 0.3.0 TAKES: every list length and selection, every camera, playing and paused, the widest row
                    in.take_count = (flags + count) % (kMaxTakeRows + 1);
                    for (int k = 0; k < in.take_count; ++k) {
                        TakeRow& r = in.take_rows[k];
                        r.kind     = static_cast<uint8_t>(k < 2 ? k : TAKE_ROW_KEPT);
                        r.number   = static_cast<uint8_t>(k < 2 ? 0 : kMaxKeptTakes + 2 - k);
                        r.length   = 60.0f;
                        std::snprintf(r.when, sizeof r.when, "%s", (flags & 1) ? "28 Sep" : "18:30");
                    }
                    in.take_sel       = flags % (in.take_count ? in.take_count : 1);
                    in.take_style     = flags % (TSTYLE_COUNT + 1);
                    in.take_play      = in.take_count ? play % 3 : TAKE_IDLE;
                    in.take_now       = in.take_rows[in.take_sel];
                    in.take_t         = 59.9;
                    in.take_can_pause = (flags & 2) != 0;
                    in.take_can_skip  = (flags & 4) != 0;
                    progress().tour  = flags % 6;
                    tip_post(static_cast<TipId>(flags % TIP_COUNT), flags % 17, 16);
                    for (bool& d : in.row_dim) d = (flags & 1) != 0;
                    ui_build(in, g_a);
                    check_state(g_a.state);
                    CHECK(g_a.used < sizeof g_a.arena, "the arena is full");
                    CHECK(g_a.hold >= 0.0f && g_a.hold <= 1.0f, "hold %g", static_cast<double>(g_a.hold));
                    ++states;
                }
    std::printf("      (%d states, %d strings checked, %d drawn widths)\n", states, g_strings_checked,
                g_widths_checked);
}

void test_controls_page() {
    Case c("MODS > Controls: headings, rows, limits");
    FH2PageRow rows[96];
    std::memset(rows, 0xCC, sizeof rows);
    const int n = ui_controls_page(rows, 96);
    CHECK(n > 0 && n <= 96, "%d rows", n);
    CHECK_EQ(n, 86); // 1.0: CTRL+SHIFT+Z, HOLD Y, SAVED (1 + 7 + 3) and LENS (1 + 7 + 6); SPEC 26: LENS's LB / RB row;
                     // 0.3.0: TAKES (1 + 7 + 4); SPEC 25.1: SHOT's X row again, LENS's STICKS and R3 rows; 25.3: SHOT's
                     // left and right while playing and paused
    const char* heads[7] = {"RECIPES", "SHOT", "LENS", "SCENE", "TAKES", "SAVED", "EVERYWHERE"};
    int h                = 0;
    for (int i = 0; i < n; ++i) {
        const FH2PageRow& r = rows[i];
        CHECK(r.size == sizeof(FH2PageRow) && r.key == nullptr && r.value_alert == 0 && r.footer == nullptr,
              "row %d isn't a plain row", i);
        limit("page label", r.label, 32);
        limit("page value", r.value, 32);
        limit("page description", r.description, 96);
        // ASCII only: the game reads the Mods page's XAML as Windows-1252 (the 0.1.2 dry run showed the dot as "Â·")
        for (const char* t : {r.label, r.value, r.description}) {
            bool ascii = true;
            for (const char* p = t; p && *p; ++p) ascii = ascii && static_cast<unsigned char>(*p) < 0x80;
            CHECK(ascii, "row %d: \"%s\" isn't ASCII", i, sz(t));
        }
        if (r.style == FH2_ROW_HEADING) {
            CHECK(h < 7 && teq(r.label, heads[h]), "heading %d is \"%s\"", h, sz(r.label));
            ++h;
        } else {
            CHECK(r.value && *r.value && r.description && *r.description, "row %d (%s) has no value or keys", i,
                  sz(r.label));
        }
    }
    CHECK_EQ(h, 7);
    CHECK_TEXT(rows[1].label, "LEFT STICK");
    // Where each tab's rows start: its heading, then its card's 7, then its own.
    auto head = [&](const char* name) {
        for (int i = 0; i < n; ++i)
            if (rows[i].style == FH2_ROW_HEADING && teq(rows[i].label, name)) return i;
        return 0;
    };
    // 0.3.0, TAKES' rows: after RECIPES (1 + 7 + 5), SHOT (1 + 7 + 9), LENS (1 + 7 + 9) and SCENE (1 + 7 + 3).
    const int tk = head("TAKES");
    CHECK_EQ(tk, 58);
    CHECK_TEXT(rows[tk + 1].label, "D-PAD UP / DOWN");
    CHECK_TEXT(rows[tk + 1].value, "Choose - playing: camera");
    CHECK_TEXT(rows[tk + 2].value, "Camera - playing: skip 5 s");
    CHECK_TEXT(rows[tk + 3].label, "A");
    CHECK_TEXT(rows[tk + 3].value, "Keep - playing: pause");
    CHECK_TEXT(rows[tk + 4].value, "Undo - hold: delete take");
    CHECK_TEXT(rows[tk + 4].description, "On the keyboard: Ctrl+Z (Ctrl+Shift+Z redoes), and Delete to delete a kept take.");
    CHECK_TEXT(rows[tk + 5].value, "Play - playing: stop");
    CHECK_TEXT(rows[tk + 8].label, "R3");
    CHECK_TEXT(rows[tk + 11].label, "B");
    CHECK_TEXT(rows[tk + 11].value, "Leave - while playing: stop");
    CHECK_TEXT(rows[tk + 12].label, "SAVED");
    // SHOT's rows (after RECIPES' heading, 7 and 5): the card's as 0.2.3 had them, left and right while a playback
    // plays or is paused (SPEC 25.3), a key at the playhead (0.2.4), and X's undo back among its own.
    const int sh = head("SHOT");
    CHECK_EQ(sh, 13);
    CHECK_TEXT(rows[sh + 1].label, "LEFT STICK");
    CHECK_TEXT(rows[sh + 1].value, "Move");
    CHECK_TEXT(rows[sh + 3].label, "LT / RT");
    CHECK_TEXT(rows[sh + 7].label, "D-PAD");
    CHECK_TEXT(rows[sh + 8].label, "A");
    CHECK_TEXT(rows[sh + 9].label, "D-PAD LEFT / RIGHT");
    CHECK_TEXT(rows[sh + 9].value, "Playing: length - paused: step");
    CHECK_TEXT(rows[sh + 9].description,
               "On the keyboard: Left and Right. Playing: 1 s shorter or longer. Paused: 0.1 s back or on.");
    CHECK_TEXT(rows[sh + 10].label, "HOLD A");
    CHECK_TEXT(rows[sh + 10].value, "While paused: a key here");
    CHECK_TEXT(rows[sh + 11].label, "X");
    CHECK_TEXT(rows[sh + 11].value, "Undo - hold: delete the key");
    CHECK_TEXT(rows[sh + 11].description, "On the keyboard: Ctrl+Z, and Delete to delete the key.");
    // LENS's rows: the d-pad's one row, A's three (SPEC 26), the key's three (SPEC 25.1); then its own, with the sticks
    // and R3 that left the card, and LB / RB.
    const int ln = head("LENS");
    CHECK_TEXT(rows[ln + 1].label, "D-PAD");
    CHECK_TEXT(rows[ln + 1].value, "Row - left / right: change");
    CHECK_TEXT(rows[ln + 2].label, "A - ROLL");
    CHECK_TEXT(rows[ln + 3].label, "A - FOCUS");
    CHECK_TEXT(rows[ln + 3].value, "Back on the car");
    CHECK_TEXT(rows[ln + 4].label, "A - APERTURE");
    CHECK_TEXT(rows[ln + 4].value, "Off / on");
    CHECK_TEXT(rows[ln + 5].label, "D-PAD - KEY");
    CHECK_TEXT(rows[ln + 5].value, "The key before or after");
    CHECK_TEXT(rows[ln + 6].label, "D-PAD - TIME");
    CHECK_TEXT(rows[ln + 6].value, "Earlier / later - hold: faster");
    CHECK_TEXT(rows[ln + 7].label, "D-PAD - MOTION");
    CHECK_TEXT(rows[ln + 7].value, "How the camera arrives");
    CHECK_TEXT(rows[ln + 8].label, "TOOLS");
    CHECK_TEXT(rows[ln + 11].label, "STICKS");
    CHECK_TEXT(rows[ln + 11].value, "Move - look");
    CHECK_TEXT(rows[ln + 12].label, "R3");
    CHECK_TEXT(rows[ln + 12].value, "Follow - hold: back to car");
    CHECK_TEXT(rows[ln + 13].label, "LB / RB");
    CHECK_TEXT(rows[ln + 13].value, "Tab");
    CHECK_TEXT(rows[ln + 17].label, "SCENE");
    CHECK_TEXT(rows[n - 1].description, "On the keyboard: brings back what X (Ctrl+Z) undid, up to 20 changes.");
    CHECK_TEXT(rows[n - 2].label, "CTRL+BACKSPACE");
    CHECK_TEXT(rows[n - 2].value, "Put everything back at once");
    CHECK_TEXT(rows[n - 1].label, "CTRL+SHIFT+Z"); // 1.0
    CHECK_TEXT(rows[n - 1].value, "Redo");
    FH2PageRow few[10];
    CHECK_EQ(ui_controls_page(few, 10), 10);
}

void test_refuse_off() {
    Case c("ui_refuse_off: the OFF text alone, the ERROR sound, hidden by its own timer after 3 s");
    fresh();
    ui_mode_closed();
    uistub::hud_clear();
    ui_refuse_off();
    CHECK(uistub::hud_calls() == 3 && uistub::hud_kind(0) == K_SET && uistub::hud_kind(1) == K_SHOW &&
              uistub::hud_arg(1) == TIP && uistub::hud_kind(2) == K_SOUND && uistub::hud_arg(2) == FH2_SOUND_ERROR,
          "not set, show(TIP), ERROR");
    const FH2HudState* s = uistub::hud_state(0);
    if (s) {
        check_state(*s);
        CHECK_TEXT(s->tip_before, "Director Mode is off for this copy");
        CHECK_TEXT(s->tip_after, "of the game. The log says why.");
    }
    ui_closed_frame(1000); // the game thread's closed frame leaves it alone
    CHECK_EQ(uistub::hud_calls(), 3);
    Sleep(1500);
    ui_refuse_off(); // a second press restarts the 3 s
    Sleep(2200);
    CHECK_EQ(count_kind(K_SHOW, 0), 0);
    Sleep(1500);
    CHECK_EQ(count_kind(K_SHOW, 0), 1);
    // 0.1.6: online play (adapter_init_online) shows REFUSE_ONLINE the same way, with what to do.
    fresh();
    ui_mode_closed();
    uistub::hud_clear();
    ui_refuse_off(REFUSE_ONLINE);
    const FH2HudState* o = uistub::hud_state(0);
    CHECK(o != nullptr && uistub::hud_kind(1) == K_SHOW && uistub::hud_arg(1) == TIP && uistub::hud_kind(2) == K_SOUND,
          "online: not set, show(TIP), ERROR");
    if (o) {
        check_state(*o);
        CHECK_TEXT(o->tip_before, "Director Mode is offline only.");
        CHECK_TEXT(o->tip_after, "Start without FH2MP's launcher.");
    }
    Sleep(3500);
    CHECK_EQ(count_kind(K_SHOW, 0), 1);
    // A Refusal with no card falls back to OFF's, never an empty card.
    fresh();
    ui_mode_closed();
    uistub::hud_clear();
    ui_refuse_off(REFUSE_PAUSED);
    const FH2HudState* p = uistub::hud_state(0);
    if (p) CHECK_TEXT(p->tip_before, "Director Mode is off for this copy");
    Sleep(3500);
}

// ---- SCENE's rows and levers (scene.cpp) -------------------------------------------------------------------------

Frame frame_with(uint32_t pressed, uint32_t repeat = 0, uint32_t tapped = 0, uint32_t held = 0) {
    Frame f{};
    f.now_ms       = 1000;
    f.dt           = 0.016;
    f.in.b.pressed = pressed;
    f.in.b.repeat  = repeat;
    f.in.b.tapped  = tapped;
    f.in.b.held    = held;
    f.in.hold_btn  = -1;
    return f;
}
void press(uint32_t buttons) {
    TabOut out{};
    scene_frame(frame_with(buttons), out);
}
void select_row(int row) {
    for (int i = 0; i < ROW_COUNT; ++i) press(bit(BTN_UP));
    for (int i = 0; i < row; ++i) press(bit(BTN_DOWN));
}
bool lever_is(int i, int kind, int hold) {
    return i < uistub::lever_calls() && uistub::lever_kind(i) == kind && uistub::lever_hold(i) == hold;
}
const char* tip_now() {
    UiInput in = base();
    in.tab     = TAB_SCENE;
    in.scene   = scene_get();
    ui_build(in, g_a);
    return g_a.state.tip_before ? g_a.state.tip_before : "";
}

void test_scene_rows() {
    Case c("SCENE: each row's values and levers, the rules, undo, opening and closing");
    fresh();
    scene_load(SceneValues{0, 0, -1, WX_AS_IT_WAS, 0, 3, 0});
    CHECK_EQ(scene_get().speed, 0); // GAME SPEED always comes back as Frozen
    Frame f = frame_with(0);
    scene_open(f);
    CHECK(uistub::lever_calls() == 1 && uistub::lever_kind(0) == 4 && uistub::keep_scene() == 0,
          "opening with nothing kept took a lever");
    uistub::lever_clear();
    // Moving between rows; TabOut.
    select_row(ROW_LOOK);
    TabOut out{};
    scene_frame(frame_with(bit(BTN_DOWN)), out);
    CHECK_EQ(scene_selected(), 1);
    CHECK_EQ(out.hold_mask, bit(BTN_R3) | bit(BTN_Y)); // 1.0: hold Y is Action
    CHECK(!out.busy && !out.leave && !out.play_scene, "TabOut");
    scene_frame(frame_with(bit(BTN_Y) | bit(BTN_B)), out);
    CHECK(out.play_scene && out.leave, "Y and B");
    // TRAFFIC: Off takes the lever, On gives it back; an undo entry each.
    select_row(ROW_TRAFFIC);
    press(bit(BTN_RIGHT));
    CHECK(lever_is(0, 1, HOLD_TRAFFIC), "traffic off didn't take HOLD_TRAFFIC");
    CHECK_EQ(scene_get().traffic, 1);
    CHECK(uistub::undo_count() == 1 && uistub::undo_what(0) == UNDO_TRAFFIC && uistub::undo_before(0).traffic == 0,
          "traffic's undo entry");
    press(bit(BTN_RIGHT)); // at the end: nothing
    CHECK_EQ(uistub::lever_calls(), 1);
    CHECK_EQ(uistub::undo_count(), 1);
    press(bit(BTN_LEFT));
    CHECK(lever_is(1, 2, HOLD_TRAFFIC), "traffic on didn't release HOLD_TRAFFIC");
    uistub::lever_clear();
    // LOOK: Golden hour sets the time, the weather and stops the clock; the weather tip.
    select_row(ROW_LOOK);
    press(bit(BTN_RIGHT));
    SceneValues v = scene_get();
    CHECK(v.look == 1 && v.time_min == 18 * 60 + 30 && v.weather == WX_CLEAR && v.clock == 1, "Golden hour's values");
    CHECK(lever_is(0, 1, HOLD_TIME) && uistub::lever_value(0) == 66600.0f && uistub::lever_choice(0) == 1,
          "Golden hour's time");
    CHECK(lever_is(1, 1, HOLD_WEATHER) && uistub::lever_choice(1) == WX_CLEAR, "Golden hour's weather");
    CHECK_TEXT(tip_now(), "Weather changes cut over;");
    uistub::lever_clear();
    press(bit(BTN_RIGHT)); // Midday: the same weather, so only the time
    CHECK(uistub::lever_calls() == 1 && lever_is(0, 1, HOLD_TIME) && uistub::lever_value(0) == 43200.0f,
          "Midday's lever calls");
    // Held right keeps changing (repeat), and stops at the last look.
    for (int i = 0; i < 10; ++i) {
        TabOut o{};
        scene_frame(frame_with(0, bit(BTN_RIGHT)), o);
    }
    CHECK_EQ(scene_get().look, 7);
    // TIME by hand makes the look Custom.
    select_row(ROW_TIME);
    press(bit(BTN_RIGHT));
    v = scene_get();
    CHECK(v.look == -1 && v.time_min == 6 * 60 + 45, "TIME by hand: look %d, time %d", v.look, v.time_min);
    // From Custom, the nearest look by time (Dawn, 06:30).
    select_row(ROW_LOOK);
    press(bit(BTN_LEFT));
    CHECK_EQ(scene_get().look, 7);
    // Back to As it was: everything given back.
    for (int i = 0; i < 8; ++i) press(bit(BTN_LEFT));
    v = scene_get();
    CHECK(v.look == 0 && v.time_min == -1 && v.weather == WX_AS_IT_WAS && v.clock == 0, "As it was");
    // TIME from As it was rounds the game's 14:05 that way: 14:15 right, 14:00 left.
    select_row(ROW_TIME);
    press(bit(BTN_RIGHT));
    CHECK_EQ(scene_get().time_min, 14 * 60 + 15);
    press(bit(BTN_LEFT)); // then 15-minute steps
    CHECK_EQ(scene_get().time_min, 14 * 60);
    scene_restore(SceneValues{0, 0, -1, WX_AS_IT_WAS, 0, 0, 0});
    press(bit(BTN_LEFT));
    CHECK_EQ(scene_get().time_min, 14 * 60);
    CHECK_EQ(scene_get().look, -1); // TIME by hand: Custom
    scene_restore(SceneValues{-1, 0, 0, WX_AS_IT_WAS, 0, 0, 0});
    uistub::lever_clear();
    press(bit(BTN_LEFT)); // left from 00:00 is As it was: the time given back
    CHECK_EQ(scene_get().time_min, -1);
    CHECK(lever_is(0, 2, HOLD_TIME), "As it was didn't release HOLD_TIME");
    scene_restore(SceneValues{-1, 0, 23 * 60 + 45, WX_AS_IT_WAS, 0, 0, 0});
    uistub::lever_clear();
    press(bit(BTN_RIGHT)); // 23:45 is the last
    CHECK_EQ(uistub::lever_calls(), 0);
    // CLOCK Stopped with TIME As it was: the game's own time, stopped.
    scene_restore(SceneValues{0, 0, -1, WX_AS_IT_WAS, 0, 0, 0});
    select_row(ROW_CLOCK);
    uistub::lever_clear();
    press(bit(BTN_RIGHT));
    CHECK(lever_is(0, 2, HOLD_TIME) && lever_is(1, 1, HOLD_TIME) && uistub::lever_choice(1) == 1 &&
              std::fabs(uistub::lever_value(1) - kTod1405) < 0.01f,
          "Stopped as it was: release, then take the game's time stopped");
    // WEATHER: Storm, then a take refused: the row goes back, TIP_ROW_OFF, no undo entry.
    select_row(ROW_WEATHER);
    for (int i = 0; i < 4; ++i) press(bit(BTN_RIGHT));
    CHECK_EQ(scene_get().weather, WX_STORM);
    uistub::set_take_ok(HOLD_WEATHER, false);
    const int undo_before = uistub::undo_count();
    press(bit(BTN_LEFT));
    CHECK_EQ(scene_get().weather, WX_STORM);
    CHECK_EQ(uistub::undo_count(), undo_before);
    CHECK_TEXT(tip_now(), "Weather is off; the log says why");
    uistub::set_take_ok(HOLD_WEATHER, true);
    // GAME SPEED: at rest it changes (and the slow-motion tip); moving it's grey and says so.
    fresh();
    scene_open(f);
    select_row(ROW_SPEED);
    uistub::lever_clear();
    press(bit(BTN_RIGHT));
    CHECK(lever_is(0, 3, HOLD_SPEED) && std::fabs(uistub::lever_value(0) - 0.1f) < 1e-6f, "One tenth");
    CHECK_TEXT(tip_now(), "Slow motion doesn't slow");
    uistub::set_scene_now(SceneNow{true, kTod1405, false, 1, true, 0.1f, 6.0}, true);
    press(0); // the tick reads the car's speed
    CHECK(scene_row_dim(ROW_SPEED), "GAME SPEED isn't grey with the car moving");
    // Moving, neither way changes it (D3): the grey row says why, and no lever is called.
    uistub::lever_clear();
    press(bit(BTN_RIGHT));
    CHECK_EQ(uistub::lever_calls(), 0);
    CHECK_TEXT(tip_now(), "Stop the car to change game speed");
    press(bit(BTN_LEFT));
    CHECK_EQ(uistub::lever_calls(), 0);
    CHECK_TEXT(tip_now(), "Stop the car to change game speed");
    CHECK_EQ(scene_get().speed, 1);
    uistub::lever_clear();
    fresh();
    scene_open(f);
    uistub::set_scene_now(SceneNow{true, kTod1405, false, 1, true, 0.0f, 6.0}, true);
    select_row(ROW_SPEED);
    uistub::lever_clear();
    press(bit(BTN_RIGHT));
    CHECK_EQ(uistub::lever_calls(), 0);
    CHECK_TEXT(tip_now(), "Stop the car to change game speed");
    // A lever off this session: the row grey, left/right says so, nothing taken.
    fresh();
    uistub::set_feature(HOLD_TRAFFIC, false);
    scene_open(f);
    CHECK(scene_row_dim(ROW_TRAFFIC) && !scene_row_dim(ROW_WEATHER), "only TRAFFIC is grey");
    select_row(ROW_TRAFFIC);
    uistub::lever_clear();
    press(bit(BTN_RIGHT));
    CHECK_EQ(uistub::lever_calls(), 0);
    CHECK_TEXT(tip_now(), "Traffic is off; the log says why");
    fresh();
    uistub::settings_rw().weather = 0; // [Off switches] Weather=0: WEATHER and LOOK grey
    CHECK(scene_row_dim(ROW_WEATHER) && scene_row_dim(ROW_LOOK) && !scene_row_dim(ROW_TIME), "Weather=0's rows");
    select_row(ROW_LOOK);
    press(bit(BTN_RIGHT));
    CHECK_TEXT(tip_now(), "Weather is off; the log says why");
    // WHEN YOU LEAVE.
    fresh();
    scene_open(f);
    select_row(ROW_LEAVE);
    press(bit(BTN_RIGHT));
    CHECK_EQ(uistub::keep_scene(), 1);
    CHECK_EQ(scene_get().leave, 1);
    // Undo: the rows as they were, through the levers.
    scene_restore(SceneValues{0, 0, -1, WX_AS_IT_WAS, 0, 0, 0});
    CHECK_EQ(uistub::keep_scene(), 0);
    // Opening with kept rows: each lever taken, GAME SPEED Frozen.
    fresh();
    scene_load(SceneValues{6, 1, 16 * 60, WX_STORM, 1, 3, 1});
    uistub::lever_clear();
    scene_open(f);
    v = scene_get();
    CHECK(v.look == 6 && v.traffic == 1 && v.time_min == 960 && v.weather == WX_STORM && v.clock == 1 && v.speed == 0 &&
              v.leave == 1,
          "the kept rows");
    bool took[HOLD_COUNT] = {};
    bool speed_called     = false;
    for (int i = 0; i < uistub::lever_calls(); ++i) {
        if (uistub::lever_kind(i) == 1) took[uistub::lever_hold(i)] = true;
        if (uistub::lever_kind(i) == 3) speed_called = true;
    }
    CHECK(took[HOLD_TRAFFIC] && took[HOLD_TIME] && took[HOLD_WEATHER] && !speed_called, "opening's levers");
    CHECK_EQ(uistub::keep_scene(), 1);
    scene_closed();
    CHECK_EQ(scene_get().speed, 0);
    // The camera on SCENE: R3, hold R3, L3, the sticks.
    fresh();
    TabOut o{};
    scene_frame(frame_with(0, 0, bit(BTN_R3)), o);
    CHECK_EQ(uistub::cam_count(1), 1);
    scene_frame(frame_with(0, 0, 0, bit(BTN_R3)), o);
    CHECK(uistub::cam_count(2) == 1 && uistub::cam_count(1) == 1, "hold R3 isn't back to the car alone");
    scene_frame(frame_with(bit(BTN_L3)), o);
    CHECK(uistub::cam_count(3) == 1 && uistub::cam_speed_last() == 1, "L3 (+1: round the speeds)");
    Frame keys         = frame_with(0);
    keys.in.speed_step = -1; // the - key
    scene_frame(keys, o);
    CHECK(uistub::cam_count(3) == 2 && uistub::cam_speed_last() == -1, "the - key (-1: down, no wrap)");
    keys.in.speed_step = 1; // the = key
    scene_frame(keys, o);
    CHECK(uistub::cam_count(3) == 3 && uistub::cam_speed_last() == 2, "the = key (+2: up, no wrap)");
    CHECK_EQ(uistub::cam_count(0), 5); // the sticks fly the camera every frame
}

void test_notice_description() {
    Case c("The description and the title-screen notices (decided texts; main.cpp sets them)");
    // SPEC 14 and SCREENS-RC1 section 6: main.cpp (spine) owns these calls; their decided wording is checked here.
    const char* desc = "Fly a camera round your car and use shot recipes. In free roam press LB + RB + X (F3 on the keyboard).";
    bool ok          = false;
    CHECK(u16len(desc, &ok) > 0 && ok, "description");
    const char* lines[6] = {"DIRECTOR MODE: LB+RB+X OR F3", "IN FREE ROAM", "DIRECTOR MODE IS OFF: NO HUD LAYER",
                            "INSTALL ITS PLATFORM FILES AGAIN", "DIRECTOR MODE IS OFF IN ONLINE PLAY",
                            "START WITHOUT FH2MP'S LAUNCHER"}; // the last two: adapter_init_online (0.1.6)
    for (const char* l : lines) limit("notice line", l, 40);
}

} // namespace

int main() {
    std::printf("Director Mode ui_test: the screens on the HUD layer, SCREENS-RC1 and SPEC 11.\n");
    test_s2_stills();
    test_s3_moves();
    test_s4_shot();
    test_s4_empty_one();
    test_s4_playing();
    test_s6_scene();
    test_s8_saved();
    test_s7_takes();
    test_s5_action();
    test_lens();
    test_lens_focus(); // SPEC 26
    test_scene_values();
    test_lens_keys();
    test_s10_far();
    test_s9_cards();
    test_chips();
    test_tour();
    test_every_tip();
    test_tip_timing();
    test_precedence();
    test_refusals_closed();
    test_out_waits();
    test_countdown();
    test_clean_frame();
    test_fade();
    test_change_detection();
    test_order();
    test_sweep();
    test_controls_page();
    test_scene_rows();
    test_notice_description();
    test_refuse_off();
    // Every text too wide for its field, each once (a case prints only its first failures).
    if (!g_too_wide.empty()) {
        std::printf("%zu texts too wide for their fields:\n", g_too_wide.size());
        for (const std::string& t : g_too_wide) std::printf("  WIDE %s\n", t.c_str());
    }
    std::printf("%d cases, %d failed (%d checks)\n", g_cases, g_failed, g_checks);
    return g_failed ? 1 : 0;
}
