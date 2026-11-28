// Director Mode: a take's files, pure (no game). Owner: takes. The CMsgCarPosRaw encoder, the Replay::
// SingleObjectReplay file (.fcx) and the cinematic that plays it, ported unchanged from CamProbe 0.4.0
// (_scratch\camprobe\src\mod_carrec.inc carrec_qu .. carrec_placeholder_fcx; spec carrec.md 3.4, 3.5, 3.8, 9.4).
// CamProbe's encoder matched the game's builder 0x14026CEF0 in 404 of 404 packets (Sessions 5 and 6), and its files
// played in all fifteen plays of Session 6, version E (no 'false' key: the car is handed back moving) and D (the hero
// car's collision off, written into the take) among them. tests\takefile_test.cpp checks it offline, and
// _scratch\camprobe\spec\work\carrec\scripts\p9check.py checks the files it writes.
#include "director.hpp"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace dm {
namespace {

// cvttsd2si: truncation, and the "integer indefinite" value for NaN or out of range.
int64_t trunc64(double x) { return x == x && x > -9.2e18 && x < 9.2e18 ? static_cast<int64_t>(x) : INT64_MIN; }
int32_t trunc32(double x) { return x == x && x > -2147483648.0 && x < 2147483648.0 ? static_cast<int32_t>(x) : INT32_MIN; }
// 0x14125BF60: v clamped to [0, range], v / range * (2^bits - 1) + 0.5, truncated (64-bit).
uint64_t qu(double v, double range, int bits) {
    if (!(v >= 0.0)) v = 0.0;
    else if (v > range) v = range;
    const double m = static_cast<double>((1u << bits) - 1u);
    const double h = v >= 0.0 ? 0.5 : -0.5;
    return static_cast<uint64_t>(trunc64(v / range * m + h));
}
// 0x14125ACD0: v clamped to [-range, range], v / range * (2^(bits-1) - 1) +- 0.5, truncated (32-bit).
int32_t qs(double v, double range, int bits) {
    double c;
    if (!(v >= -range)) c = -range;
    else if (v > range) c = range;
    else c = v;
    const double m = static_cast<double>(static_cast<int32_t>((1u << (bits - 1)) - 1u));
    const double h = c >= 0.0 ? 0.5 : -0.5;
    return trunc32(c / range * m + h);
}
// 0x1412528C0, one component: clamped to [-1, 1], * 32767 +- 0.5, truncated.
int16_t qq(float cf) {
    const double c = cf;
    double x = c, h = c >= 0.0 ? 0.5 : -0.5;
    if (!(c >= -1.0)) x = -1.0, h = -0.5;
    else if (c > 1.0) x = 1.0, h = 0.5;
    return static_cast<int16_t>(trunc32(x * 32767.0 + h));
}
// Engine speed as slot 0x318 (0x1412C8050) returns it: clamped between 0 and the redline.
float engine_of(float redline, float engine) {
    float lo = engine, hi = redline;
    if (engine > redline) lo = redline, hi = engine;
    const float neg = -hi;
    const float x1  = neg >= 0.0f ? hi : 0.0f;
    const float d   = x1 - lo;
    return d >= 0.0f ? x1 : lo;
}

struct V4 {
    float v[4];
};
V4 add(const V4& a, const V4& b) { return {{a.v[0] + b.v[0], a.v[1] + b.v[1], a.v[2] + b.v[2], a.v[3] + b.v[3]}}; }
V4 sub(const V4& a, const V4& b) { return {{a.v[0] - b.v[0], a.v[1] - b.v[1], a.v[2] - b.v[2], a.v[3] - b.v[3]}}; }
V4 mul(const V4& a, const V4& b) { return {{a.v[0] * b.v[0], a.v[1] * b.v[1], a.v[2] * b.v[2], a.v[3] * b.v[3]}}; }
V4 splat(float f) { return {{f, f, f, f}}; }
// vshufps: a[i0], a[i1], b[j0], b[j1].
V4 shuf(const V4& a, const V4& b, int i0, int i1, int j0, int j1) { return {{a.v[i0], a.v[i1], b.v[j0], b.v[j1]}}; }
V4 row(const float* r) { return {{r[0], r[1], r[2], r[3]}}; }

void put(std::string& o, const void* p, std::size_t n) { o.append(static_cast<const char*>(p), n); }
void u16(std::string& o, uint16_t v) { put(o, &v, 2); }
void u32(std::string& o, uint32_t v) { put(o, &v, 4); }
void f32(std::string& o, float v) { put(o, &v, 4); }

// A number for the XML: fixed decimals, never "-0.000".
const char* fix(char* out, std::size_t n, double v, int dec) {
    std::snprintf(out, n, "%.*f", dec, v);
    bool zero = true;
    for (const char* p = out; *p; ++p)
        if (*p >= '1' && *p <= '9') zero = false;
    if (zero && out[0] == '-') std::memmove(out, out + 1, std::strlen(out));
    return out;
}

const char kXmlHead[] = "\xEF\xBB\xBF<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n";

} // namespace

