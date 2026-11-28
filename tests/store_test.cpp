// Director Mode: the Key lines of work.txt and of SAVED's slot files (store.cpp's store_shot_lines and
// store_parse_shot), with 0.2.4's motion as their 15th number. Owner: spine (SPEC.txt sections 12.2, 25).
//   store_test [slot files...]
// Links store.cpp alone, with the few functions it calls outside itself standing in below. Any files named are
// real slot files to read (copies: this test only reads them). Every case prints one line; the last line is "N
// cases, M failed", and the exit code is 1 on any failure.
#include "director.hpp"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <windows.h>

namespace dm {
// store.cpp's own callers: the shot and the scene (store_load, store_save_work) and the log.
namespace {
Shot g_shot{};
SceneValues g_scene{};
} // namespace
void shot_load(const Shot& s) { g_shot = s; }
const Shot& shot_get() { return g_shot; }
void scene_load(const SceneValues& v) { g_scene = v; }
const SceneValues& scene_get() { return g_scene; }
void log_line(const char*, ...) {}
} // namespace dm

using namespace dm;

namespace {

int g_cases = 0, g_failed = 0;
bool g_ok = true;
std::string g_name;

void begin(const char* name) {
    g_name = name;
    g_ok   = true;
}
void end() {
    ++g_cases;
    if (!g_ok) ++g_failed;
    std::printf("%s  %s\n", g_ok ? "ok  " : "FAIL", g_name.c_str());
}
void fail(int line, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void fail(int line, const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (g_ok) std::printf("      line %d: %s\n", line, buf);
    g_ok = false;
}
#define CHECK(cond, ...)                                                                                               \
    do {                                                                                                               \
        if (!(cond)) fail(__LINE__, __VA_ARGS__);                                                                      \
    } while (0)

Key a_key(float t, int kind, int motion, float roll) {
    Key k{};
    k.t           = t;
    k.kind        = static_cast<uint8_t>(kind);
    k.motion      = static_cast<uint8_t>(motion);
    k.mm          = 35.0f + t;
    k.azimuth     = 31.6075f + 20.0f * t;
    k.radius      = 4.5793f;
    k.height      = 0.35f;
    k.frame_yaw   = 10.2127f;
    k.frame_pitch = -2.3404f;
    k.ex          = 2.4f;
    k.ey          = 0.95f;
    k.ez          = 3.9f - t;
    k.yaw         = -138.1798f;
    k.pitch       = -6.7111f;
    k.roll        = roll;
    return k;
}

bool close_to(float a, float b) { return std::fabs(a - b) <= 1e-4f * (1.0f + std::fabs(b)); }
bool same_key(const Key& a, const Key& b) {
    return close_to(a.t, b.t) && a.kind == b.kind && close_to(a.mm, b.mm) && close_to(a.azimuth, b.azimuth) && close_to(a.radius, b.radius) &&
           close_to(a.height, b.height) && close_to(a.frame_yaw, b.frame_yaw) && close_to(a.frame_pitch, b.frame_pitch) &&
           close_to(a.ex, b.ex) && close_to(a.ey, b.ey) && close_to(a.ez, b.ez) && close_to(a.yaw, b.yaw) && close_to(a.pitch, b.pitch) &&
           close_to(a.roll, b.roll);
}

// The text's Key lines, without "KeyN=".
std::vector<std::string> key_lines(const char* text) {
    std::vector<std::string> out;
    for (const char* p = text; (p = std::strstr(p, "Key")) != nullptr;) {
        const char* eq  = std::strchr(p, '=');
        const char* eol = std::strpbrk(p, "\r\n");
        if (!eol) eol = p + std::strlen(p);
        if (eq && eq < eol && p[3] >= '0' && p[3] <= '9' && (p == text || p[-1] == '\n')) out.emplace_back(eq + 1, eol);
        p = eol;
    }
    return out;
}
int numbers_in(const std::string& line) {
    int n = 1;
    for (char c : line) n += c == ',';
    return n;
}
// The line's nth number (1-based) as it is written; "" if there are fewer.
std::string number_at(const std::string& line, int nth) {
    size_t from = 0;
    for (int i = 1; i < nth; ++i) {
        from = line.find(',', from);
        if (from == std::string::npos) return "";
        ++from;
    }
    return line.substr(from, line.find(',', from) - from);
}

// A Key line as 0.2.3 reads it (its parser's sscanf, unchanged: 14 conversions, and 13 or 14 numbers accepted).
bool read_as_023(const std::string& line, Key& q) {
    unsigned kind = 0;
    const int got = std::sscanf(line.c_str(), "%f,%u,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f", &q.t, &kind, &q.mm, &q.azimuth,
                                &q.radius, &q.height, &q.frame_yaw, &q.frame_pitch, &q.ex, &q.ey, &q.ez, &q.yaw, &q.pitch,
                                &q.roll);
    if (got != 13 && got != 14) return false;
    if (got == 13) q.roll = 0.0f;
    q.kind = static_cast<uint8_t>(kind);
    return true;
}

bool parse(const std::string& text, Shot& s, SceneValues& v, const char*& why) {
    std::vector<char> copy(text.begin(), text.end());
    copy.push_back(0);
    return store_parse_shot(copy.data(), s, v, why);
}

std::string with_keys(const std::vector<std::string>& lines) {
    std::string t = "Version=1\r\nScene=0,0,-1,0,0,0,0\r\nKeys=" + std::to_string(lines.size()) + "\r\n";
    for (size_t i = 0; i < lines.size(); ++i) t += "Key" + std::to_string(i + 1) + "=" + lines[i] + "\r\n";
    return t;
}

const char* const kK1 = "0.0000,0,35.0000,31.6075,4.5793,0.3500,10.2127,-2.3404,2.4000,0.9500,3.9000,-138.1798,-6.7111";
const char* const kK2 = "7.0000,1,35.0000,63.4349,2.9069,0.3000,-13.2405,-1.4040,2.6000,0.9000,1.3000,-129.8056,-7.2963";

void case_round_trip() {
    begin("a shot's Key lines carry each key's motion as a 15th number and read back the same");
    Shot s{};
    for (int i = 0; i < 6; ++i) s.keys[s.count++] = a_key(2.5f * i, i & 1, i, i == 3 ? -12.5f : 0.0f); // motions 0 to 5
    s.keys[0].motion = MOTION_SMOOTH;
    const SceneValues scene{1, 1, 18 * 60 + 30, WX_CLEAR, 1, 0, 0};
    char text[8192];
    const int n = store_shot_lines(s, scene, text, sizeof text);
    CHECK(n > 0 && n < static_cast<int>(sizeof text), "store_shot_lines wrote %d characters", n);
    const std::string kept = std::string("Version=1\r\n") + text;
    const std::vector<std::string> lines = key_lines(text);
    CHECK(lines.size() == 6, "%zu Key lines for 6 keys", lines.size());
    for (size_t i = 0; i < lines.size(); ++i) {
        // 17 numbers since the focus and the aperture were added after the motion (SPEC 26: case_lens_lines).
        CHECK(numbers_in(lines[i]) == 17, "key %zu's line has %d numbers, not 17: %s", i + 1, numbers_in(lines[i]), lines[i].c_str());
        CHECK(number_at(lines[i], 15) == std::to_string(static_cast<int>(s.keys[i].motion)),
              "key %zu's 15th number isn't its motion %d: %s", i + 1, s.keys[i].motion, lines[i].c_str());
    }
    Shot back{};
    SceneValues v{};
    const char* why = nullptr;
    CHECK(parse(kept, back, v, why), "the lines can't be read back (%s)", why ? why : "?");
    CHECK(back.count == 6 && v.look == 1 && v.time_min == 18 * 60 + 30, "read back %u keys", back.count);
    for (uint32_t i = 0; i < back.count && i < 6; ++i)
        CHECK(same_key(back.keys[i], s.keys[i]) && back.keys[i].motion == s.keys[i].motion, "key %u read back with motion %d, not %d",
              i + 1, back.keys[i].motion, s.keys[i].motion);
    // A motion in memory that this build doesn't know is written as Smooth.
    s.keys[2].motion = 77;
    store_shot_lines(s, scene, text, sizeof text);
    const std::vector<std::string> odd = key_lines(text);
    CHECK(odd.size() == 6 && number_at(odd[2], 15) == "0", "an unknown motion wasn't written as 0");
    end();
}

void case_older_lines() {
    begin("Key lines from before 0.2.4 (13 or 14 numbers) read as Smooth; so does a motion this build doesn't know");
    struct Line {
        const char* tail; // after the 13 numbers
        bool ok;
        int motion;
        float roll;
    };
    const Line lines[] = {
        {"", true, MOTION_SMOOTH, 0.0f},                     // 0.1.x: no roll, no motion
        {",-12.5000", true, MOTION_SMOOTH, -12.5f},          // 0.2.0 to 0.2.3: the roll
        {",-12.5000,0", true, MOTION_SMOOTH, -12.5f},        // 0.2.4
        {",0.0000,1", true, MOTION_LINEAR, 0.0f},
        {",0.0000,2", true, MOTION_EASE_IN, 0.0f},
        {",0.0000,3", true, MOTION_EASE_OUT, 0.0f},
        {",0.0000,4", true, MOTION_EASE_IN_OUT, 0.0f},
        {",0.0000,5", true, MOTION_CUT, 0.0f},
        {",0.0000,6", true, MOTION_SMOOTH, 0.0f},            // a motion a later build might add
        {",0.0000,255", true, MOTION_SMOOTH, 0.0f},
        {",0.0000,-1", true, MOTION_SMOOTH, 0.0f},
        {",0.0000,300", true, MOTION_SMOOTH, 0.0f},          // not folded into a byte first (300 & 255 is 44)
        {",0.0000,5,9,9", true, MOTION_CUT, 0.0f},           // numbers after it are a later build's, ignored
        {",0.0000,x", true, MOTION_SMOOTH, 0.0f},            // not a number: as if it weren't there
    };
    for (const Line& l : lines) {
        Shot s{};
        SceneValues v{};
        const char* why = nullptr;
        const bool ok   = parse(with_keys({kK1, std::string(kK2) + l.tail}), s, v, why);
        CHECK(ok == l.ok, "\"%s\": read %d, expected %d (%s)", l.tail, ok, l.ok, why ? why : "-");
        if (!ok || !l.ok) continue;
        CHECK(s.count == 2 && s.keys[1].motion == l.motion && s.keys[0].motion == MOTION_SMOOTH, "\"%s\": motion %d, not %d", l.tail,
              s.keys[1].motion, l.motion);
        CHECK(close_to(s.keys[1].roll, l.roll) && close_to(s.keys[1].t, 7.0f) && s.keys[1].kind == KEY_FOLLOW && close_to(s.keys[1].pitch, -7.2963f),
              "\"%s\": the key's other numbers changed (roll %.4f)", l.tail, s.keys[1].roll);
    }
    // Fewer than 13 numbers is still a key that can't be read.
    Shot s{};
    SceneValues v{};
    const char* why = nullptr;
    CHECK(!parse(with_keys({kK1, "7.0000,1,35.0000,63.4349"}), s, v, why) && why, "a key of 4 numbers was read");
    end();
}

void case_read_by_023() {
    begin("0.2.3 reads the lines 0.2.4 writes: its parser takes the first 14 numbers and ignores the motion");
    Shot s{};
    for (int i = 0; i < 6; ++i) s.keys[s.count++] = a_key(2.5f * i, i & 1, i, 3.0f * i);
    char text[8192];
    store_shot_lines(s, SceneValues{0, 0, -1, 0, 0, 0, 0}, text, sizeof text);
    const std::vector<std::string> lines = key_lines(text);
    CHECK(lines.size() == 6, "%zu Key lines", lines.size());
    for (size_t i = 0; i < lines.size() && i < 6; ++i) {
        Key q{};
        CHECK(read_as_023(lines[i], q), "0.2.3 can't read key %zu's line: %s", i + 1, lines[i].c_str());
        CHECK(same_key(q, s.keys[i]) && q.motion == 0, "0.2.3 reads key %zu differently", i + 1);
    }
    end();
}

void case_real_slots(int argc, char** argv) {
    begin("real slot files from 0.2.3 read as they did (every key Smooth), and written again read the same");
    if (argc < 2) std::printf("      (no slot files named: nothing read)\n");
    for (int i = 1; i < argc; ++i) {
        wchar_t path[MAX_PATH];
        MultiByteToWideChar(CP_UTF8, 0, argv[i], -1, path, MAX_PATH);
        static char text[16384];
        std::size_t got = 0;
        CHECK(store_read_text(path, text, sizeof text, got) && got > 0, "%s can't be read", argv[i]);
        if (!got) continue;
        const std::string original(text, got);
        const std::vector<std::string> lines = key_lines(original.c_str());
        Shot s{};
        SceneValues v{};
        const char* why = nullptr;
        CHECK(parse(original, s, v, why), "%s: %s", argv[i], why ? why : "?");
        CHECK(s.count >= 2 && s.count == lines.size(), "%s: %u keys from %zu Key lines", argv[i], s.count, lines.size());
        for (uint32_t k = 0; k < s.count && k < lines.size(); ++k) {
            Key q{};
            CHECK(read_as_023(lines[k], q) && same_key(s.keys[k], q), "%s: key %u isn't what 0.2.3 read", argv[i], k + 1);
            CHECK(s.keys[k].motion == MOTION_SMOOTH && s.keys[k].reserved[0] == 0 && s.keys[k].reserved[1] == 0,
                  "%s: key %u isn't Smooth", argv[i], k + 1);
        }
        // Saved again by this build (a motion changed on the way), it reads back the same, and 0.2.3 still reads it.
        if (s.count >= 2) s.keys[1].motion = MOTION_EASE_OUT;
        char again[8192];
        store_shot_lines(s, v, again, sizeof again);
        Shot s2{};
        SceneValues v2{};
        CHECK(parse(std::string("Version=1\r\n") + again, s2, v2, why) && s2.count == s.count, "%s: written again it can't be read",
              argv[i]);
        const std::vector<std::string> lines2 = key_lines(again);
        for (uint32_t k = 0; k < s.count && k < s2.count && k < lines2.size(); ++k) {
            Key q{};
            CHECK(same_key(s2.keys[k], s.keys[k]) && s2.keys[k].motion == s.keys[k].motion, "%s: key %u changed when written again",
                  argv[i], k + 1);
            CHECK(read_as_023(lines2[k], q) && same_key(q, s.keys[k]), "%s: 0.2.3 can't read key %u written again", argv[i], k + 1);
        }
        std::printf("      %s: %u keys, %.1f s\n", argv[i], s.count, static_cast<double>(shot_length(s)));
    }
    end();
}

// A Key line as 0.2.4 reads it (its parser's sscanf, unchanged: 15 conversions, and 13 to 15 numbers accepted).
bool read_as_024(const std::string& line, Key& q) {
    unsigned kind = 0;
    int motion    = 0;
    const int got = std::sscanf(line.c_str(), "%f,%u,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%d", &q.t, &kind, &q.mm, &q.azimuth,
                                &q.radius, &q.height, &q.frame_yaw, &q.frame_pitch, &q.ex, &q.ey, &q.ez, &q.yaw, &q.pitch,
                                &q.roll, &motion);
    if (got < 13 || got > 15) return false;
    q.motion = got == 15 && motion > 0 && motion < MOTION_COUNT ? static_cast<uint8_t>(motion) : MOTION_SMOOTH;
    q.kind   = static_cast<uint8_t>(kind);
    return true;
}

void case_lens_lines() {
    begin("a key's focus and aperture are its 16th and 17th numbers; without them it is on the car and off; 0.2.4 ignores them");
    Shot s{};
    for (int i = 0; i < 4; ++i) s.keys[s.count++] = a_key(2.5f * i, i & 1, i, 0.0f);
    s.keys[1].focus = 4.8f, s.keys[1].aperture = 2.8f;
    s.keys[2].focus = 0.0f, s.keys[2].aperture = 1.4f;    // on the car, wide open
    s.keys[3].focus = 512.25f, s.keys[3].aperture = 0.0f; // a distance kept with the aperture off
    char text[8192];
    store_shot_lines(s, SceneValues{0, 0, -1, 0, 0, 0, 0}, text, sizeof text);
    const std::vector<std::string> lines = key_lines(text);
    CHECK(lines.size() == 4, "%zu Key lines", lines.size());
    const char* want[4][2] = {{"0.0000", "0.0000"}, {"4.8000", "2.8000"}, {"0.0000", "1.4000"}, {"512.2500", "0.0000"}};
    for (size_t i = 0; i < lines.size() && i < 4; ++i) {
        CHECK(numbers_in(lines[i]) == 17 && number_at(lines[i], 16) == want[i][0] && number_at(lines[i], 17) == want[i][1],
              "key %zu's line doesn't end with its focus and aperture: %s", i + 1, lines[i].c_str());
        Key q{};
        CHECK(read_as_024(lines[i], q) && same_key(q, s.keys[i]) && q.motion == s.keys[i].motion,
              "0.2.4 reads key %zu's line differently: %s", i + 1, lines[i].c_str());
    }
    Shot back{};
    SceneValues v{};
    const char* why = nullptr;
    CHECK(parse(std::string("Version=1\r\n") + text, back, v, why) && back.count == 4, "the lines can't be read back (%s)", why ? why : "?");
    for (uint32_t i = 0; i < back.count && i < 4; ++i)
        CHECK(same_key(back.keys[i], s.keys[i]) && back.keys[i].motion == s.keys[i].motion && close_to(back.keys[i].focus, s.keys[i].focus) &&
                  close_to(back.keys[i].aperture, s.keys[i].aperture),
              "key %u read back with focus %.4f and aperture %.4f", i + 1, back.keys[i].focus, back.keys[i].aperture);
    // Lines without them (0.1.x to 0.2.4), and numbers that aren't a distance or an f-number.
    struct Line {
        const char* tail; // after the 13 numbers
        float focus, aperture;
    };
    const Line olds[] = {
        {"", 0.0f, 0.0f},                             // 0.1.x
        {",-12.5000", 0.0f, 0.0f},                    // 0.2.0 to 0.2.3
        {",0.0000,3", 0.0f, 0.0f},                    // 0.2.4
        {",0.0000,3,6.2000", 6.2f, 0.0f},             // a focus alone
        {",0.0000,3,6.2000,5.6000", 6.2f, 5.6f},
        {",0.0000,3,0.0000,5.6000", 0.0f, 5.6f},      // on the car
        {",0.0000,3,-3.0000,-1.0000", 0.0f, 0.0f},    // neither is one: on the car, off
        {",0.0000,3,0.1000,0.3000", 0.5f, 0.7f},      // nearer or wider than the game is ever given
        {",0.0000,3,99999.0000,45.0000", 2000.0f, 0.0f}, // beyond the furthest; f/45 and above is off
        {",0.0000,3,nan,inf", 0.0f, 0.0f},
        {",0.0000,3,6.2000,5.6000,1,2", 6.2f, 5.6f},  // numbers after them are a later build's, ignored
    };
    for (const Line& l : olds) {
        Shot r{};
        const bool ok = parse(with_keys({kK1, std::string(kK2) + l.tail}), r, v, why);
        CHECK(ok && r.count == 2, "\"%s\" can't be read (%s)", l.tail, why ? why : "-");
        if (!ok) continue;
        CHECK(close_to(r.keys[1].focus, l.focus) && close_to(r.keys[1].aperture, l.aperture) && r.keys[0].focus == 0.0f &&
                  r.keys[0].aperture == 0.0f,
              "\"%s\": focus %.4f and aperture %.4f, not %.4f and %.4f", l.tail, r.keys[1].focus, r.keys[1].aperture, l.focus,
              l.aperture);
        CHECK(close_to(r.keys[1].t, 7.0f) && close_to(r.keys[1].pitch, -7.2963f), "\"%s\": the key's other numbers changed", l.tail);
    }
    end();
}

} // namespace

int main(int argc, char** argv) {
    std::printf("store_test: the Key lines of work.txt and the slot files (SPEC 12.2, 25)\n");
    case_round_trip();
    case_older_lines();
    case_read_by_023();
    case_real_slots(argc, argv);
    case_lens_lines(); // SPEC 26
    std::printf("%d cases, %d failed\n", g_cases, g_failed);
    return g_failed ? 1 : 0;
}
