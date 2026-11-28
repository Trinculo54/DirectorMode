// Director Mode: C15, focus and aperture: the renderer's own depth-of-field override (plain writes: no hook and no
// call into the game). Owner: spine (SPEC.txt section 26; _scratch\director\dof\DOF.txt sections 1.4 and 3.1).
// Included by ops.cpp, inside its anonymous namespace, after camera.inc (g_pose) and camfix.inc (VA_APP).
//
// The game has a real-time depth of field, a post-process pass its cinematics use. Whether it is drawn is decided
// once per view per frame on the render thread (0x140FA5E3A..0x140FA5E80), from four fields of the render thread
// object rt = [[0x14354F4F8]+0x28] (CRenderThread, built once), among others:
//   rt+0x590  u8     forced on: the game's own "enabledof" start-up option, copied in once (L15); 0 unless asked for
//   rt+0x5AE  u8     the override: use the two values below instead of the active camera's
//   rt+0x5B0  float  the override's focus distance, metres
//   rt+0x5B4  float  the override's aperture, an f-number
// Nothing in the retail game writes the last three after the block's constructor (L11-L13: 0, 1.0, 1.0). With both
// bytes 1 the pass is drawn with Director Mode's focus and aperture, and its focal length comes from the view's
// field of view on a 24 mm-high frame (L9, L17), which is the zoom the camera override already writes.
//
// HOLD_FOCUS's take saves the four values and writes its own each tick: the two floats first, the two bytes last, so
// the render thread never meets the override on with the built values. Its give-back writes the four saved values,
// the bytes first; they are the same four stores from any state and on any thread, so the watchdog may make them.
// The take is refused, with one line saying why, when the render thread object isn't the class this build knows, the
// values round the four aren't as the constructor builds them (the fingerprint), rt+0x590 is neither 0 nor 1, or the
// override is in use already (rt+0x5AE set, or its two floats not 1.0).
//
// Off: [Off switches] Focus=0, or a failed check (L1-L19): LENS's FOCUS and APERTURE rows are grey. Manifest: C15.
// Replaced by: a camera and post-effects service of the platform's.

constexpr uintptr_t VT_RENDERTHREAD = 0x142C65028; // CRenderThread (L18, L19)
constexpr std::size_t RT_DOF = 0x590;              // the depth-of-field part of the block at rt+0x3A0 (L14)
// Inside it (L11-L13 build it; L2-L5 read it):
constexpr std::size_t DOF_FORCED = 0x00, DOF_SWITCHES = 0x1C, DOF_OVERRIDE = 0x1E, DOF_FOCUS = 0x20, DOF_APERTURE = 0x24,
                      DOF_TAIL = 0x28, DOF_LEN = 0x2C;

struct FocusBlob { // HOLD_FOCUS's record: the four values as they were
    uint8_t forced, override_on;
    float focus, aperture;
};
static_assert(sizeof(FocusBlob) <= sizeof(Record::blob), "the focus snapshot fits a record");

uint64_t g_focus_trace_ms; // Trace=1: when the status line was last written

void* render_thread() {
    void* app = nullptr;
    void* rt  = nullptr;
    if (!ptr_at(VA<void>(VA_APP), 0, app) || !ptr_at(app, 0x28, rt) || !vtable_is(rt, VT_RENDERTHREAD)) return nullptr;
    return rt;
}

struct DofBlock {
    FocusBlob v;   // the four values now
    bool as_built; // the fingerprint: everything round them is what the constructor wrote
};
bool read_dof(void* rt, DofBlock& d) {
    unsigned char b[DOF_LEN];
    if (!rt || !read_ok(static_cast<char*>(rt) + RT_DOF, b, sizeof b)) return false;
    static const float kBuilt[6] = {1.0f, 2.0f, 30.0f, 0.1f, 50.0f, 1.0f}; // +0x04..+0x1B (rt+0x594..+0x5AB)
    static const float kTail     = 0.04f;                                  // +0x28 (rt+0x5B8)
    d.v.forced      = b[DOF_FORCED];
    d.v.override_on = b[DOF_OVERRIDE];
    std::memcpy(&d.v.focus, b + DOF_FOCUS, 4);
    std::memcpy(&d.v.aperture, b + DOF_APERTURE, 4);
    d.as_built = std::memcmp(b + 0x04, kBuilt, sizeof kBuilt) == 0 && b[DOF_SWITCHES] == 1 && b[DOF_SWITCHES + 1] == 1 &&
                 std::memcmp(b + DOF_TAIL, &kTail, 4) == 0;
    return true;
}