// The rotation rows to a quaternion as the builder does it: 0x141251B70 makes a 4x4 matrix of the rows and calls
// 0x1410F89B0 (DirectXMath's XMQuaternionRotationMatrix, SSE, lane by lane in the game's order, then its normalise).
void take_quat(const float r0[4], const float r1[4], const float r2[4], float q[4]) {
    static const V4 kPMMP = {{1, -1, -1, 1}};  // 0x14202C840
    static const V4 kMPMP = {{-1, 1, -1, 1}};  // 0x14202C850
    static const V4 kMMPP = {{-1, -1, 1, 1}};  // 0x14202C860
    static const V4 kOne  = {{1, 1, 1, 1}};    // 0x142361900
    const V4 R0 = row(r0), R1 = row(r1), R2 = row(r2);
    const float r00 = r0[0], r11 = r1[1], r22 = r2[2];
    const bool m10  = r22 <= 0.0f;
    const bool m11  = (r11 - r00) <= 0.0f;
    const bool m7   = (r11 + r00) <= 0.0f;
    V4 x2           = mul(splat(r11), kMPMP);
    V4 x1           = mul(splat(r00), kPMMP);
    V4 x0           = mul(splat(r22), kMMPP);
    V4 x3           = add(x2, x1);
    x1              = add(x3, x0);
    const V4 x4     = add(x1, kOne);
    x0              = shuf(R1, R2, 0, 0, 0, 1);
    x1              = shuf(R0, R1, 1, 2, 2, 1);
    x2              = {{x0.v[0], x0.v[2], x0.v[3], x0.v[1]}};
    x3              = add(x2, x1);
    x0              = shuf(R1, R0, 2, 2, 2, 1);
    x1              = shuf(R2, R1, 1, 0, 0, 0);
    x2              = {{x0.v[0], x0.v[2], x0.v[3], x0.v[1]}};
    const V4 x6     = shuf(x4, x3, 0, 1, 0, 0);
    x2              = sub(x1, x2);
    x0              = mul(x2, kMPMP);
    const V4 x5     = shuf(x3, x0, 1, 2, 0, 1);
    x1              = shuf(x4, x0, 2, 3, 2, 0);
    x0              = shuf(x5, x1, 2, 3, 2, 1);
    x1              = shuf(x5, x1, 0, 1, 0, 2);
    const V4 sel7   = m7 ? x1 : x0;
    const V4 a      = shuf(x6, x5, 2, 1, 1, 3);
    const V4 b      = shuf(x6, x5, 0, 2, 0, 2);
    const V4 sel11  = m11 ? b : a;
    const V4 v      = m10 ? sel11 : sel7;
    const float p0 = v.v[0] * v.v[0], p1 = v.v[1] * v.v[1], p2 = v.v[2] * v.v[2], p3 = v.v[3] * v.v[3];
    const float d  = (p0 + p1) + (p2 + p3);
    const float n  = std::sqrt(d);
    for (int i = 0; i < 4; ++i) q[i] = v.v[i] / n;
}

