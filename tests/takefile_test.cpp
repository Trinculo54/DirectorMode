// Director Mode: tests for takefile.cpp (1.0 TAKES): the encoder against CamProbe's worked example (carrec.md 3.4,
// from the game's own RoadTrip_04_Player.fcx), the .fcx's layout and size, the cinematic, the placeholders. With a
// folder given, it writes take.fcx, take.xml and the placeholders there for
// _scratch\camprobe\spec\work\carrec\scripts\p9check.py.
//   takefile_test [out folder]
#include "director.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

using namespace dm;

namespace dm { // takefile.cpp logs nothing; nothing else is needed
}

namespace {

int g_fail, g_n;
void check(bool ok, const char* what) {
    ++g_n;
    if (!ok) ++g_fail;
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
}

// Rotation rows (right, up, forward) from a quaternion: XMMatrixRotationQuaternion's rows.
void rows_of(const float q[4], float r[3][4]) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float m[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w)},
                           {2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w)},
                           {2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)}};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) r[i][j] = m[i][j];
        r[i][3] = 0;
    }
}

bool write(const std::string& dir, const char* name, const std::string& data) {
    const std::string path = dir + "\\" + name;
    FILE* f                = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    std::fclose(f);
    return ok;
}

} // namespace

int main(int argc, char** argv) {
    const RecBounds def = {RB_DEFAULTS, {-16000, -16000, -16000, 0}, {16000, 16000, 16000, 0}};

    // 1. The quaternion: identity rows give (0, 0, 0, 1); a quaternion's rows give it back.
    {
        const float r0[4] = {1, 0, 0, 0}, r1[4] = {0, 1, 0, 0}, r2[4] = {0, 0, 1, 0};
        float q[4];
        take_quat(r0, r1, r2, q);
        check(std::fabs(q[0]) < 1e-6 && std::fabs(q[1]) < 1e-6 && std::fabs(q[2]) < 1e-6 && std::fabs(q[3] - 1) < 1e-6,
              "identity rows: the quaternion (0, 0, 0, 1)");
        const float in[4] = {-0.0264f, -0.8577f, 0.0189f, 0.5131f};
        const float n     = std::sqrt(in[0] * in[0] + in[1] * in[1] + in[2] * in[2] + in[3] * in[3]);
        const float qn[4] = {in[0] / n, in[1] / n, in[2] / n, in[3] / n};
        float r[3][4], back[4];
        rows_of(qn, r);
        take_quat(r[0], r[1], r[2], back);
        const float sgn = back[3] < 0 ? -1.0f : 1.0f;
        double worst    = 0;
        for (int i = 0; i < 4; ++i) worst = std::fmax(worst, std::fabs(back[i] * sgn - qn[i]));
        check(worst < 1e-5, "a quaternion's rows give it back (within 1e-5)");
    }

    // 2. The encoder against CamProbe's worked example: sample 0 of the game's RoadTrip_04_Player.fcx, decoded with the
    // default bounds (carrec.md 3.4): position (3205.502, 142.949, -2510.579), quaternion ints (-866, -28104, 620),
    // gear 2, engine speed 20973/65535 of the redline; its packet 37 69 66 65 43 56 EA 6B 9E FC 38 92 6C 02 00 20 00 00
    // 00 ED 51.
    {
        static const uint8_t ref[21] = {0x37, 0x69, 0x66, 0x65, 0x43, 0x56, 0xEA, 0x6B, 0x9E, 0xFC, 0x38,
                                        0x92, 0x6C, 0x02, 0x00, 0x20, 0x00, 0x00, 0x00, 0xED, 0x51};
        RecSample s{};
        s.pos[0] = 3205.502f;
        s.pos[1] = 142.949f;
        s.pos[2] = -2510.579f;
        const float qi[4] = {-866 / 32767.0f, -28104 / 32767.0f, 620 / 32767.0f, 0};
        float q[4]        = {qi[0], qi[1], qi[2], 0};
        q[3]              = std::sqrt(std::fmax(0.0f, 1 - q[0] * q[0] - q[1] * q[1] - q[2] * q[2]));
        rows_of(q, s.rows);
        s.gear    = 2;
        s.redline = 1000.0f;
        s.engine  = 1000.0f * 20973.0f / 65535.0f;
        uint8_t out[21];
        take_encode(s, def, out);
        check(std::memcmp(out, ref, 8) == 0, "the example's position bits match the game's packet");
        int16_t a[3], b[3];
        std::memcpy(a, out + 8, 6);
        std::memcpy(b, ref + 8, 6);
        check(std::abs(a[0] - b[0]) <= 1 && std::abs(a[1] - b[1]) <= 1 && std::abs(a[2] - b[2]) <= 1,
              "the example's quaternion matches within one step");
        check(std::memcmp(out + 14, ref + 14, 7) == 0, "the example's controls, gear and engine speed match");
        double p[3];
        take_decode_pos(out, def, p);
        check(std::fabs(p[0] - 3205.502) < 0.008 && std::fabs(p[1] - 142.949) < 0.002 && std::fabs(p[2] + 2510.579) < 0.008,
              "the example decodes back within a step (7.6 mm X and Z, 1.9 mm Y)");
    }

    // 3. A synthetic take: 101 samples, 20 s round a circle at 20 m/s.
    static RecSample s[101];
    static float t[101];
    static uint8_t pk[101][21];
    for (int i = 0; i < 101; ++i) {
        const double tt = i * 0.2, a = tt * 20.0 / 150.0;
        s[i].pos[0]      = static_cast<float>(1000 + 150 * std::sin(a));
        s[i].pos[1]      = 120.0f;
        s[i].pos[2]      = static_cast<float>(-2000 + 150 * std::cos(a));
        const float h    = static_cast<float>(a + kPi / 2);
        const float q[4] = {0, std::sin(h / 2), 0, std::cos(h / 2)};
        rows_of(q, s[i].rows);
        s[i].in[0]   = 0.6f;
        s[i].gear    = 3;
        s[i].redline = 900.0f;
        s[i].engine  = 600.0f;
        t[i]         = static_cast<float>(tt);
        take_encode(s[i], def, pk[i]);
    }
    std::string fcx, fcx_plain, xml, ph_fcx, ph_xml;
    take_fcx(fcx, t, pk, 101, true);
    take_fcx(fcx_plain, t, pk, 101, false);
    check(fcx_plain.size() == 13 + 45 + 32 * 101, "the .fcx without the ghost: 13 + 45 + 32 a sample (3290 bytes)");
    check(fcx.size() == 13 + 64 + 32 * 101 + 27, "the .fcx with the ghost: its keyframe 64 bytes, its update 27");
    uint32_t v = 0, kf = 0, off = 1;
    std::memcpy(&v, fcx.data(), 4);
    std::memcpy(&kf, fcx.data() + 5, 4);
    std::memcpy(&off, fcx.data() + 9, 4);
    check(v == 2 && fcx[4] == 0 && kf == 1 && off == 0, "the header: version 2, absolute, one keyframe at offset 0");
    float k0 = 0;
    std::memcpy(&k0, fcx.data() + 13, 4);
    check(std::fabs(k0 + 0.2f) < 1e-6 && fcx[17] == 0x01, "the keyframe 0.2 s before sample 0");
    // Walk the stream: each packet's trailer is its payload's size.
    std::size_t at = 13;
    int packets = 0, updates = 0;
    bool frames = true;
    float last  = -1;
    while (at + 5 <= fcx.size() && frames) {
        float pt = 0;
        std::memcpy(&pt, fcx.data() + at, 4);
        const uint8_t hd = static_cast<uint8_t>(fcx[at + 4]);
        std::size_t len  = 0;
        if (hd == 0x01) len = 55;
        else if (hd == 0x02) len = 23;
        else if (hd == 0x72) len = 18;
        else frames = false;
        uint32_t tr = 0;
        if (frames && at + 5 + len + 4 <= fcx.size()) std::memcpy(&tr, fcx.data() + at + 5 + len, 4);
        frames = frames && tr == len && pt >= last;
        last   = pt;
        updates += hd == 0x02;
        ++packets;
        at += 5 + len + 4;
    }
    check(frames && at == fcx.size() && updates == 101 && packets == 103,
          "every packet's trailer is its payload's size, times never go back, 101 pose updates");

    TakeXml x{};
    x.recording = "dm_take.fcx";
    x.start     = 0;
    x.length    = 20.0;
    x.pos       = s[0].pos;
    x.lod0      = true;
    x.note      = "the test's take";
    take_xml(xml, x);
    check(std::fabs(take_xml_duration(x) - 20.05) < 1e-9, "the timeline: the take's length + 0.05 s");
    check(xml.find("RecordingFile=\"dm_take.fcx\" StartTime=\"0.000\"") != std::string::npos &&
              xml.find("<Timeline duration=\"20.050\"") != std::string::npos &&
              xml.find("<Key time=\"21.050\" value=\"false\" />") != std::string::npos &&
              xml.find("UseLOD0=\"true\"") != std::string::npos && xml.find("PosY=\"120.000\"") != std::string::npos,
          "the cinematic: its recording, StartTime, length, the late 'false' key, UseLOD0 and the start position");
    TakeXml y = x;
    y.start   = 5.0;
    y.lod0    = false;
    std::string xml2;
    take_xml(xml2, y);
    check(xml2.find("StartTime=\"5.000\"") != std::string::npos &&
              xml2.find("<Timeline duration=\"15.050\"") != std::string::npos &&
              xml2.find("UseLOD0=\"false\"") != std::string::npos,
          "a skip's cinematic starts the recording 5 s in and is 5 s shorter");
    take_placeholder_fcx(ph_fcx);
    take_placeholder_xml(ph_xml);
    check(ph_fcx.size() == 13 + 45 + 32 * 2, "the placeholder recording: two samples (122 bytes)");
    check(ph_xml.find("DirectorModePlaceholder") != std::string::npos && ph_xml.compare(0, 3, "\xEF\xBB\xBF") == 0,
          "the placeholder cinematic, with the byte-order mark the game's own files have");

    // 4. 0.3.0: a kept take as text, both ways. The samples of the take above on a game clock, with their speeds and
    // controls, the game's own packet in most, awkward numbers in some.
    static RecSample k[101], back[kTakeMaxSamples];
    for (int i = 0; i < 101; ++i) {
        k[i]        = s[i];
        k[i].t      = 512.3 + i * 0.2 + (i % 7) * 1e-4; // samples land a little after their mark
        k[i].pos[3] = 1.0f;
        k[i].vel[0] = 20.0f * std::cos(static_cast<float>(i) / 37.5f);
        k[i].vel[1] = i == 4 ? -1.17549435e-38f : 1.0f / 3.0f;
        k[i].vel[2] = -20.0f * std::sin(static_cast<float>(i) / 37.5f);
        k[i].in[1]  = i % 9 == 0 ? 1.0f : 0.0f;
        k[i].in[2]  = -0.123456789f;
        k[i].in17   = static_cast<uint8_t>(i % 8);
        k[i].gear   = static_cast<uint8_t>(1 + i % 6);
        k[i].engine = 123.456f + static_cast<float>(i);
        k[i].b      = def;
        if (i % 10 != 3) { // the builder made most of them
            std::memcpy(k[i].game, pk[i], 21);
            k[i].game_ok = true;
        }
    }
    k[50].b        = RecBounds{RB_CACHED, {-9000, 0, -8000, 0}, {7000, 0, 6000, 0}}; // one sample made with other bounds
    std::string text;
    take_text(text, 3, "2026-11-10 18:30:05", kTrackStorm, k, 101);
    char kept[20]   = "";
    uint32_t map    = 0;
    int n           = 0;
    const char* why = "";
    check(take_parse(text.c_str(), kept, map, back, kTakeMaxSamples, n, why) && n == 101 && map == kTrackStorm &&
              std::strcmp(kept, "2026-11-10 18:30:05") == 0 && why == nullptr,
          "a kept take's text reads back: its count, its map, when it was kept");
    bool same = n == 101, games = true;
    uint8_t enc_a[21], enc_b[21];
    for (int i = 0; same && i < 101; ++i) {
        const RecSample &a = k[i], &b = back[i];
        same = static_cast<float>(a.t - k[0].t) == static_cast<float>(b.t - back[0].t) &&
               std::memcmp(a.pos, b.pos, sizeof a.pos) == 0 && std::memcmp(a.rows, b.rows, sizeof a.rows) == 0 &&
               std::memcmp(a.vel, b.vel, sizeof a.vel) == 0 && std::memcmp(a.in, b.in, sizeof a.in) == 0 &&
               a.in17 == b.in17 && a.gear == b.gear && a.engine == b.engine && a.redline == b.redline;
        // The game's packet stays where it was made with the file's bounds; sample 50's (other bounds) and the ones the
        // builder never made come back without one, to be encoded from the raw state.
        const bool want = a.game_ok && i != 50;
        games = games && b.game_ok == want && (!want || std::memcmp(a.game, b.game, 21) == 0) && rec_bounds_same(b.b, def);
        take_encode(a, def, enc_a);
        take_encode(b, def, enc_b);
        same = same && std::memcmp(enc_a, enc_b, 21) == 0;
    }
    check(same, "every sample's raw state comes back bit for bit, and encodes to the same packet");
    check(games, "the game's own packets are kept where they fit the file's bounds, and only there");
    std::string text2;
    take_text(text2, 3, kept, map, back, n);
    check(text2 == text, "writing what was read gives the same file, byte for byte");
    check(text.compare(0, 2, "; ") == 0 && text.find("\r\nVersion=1\r\nKept=2026-11-10 18:30:05\r\nMap=549\r\n"
                                                      "Bounds=2 -16000 -16000 16000 16000\r\nCount=101\r\nS 0 ") !=
              std::string::npos && text.find("\r\nChecksum=") == text.size() - 21 && text.size() < 60000,
          "its shape: a comment, Version, Kept, Map, Bounds, Count, a line a sample, Checksum last");
    // Damaged files, each refused with its reason and nothing half-read.
    struct Bad {
        const char* name;
        std::string text;
        const char* why;
    };
    std::string flipped = text, cut = text.substr(0, text.size() / 2), old = text, nomap = text, fewer = text, order = text;
    flipped[text.size() / 3] ^= 0x01;
    const auto resum = [](std::string& x) { // a hand edit that kept the checksum right
        const std::size_t at = x.rfind("Checksum=");
        uint32_t h           = 2166136261u;
        for (std::size_t i = 0; i < at; ++i) h = (h ^ static_cast<unsigned char>(x[i])) * 16777619u;
        char buf[32];
        std::snprintf(buf, sizeof buf, "Checksum=%08X\r\n", h);
        x = x.substr(0, at) + buf;
    };
    old.replace(old.find("Version=1"), 9, "Version=2");
    resum(old);
    nomap.replace(nomap.find("Map=549"), 7, "Map=540");
    resum(nomap);
    fewer.replace(fewer.find("Count=101"), 9, "Count=100");
    resum(fewer);
    const std::size_t s1 = order.find("\r\nS ", order.find("\r\nS ") + 4); // the second sample's line: its time goes back
    order.replace(s1 + 4, order.find(' ', s1 + 4) - (s1 + 4), "-0.5");
    resum(order);
    const Bad bads[] = {{"one bit changed", flipped, "checksum doesn't match"},
                        {"cut in half", cut, "no checksum line"},
                        {"empty", "", "empty"},
                        {"another version", old, "version"},
                        {"another map", nomap, "map"},
                        {"a count that isn't its samples'", fewer, "count"},
                        {"a sample out of order", order, "order of time"}};
    bool all = true;
    for (const Bad& b : bads) {
        n   = -1;
        why = nullptr;
        const bool ok = take_parse(b.text.c_str(), kept, map, back, kTakeMaxSamples, n, why);
        if (ok || !why || !std::strstr(why, b.why)) {
            std::printf("     %s: %s, \"%s\"\n", b.name, ok ? "read" : "refused", why ? why : "(no reason)");
            all = false;
        }
    }
    check(all, "damaged files are refused, each with its reason: a changed bit, cut short, empty, another version or map, a "
               "wrong count, samples out of order");
    check(!take_parse(text.c_str(), kept, map, back, 100, n, why) && std::strstr(why, "more samples"),
          "a file with more samples than there is room for is refused");

    // 0.3.10: before it, the fourth number of the position and of the speed was written as the game left it: "-nan" in
    // every sample of the take kept on 17 November, and the file was refused. Those read as 0 now; anything else that
    // isn't a number still makes the file refused.
    const auto w_lanes = [&](const char* a, const char* b) {
        std::string x = text;
        for (std::size_t at = x.find("\r\nS "); at != std::string::npos; at = x.find("\r\nS ", at + 4)) {
            std::size_t f = at + 4; // the time is field 0: the position's fourth is field 4, the speed's field 20
            for (int i = 0; i <= 20; ++i) {
                const std::size_t e = x.find(' ', f);
                if (i == 4 || i == 20) {
                    const char* w = i == 4 ? a : b;
                    x.replace(f, e - f, w);
                    f += std::strlen(w) + 1;
                } else f = e + 1;
            }
        }
        resum(x);
        return x;
    };
    const std::string nanw = w_lanes("-nan", "nan(ind)"), junk = w_lanes("-nan", "abc");
    bool zeros = take_parse(nanw.c_str(), kept, map, back, kTakeMaxSamples, n, why) && n == 101;
    for (int i = 0; zeros && i < n; ++i)
        zeros = back[i].pos[3] == 0.0f && back[i].vel[3] == 0.0f && back[i].pos[0] == k[i].pos[0] &&
                back[i].vel[2] == k[i].vel[2] && back[i].engine == k[i].engine;
    check(nanw.find("-nan") != std::string::npos && zeros,
          "a take written with -nan in the unused fourth numbers reads, those as 0 and the rest as written");
    take_text(text2, 3, kept, map, back, n);
    check(text2.find("nan") == std::string::npos && take_parse(text2.c_str(), kept, map, back, kTakeMaxSamples, n, why),
          "... and is written again with numbers there");
    for (RecSample& x : back) x.pos[3] = x.vel[3] = std::nanf("");
    take_text(text2, 3, kept, map, back, n);
    check(text2.find("nan") == std::string::npos, "a sample holding NaN there is written with 0");
    check(!take_parse(junk.c_str(), kept, map, back, kTakeMaxSamples, n, why) && std::strstr(why, "sample's line"),
          "a word that isn't a number there is still refused");
    // Kept take files named after the folder (copies of real ones: it only reads them).
    for (int a = 2; a < argc; ++a) {
        std::string t;
        if (FILE* f = std::fopen(argv[a], "rb")) {
            char buf[65536];
            for (std::size_t r; (r = std::fread(buf, 1, sizeof buf, f)) > 0;) t.append(buf, r);
            std::fclose(f);
        }
        why = nullptr;
        const bool ok = take_parse(t.c_str(), kept, map, back, kTakeMaxSamples, n, why);
        std::printf("     %s: %s, %d samples, map %u, kept %s%s%s\n", argv[a], ok ? "read" : "refused", n, map, kept,
                    why ? ": " : "", why ? why : "");
        check(ok, "a kept take named on the command line reads");
    }

    if (argc > 1) {
        const std::string dir = argv[1];
        check(write(dir, "take.fcx", fcx) && write(dir, "take_plain.fcx", fcx_plain) && write(dir, "take.xml", xml) &&
                  write(dir, "take_skip.xml", xml2) && write(dir, "placeholder.fcx", ph_fcx) &&
                  write(dir, "placeholder.xml", ph_xml) && write(dir, "take-03.txt", text),
              "the files written for p9check.py");
    }
    std::printf("%d of %d passed\n", g_n - g_fail, g_n);
    return g_fail ? 1 : 0;
}