// The focal length the game's depth of field works with: the field of view the camera override writes this frame.
double focus_mm() { return g_pose.valid && g_pose.fov > 0 ? mm_from_fov(g_pose.fov) : kNormalMm; }

Op take_focus(const Take& t, Record& r) {
    void* rt = render_thread();
    DofBlock d{};
    if (!rt || !read_dof(rt, d)) {
        if (!t.again)
            log_line("Focus and aperture can't be used: the game's render thread object isn't there, or isn't the one "
                     "this build knows.");
        return OP_GONE;
    }
    if (!t.again) {
        if (!d.as_built || d.v.forced > 1) {
            log_line("Focus and aperture can't be used: the game's depth-of-field settings aren't as its code builds "
                     "them (forced %u).",
                     d.v.forced);
            return OP_REFUSED;
        }
        if (d.v.override_on != 0 || !same(d.v.focus, 1.0f) || !same(d.v.aperture, 1.0f)) {
            log_line("Focus and aperture can't be used: something else is using the game's depth-of-field override "
                     "(override %u, focus %.2f, aperture %.2f).",
                     d.v.override_on, d.v.focus, d.v.aperture);
            return OP_REFUSED;
        }
        std::memcpy(r.blob, &d.v, sizeof d.v);
        r.obj = rt;
        if (settings().trace)
            log_own("Focus trace: taking the game's depth of field at 0x%llX: it had forced %u, override %u, focus "
                    "%.2f, aperture %.2f.",
                    static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(rt)), d.v.forced, d.v.override_on,
                    d.v.focus, d.v.aperture);
    } else if (r.obj != rt) return OP_GONE;
    const double mm      = focus_mm();
    const float focus    = static_cast<float>(focus_written(t.value, mm));
    const float aperture = static_cast<float>(aperture_written(t.aperture));
    r.wrote              = focus;
    r.prev               = aperture;
    // The two floats first, the two bytes last: the render thread never meets the override on with the built 1.0s.
    const bool ok = wr_at(rt, RT_DOF + DOF_FOCUS, focus) && wr_at(rt, RT_DOF + DOF_APERTURE, aperture) &&
                    wr_at(rt, RT_DOF + DOF_OVERRIDE, static_cast<uint8_t>(1)) &&
                    wr_at(rt, RT_DOF + DOF_FORCED, static_cast<uint8_t>(1));
    if (settings().trace) {
        const uint64_t now = now_ms();
        if (!t.again || now - g_focus_trace_ms >= 1000) {
            g_focus_trace_ms = now;
            DofBlock n{};
            read_dof(rt, n);
            log_own("Focus trace: the game holds forced %u, override %u, focus %.2f m, f/%.2f; asked for %.2f m and "
                    "f/%.2f at %.0f mm.",
                    n.v.forced, n.v.override_on, n.v.focus, n.v.aperture, t.value, t.aperture, mm);
        }
    }
    return ok ? OP_OK : OP_PARTIAL;
}

// Any thread: guarded reads and four plain stores, the two bytes first (the pass is the game's own again before the
// built values go back).
Op give_focus(Record& r) {
    void* rt = render_thread();
    if (!rt || rt != r.obj) return OP_GONE;
    FocusBlob s{};
    std::memcpy(&s, r.blob, sizeof s);
    const bool ok = wr_at(rt, RT_DOF + DOF_OVERRIDE, s.override_on) && wr_at(rt, RT_DOF + DOF_FORCED, s.forced) &&
                    wr_at(rt, RT_DOF + DOF_FOCUS, s.focus) && wr_at(rt, RT_DOF + DOF_APERTURE, s.aperture);
    if (settings().trace) {
        DofBlock n{};
        read_dof(rt, n);
        log_own("Focus trace: put back: the game holds forced %u, override %u, focus %.2f, aperture %.2f%s.", n.v.forced,
                n.v.override_on, n.v.focus, n.v.aperture, ok ? "" : " (a write failed: it is tried again)");
    }
    return ok ? OP_OK : OP_FAILED;
}