// The 21 bytes of CMsgCarPosRaw from a sample's raw state (packer 0x141047CD0), with these world bounds (X and Z; Y
// is always -1000..1000, as the builder forces it).
void take_encode(const RecSample& s, const RecBounds& b, uint8_t out[21]) {
    const float lo_y = -1000.0f, hi_y = 1000.0f;
    const uint64_t x = qu(static_cast<double>(s.pos[0] - b.min[0]), static_cast<double>(b.max[0] - b.min[0]), 22);
    const uint64_t y = qu(static_cast<double>(s.pos[1] - lo_y), static_cast<double>((hi_y + 20.0f) - lo_y), 20);
    const uint64_t z = qu(static_cast<double>(s.pos[2] - b.min[2]), static_cast<double>(b.max[2] - b.min[2]), 22);
    const uint64_t u = (x & 0x3FFFFFull) | ((y & 0xFFFFFull) << 22) | ((z & 0xFFFFFFFFull) << 42);
    std::memcpy(out, &u, 8);
    float q[4];
    take_quat(s.rows[0], s.rows[1], s.rows[2], q);
    if (0.0f > q[3])
        for (float& c : q) c = 0.0f - c;
    const int16_t qi[3] = {qq(q[0]), qq(q[1]), qq(q[2])};
    std::memcpy(out + 8, qi, 6);
    out[14] = static_cast<uint8_t>(qu(s.in[3], 1.0, 8));
    out[15] = static_cast<uint8_t>((qu(s.in[4], 1.0, 4) & 0xF) | static_cast<uint8_t>(s.gear << 4));
    out[16] = static_cast<uint8_t>(qs(s.in[2], 1.0, 8));
    const uint16_t w17 = static_cast<uint16_t>((qu(s.in[0], 1.0, 7) & 0x7F) | ((qu(s.in[1], 1.0, 6) & 0x3F) << 7) |
                                               ((s.in17 & 7u) << 13));
    const uint16_t w19 = static_cast<uint16_t>(qu(engine_of(s.redline, s.engine), static_cast<double>(s.redline), 16));
    std::memcpy(out + 17, &w17, 2);
    std::memcpy(out + 19, &w19, 2);
}

void take_decode_pos(const uint8_t* p, const RecBounds& b, double out[3]) {
    uint64_t u = 0;
    std::memcpy(&u, p, 8);
    out[0] = b.min[0] + static_cast<double>(u & 0x3FFFFF) / 4194303.0 * (b.max[0] - b.min[0]);
    out[1] = -1000.0 + static_cast<double>((u >> 22) & 0xFFFFF) / 1048575.0 * 2020.0;
    out[2] = b.min[2] + static_cast<double>(u >> 42) / 4194303.0 * (b.max[2] - b.min[2]);
}

// A Replay::SingleObjectReplay file: version 2, absolute (relative flag 0), one keyframe at stream offset 0. The
// keyframe, 0.2 s before sample 0, attaches object 9 (type 1, a car) and holds sample 0; then one CMsgCarPosRaw update
// per sample, sample 0 again at t = 0. Each packet: f32 time, header byte, payload, u32 payload size. `ghost`: a
// CMsgCollidableState (type 14) {alpha 1.0, ghost 1} twice as the keyframe's third sub-packet and again as an update
// right after sample 0 (carrec.md 9.4): the game's own 'replication' override turns the car's collision off.
void take_fcx(std::string& o, const float* t, const uint8_t (*pk)[21], int n, bool ghost) {
    static const uint8_t kGhost[16] = {0, 0, 0x80, 0x3F, 1, 0, 0, 0, 0, 0, 0x80, 0x3F, 1, 0, 0, 0};
    o.clear();
    if (n < 1) return;
    u32(o, 2);
    o.push_back(0);
    u32(o, 1);
    u32(o, 0);
    std::string kf;
    u32(kf, ghost ? 3 : 2);
    kf.push_back(0x00); // Attach: object 9, type 1 (car), value 0
    u16(kf, 9);
    kf.push_back(1);
    u32(kf, 0);
    kf.push_back(0x02); // update type 0, CMsgCarPosRaw
    u16(kf, 9);
    put(kf, pk[0], 21);
    if (ghost) {
        kf.push_back(0x72); // update type 14, CMsgCollidableState
        u16(kf, 9);
        put(kf, kGhost, 16);
    }
    f32(o, t[0] - 0.2f);
    o.push_back(0x01);
    o += kf;
    u32(o, static_cast<uint32_t>(kf.size()));
    for (int i = 0; i < n; ++i) {
        f32(o, t[i]);
        o.push_back(0x02);
        u16(o, 9);
        put(o, pk[i], 21);
        u32(o, 23);
        if (ghost && i == 0) {
            f32(o, t[0]);
            o.push_back(0x72);
            u16(o, 9);
            put(o, kGhost, 16);
            u32(o, 18);
        }
    }
}

double take_xml_duration(const TakeXml& x) {
    const double d = x.length - x.start;
    return (d > 0.2 ? d : 0.2) + 0.05;
}

// The cinematic: world space, no Director (the game's camera stays, Director Mode's override sits on top), one
// CarRecording on player1 from StartTime, keeping its own height and placed at the start first (CamProbe's V1), and
// IsPlaying 'true' at 0 with its 'false' key a second after the timeline ends (version E: StopPlayback hands the car
// back at the end, still moving).
void take_xml(std::string& o, const TakeXml& x) {
    const double dur = take_xml_duration(x);
    char sx[32], sy[32], sz[32], st[32], dd[32], ko[32], line[2400];
    fix(sx, sizeof sx, x.pos[0], 3);
    fix(sy, sizeof sy, x.pos[1], 3);
    fix(sz, sizeof sz, x.pos[2], 3);
    fix(st, sizeof st, x.start, 3);
    fix(dd, sizeof dd, dur, 3);
    fix(ko, sizeof ko, dur + 1.0, 3);
    o = kXmlHead;
    std::snprintf(line, sizeof line,
                  "<Cinematic name=\"DirectorModeTake\">\r\n"
                  "  <Scene name=\"Scene\" PosX=\"0.0\" PosY=\"0.0\" PosZ=\"0.0\" Pitch=\"0.0\" Roll=\"0.0\" Yaw=\"0.0\">\r\n"
                  "    <!-- Director Mode: %s -->\r\n"
                  "    <Group name=\"SceneRoot\">\r\n"
                  "      <CarRecording carid=\"player1\" RecordingFile=\"%s\" StartTime=\"%s\"\r\n"
                  "          IgnoreHeightDifferences=\"true\" NoCarPositioning=\"false\" ClearSystemUseFlag=\"true\" "
                  "ClearSystemUseFlagOnTerminate=\"true\"\r\n"
                  "          ShowDriver=\"true\" UseLOD0=\"%s\" UseAutoVistaMode=\"false\" BrakeTorque=\"0.05\" "
                  "UseAssists=\"false\"\r\n"
                  "          name=\"TakeCar\" PosX=\"%s\" PosY=\"%s\" PosZ=\"%s\" Pitch=\"0.0\" Roll=\"0.0\" Yaw=\"0.0\" />\r\n"
                  "    </Group>\r\n"
                  "  </Scene>\r\n"
                  "  <Timeline duration=\"%s\" looping=\"false\">\r\n"
                  "    <Track path=\"SceneRoot.TakeCar.IsPlaying\">\r\n"
                  "      <Key time=\"0.0\" value=\"true\" />\r\n"
                  "      <Key time=\"%s\" value=\"false\" />\r\n"
                  "    </Track>\r\n"
                  "  </Timeline>\r\n"
                  "</Cinematic>\r\n",
                  x.note ? x.note : "a take", x.recording, st, x.lod0 ? "true" : "false", sx, sy, sz, dd, ko);
    o += line;
}

void take_placeholder_xml(std::string& o) {
    o = kXmlHead;
    o += "<Cinematic name=\"DirectorModePlaceholder\">\r\n"
         "  <Scene name=\"Scene\" PosX=\"0.0\" PosY=\"0.0\" PosZ=\"0.0\" Pitch=\"0.0\" Roll=\"0.0\" Yaw=\"0.0\">\r\n"
         "    <!-- Director Mode: a placeholder until a take is played. -->\r\n"
         "    <Group name=\"SceneRoot\">\r\n"
         "    </Group>\r\n"
         "  </Scene>\r\n"
         "  <Timeline duration=\"1.0\" looping=\"false\">\r\n"
         "  </Timeline>\r\n"
         "</Cinematic>\r\n";
}

void take_placeholder_fcx(std::string& o) {
    RecSample ph{};
    ph.rows[0][0] = ph.rows[1][1] = ph.rows[2][2] = 1.0f;
    ph.redline = 1.0f;
    const RecBounds b = {RB_DEFAULTS, {-16000, -16000, -16000, 0}, {16000, 16000, 16000, 0}};
    uint8_t pk[2][21];
    take_encode(ph, b, pk[0]);
    std::memcpy(pk[1], pk[0], 21);
    const float t[2] = {0.0f, 0.2f};
    take_fcx(o, t, pk, 2, false);
}

// ---- a kept take as text (0.3.0; SPEC 27.6) --------------------------------------------------------------------------
// Everything a sample needs to be encoded again for whatever bounds the world has when it's played: the raw state as
// the recorder read it, floats written so they read back bit for bit (%.9g), the time from the take's first sample
// (%.17g). The game's own packet is kept as 42 hex digits where the game made it with the file's bounds ("-"
// otherwise: it is encoded again from the raw state then). The last line is a checksum (FNV-1a, 32 bits) of every
// byte above it, so a file cut short or changed by hand is refused rather than played.

namespace {

uint32_t fnv1a(const char* p, std::size_t n) {
    uint32_t h = 2166136261u;
    for (std::size_t i = 0; i < n; ++i) h = (h ^ static_cast<unsigned char>(p[i])) * 16777619u;
    return h;
}

void addf(std::string& o, const char* fmt, ...) DM_PRINTF(2, 3);
void addf(std::string& o, const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0) o.append(buf, static_cast<std::size_t>(n) < sizeof buf ? static_cast<std::size_t>(n) : sizeof buf - 1);
}

bool bounds_xz_same(const RecBounds& a, const RecBounds& b) {
    return a.kind == b.kind && a.min[0] == b.min[0] && a.min[2] == b.min[2] && a.max[0] == b.max[0] &&
           a.max[2] == b.max[2];
}

// The next number on the line; false at its end or at anything that isn't a finite number.
bool next_f(const char*& p, float& out) {
    char* end = nullptr;
    const float v = std::strtof(p, &end);
    if (end == p || !std::isfinite(v)) return false;
    out = v;
    p   = end;
    return true;
}
// The fourth number of the car's position and of its speed: Director Mode never uses it, and the game leaves anything
// there. Before 0.3.10 a kept take wrote it as it was, "-nan" in every sample of the take kept on 17 November, which
// next_f refused and the take was left out. So here a NaN or infinity (in any of the C library's spellings) reads as 0.
bool next_w(const char*& p, float& out) {
    if (next_f(p, out)) return true;
    while (*p == ' ') ++p;
    const char* q = p + (*p == '-' || *p == '+');
    const auto is = [q](const char* w) { return (q[0] | 0x20) == w[0] && (q[1] | 0x20) == w[1] && (q[2] | 0x20) == w[2]; };
    if (!is("nan") && !is("inf")) return false;
    while (*q && *q != ' ' && *q != '\r' && *q != '\n') ++q; // "-nan(ind)", "infinity"
    out = 0.0f;
    p   = q;
    return true;
}
float w_lane(float v) { return std::isfinite(v) ? v : 0.0f; } // 0.3.10: written as a number next_f reads
bool next_u8(const char*& p, uint8_t& out) {
    char* end = nullptr;
    const long v = std::strtol(p, &end, 10);
    if (end == p || v < 0 || v > 255) return false;
    out = static_cast<uint8_t>(v);
    p   = end;
    return true;
}
int hex_of(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

} // namespace

void take_text(std::string& o, int number, const char* kept, uint32_t map, const RecSample* s, int n) {
    o.clear();
    if (!s || n < 1) return;
    const RecBounds& b = s[0].b;
    addf(o, "; Director Mode's kept take %d: a drive of yours, as the car's place and controls five times a second. "
            "TAKES reads it when the game starts; hold X on it there to delete it.\r\n",
         number);
    addf(o, "Version=1\r\nKept=%.19s\r\nMap=%u\r\n", kept ? kept : "", map);
    addf(o, "Bounds=%d %.9g %.9g %.9g %.9g\r\n", b.kind, static_cast<double>(b.min[0]), static_cast<double>(b.min[2]),
         static_cast<double>(b.max[0]), static_cast<double>(b.max[2]));
    addf(o, "Count=%d\r\n", n);
    for (int i = 0; i < n; ++i) {
        const RecSample& x = s[i];
        addf(o, "S %.17g", x.t - s[0].t);
        for (int k = 0; k < 4; ++k) addf(o, " %.9g", static_cast<double>(k < 3 ? x.pos[k] : w_lane(x.pos[3])));
        for (const auto& row : x.rows)
            for (float v : row) addf(o, " %.9g", static_cast<double>(v));
        for (int k = 0; k < 4; ++k) addf(o, " %.9g", static_cast<double>(k < 3 ? x.vel[k] : w_lane(x.vel[3])));
        for (float v : x.in) addf(o, " %.9g", static_cast<double>(v));
        addf(o, " %u %u %.9g %.9g ", x.in17, x.gear, static_cast<double>(x.engine), static_cast<double>(x.redline));
        if (x.game_ok && bounds_xz_same(x.b, b))
            for (uint8_t c : x.game) addf(o, "%02X", c);
        else o += '-';
        o += "\r\n";
    }
    addf(o, "Checksum=%08X\r\n", fnv1a(o.data(), o.size()));
}

bool take_parse(const char* text, char* kept, uint32_t& map, RecSample* s, int max, int& n, const char*& why) {
    n       = 0;
    map     = 0;
    kept[0] = 0;
    why     = "it's empty";
    if (!text || !*text || !s) return false;
    const char* sum = std::strstr(text, "Checksum=");
    why             = "it has no checksum line (it was cut short)";
    if (!sum || (sum != text && sum[-1] != '\n')) return false;
    why = "its checksum doesn't match (it was changed, or cut short)";
    if (std::strtoul(sum + 9, nullptr, 16) != fnv1a(text, static_cast<std::size_t>(sum - text))) return false;
    RecBounds b{};
    int count = -1, version = -1, have = 0;
    bool got_bounds = false;
    for (const char* line = text; line < sum;) {
        const char* eol = std::strchr(line, '\n');
        if (!eol) eol = sum;
        if (!std::strncmp(line, "Version=", 8)) version = std::atoi(line + 8);
        else if (!std::strncmp(line, "Kept=", 5)) {
            int k = 0;
            for (const char* p = line + 5; p < eol && *p != '\r' && k < 19; ++p)
                if (*p >= 0x20 && *p < 0x7F) kept[k++] = *p;
            kept[k] = 0;
        } else if (!std::strncmp(line, "Map=", 4)) map = static_cast<uint32_t>(std::strtoul(line + 4, nullptr, 10));
        else if (!std::strncmp(line, "Bounds=", 7)) {
            const char* p = line + 7;
            char* end     = nullptr;
            b.kind        = static_cast<int>(std::strtol(p, &end, 10));
            p             = end;
            got_bounds    = end != line + 7 && next_f(p, b.min[0]) && next_f(p, b.min[2]) && next_f(p, b.max[0]) &&
                            next_f(p, b.max[2]);
            b.min[1] = -16000.0f, b.max[1] = 16000.0f; // Y is never read: the packet's own is fixed
        } else if (!std::strncmp(line, "Count=", 6)) count = std::atoi(line + 6);
        else if (line[0] == 'S' && line[1] == ' ') {
            why = "it holds more samples than a take can";
            if (have >= max) return false;
            why = "a sample's line can't be read";
            RecSample x{};
            const char* p = line + 2;
            char* end     = nullptr;
            x.t           = std::strtod(p, &end);
            if (end == p || !std::isfinite(x.t)) return false;
            p       = end;
            bool ok = true;
            for (int k = 0; k < 4; ++k) ok = ok && (k < 3 ? next_f(p, x.pos[k]) : next_w(p, x.pos[3]));
            for (auto& row : x.rows)
                for (float& v : row) ok = ok && next_f(p, v);
            for (int k = 0; k < 4; ++k) ok = ok && (k < 3 ? next_f(p, x.vel[k]) : next_w(p, x.vel[3]));
            for (float& v : x.in) ok = ok && next_f(p, v);
            ok = ok && next_u8(p, x.in17) && next_u8(p, x.gear) && next_f(p, x.engine) && next_f(p, x.redline);
            if (!ok) return false;
            while (*p == ' ') ++p;
            if (*p != '-') {
                for (int i = 0; i < 21; ++i) {
                    const int hi = hex_of(p[2 * i]), lo = hi < 0 ? -1 : hex_of(p[2 * i + 1]);
                    if (lo < 0) return false;
                    x.game[i] = static_cast<uint8_t>(hi * 16 + lo);
                }
                x.game_ok = true;
            }
            why = "its samples aren't in order of time";
            if (have ? !(x.t > s[have - 1].t) : x.t != 0.0) return false;
            s[have++] = x;
        }
        line = eol < sum ? eol + 1 : sum;
    }
    why = "it's of a version this Director Mode doesn't read";
    if (version != 1) return false;
    why = "its map isn't the mainland (542) or Storm Island (549)";
    if (map != kTrackMainland && map != kTrackStorm) return false;
    why = "its bounds line is missing or can't be read";
    if (!got_bounds) return false;
    why = "it doesn't hold the samples its count says (2 at least)";
    if (count != have || have < 2) return false;
    for (int i = 0; i < have; ++i) s[i].b = b;
    n   = have;
    why = nullptr;
    return true;
}

} // namespace dm
