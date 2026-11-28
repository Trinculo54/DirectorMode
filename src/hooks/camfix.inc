// Director Mode: C9, the camera fix: CMultiCam::SetActiveCamera 0x140FE5780 (a direct call, behind the override).
// Owner: spine (SPEC.txt sections 4.4 and 13.2). Included by ops.cpp, inside its anonymous namespace.
//
// The game sees LB+RB+X too, and its RB changes the car camera (B4; mechanics item 9). The tick keeps a ring of view
// 0's camera index for the last second (camfix_ring_step, one entry a tick with its real time), and on the first open
// tick the session asks for the index from before the chord's RB went down. SetActiveCamera puts it back behind the
// override, so nothing shows. Before the call, everything SetActiveCamera dereferences without a check is read first
// (CamProbe camera.md 3.5.1): the camera director's vtable; both indices 0..4 with non-null cameras in their entries;
// mc+0x1F0, +0x1E8 and +0x208 non-null; the index deque at mc+0x1B0 non-empty with a sane map; App, App+0x28 and its
// +0xC0 non-null; and never while photo mode's camera (16) or 12-14 is current.
//
// The index is back() of the std::deque<int> at mc+0x1B0 (map +0x1B8, map size +0x1C0, offset +0x1C8, size +0x1D0,
// four ints a block), read without the game's unchecked accessor (CamProbe cur_index).
//
// Off: [Off switches] CameraFix=0 or a failed check (C9-C9e, F5): the camera the chord's RB chose stays (logged).
// Off switch: g_camfix_on (a caught fault in SetActiveCamera turns it off). Manifest: C9. Replaced by: input capture
// (the chord never reaching the game).

constexpr uintptr_t VA_SETACTIVE = 0x140FE5780; // CMultiCam::SetActiveCamera(mc, int index) (C9)
constexpr uintptr_t VA_APP       = 0x14354F4F8; // App*: SetActiveCamera uses [App]+0x28 -> +0xC0 unchecked (F5, C9d)
constexpr std::size_t MC_LIST = 0x188, MC_DQ_MAP = 0x1B8, MC_DQ_MAPSIZE = 0x1C0, MC_DQ_OFF = 0x1C8, MC_DQ_SIZE = 0x1D0,
                      MC_TARGET = 0x1E8, MC_PLAYER = 0x1F0, MC_ACTIVE = 0x208;

bool g_camfix_on; // prepare: its checks passed and CameraFix=1

struct RingEntry {
    uint64_t ms;
    int index;
};
RingEntry g_ring[128]; // 2 s at 60 frames a second; entries older than 1 s are never asked for
int g_ring_head, g_ring_count;

// View 0's camera director now (forward: ops.cpp's chain).
void* view0_mc();

int cam_count(void* mc, char** begin) {
    void* b = nullptr;
    void* e = nullptr;
    if (!rd_at(mc, MC_LIST, b) || !rd_at(mc, MC_LIST + 8, e) || !b || e < b) return 0;
    const std::size_t bytes = static_cast<std::size_t>(static_cast<char*>(e) - static_cast<char*>(b));
    if (bytes % 0x40 || bytes / 0x40 > 64) return 0;
    if (begin) *begin = static_cast<char*>(b);
    return static_cast<int>(bytes / 0x40);
}
bool cam_object(void* mc, int i, void*& cam) {
    cam      = nullptr;
    char* b  = nullptr;
    const int n = cam_count(mc, &b);
    return i >= 0 && i < n && ptr_at(b + static_cast<std::size_t>(i) * 0x40, 0x30, cam);
}
// The current camera index: back() of the deque. False if it's empty or unreadable.
bool cur_index(void* mc, int& idx) {
    uint64_t off = 0, size = 0, mapsize = 0;
    void* map = nullptr;
    if (!mc || !rd_at(mc, MC_DQ_OFF, off) || !rd_at(mc, MC_DQ_SIZE, size) || !rd_at(mc, MC_DQ_MAP, map) ||
        !rd_at(mc, MC_DQ_MAPSIZE, mapsize))
        return false;
    if (!size || size > 4096 || !map || !mapsize || (mapsize & (mapsize - 1))) return false;
    const uint64_t k = off + size - 1;
    void* block      = nullptr;
    int v            = -1;
    if (!rd_at(map, static_cast<std::ptrdiff_t>(((k >> 2) & (mapsize - 1)) * 8), block) || !block ||
        !rd_at(block, static_cast<std::ptrdiff_t>((k & 3) * 4), v))
        return false;
    idx = v;
    return true;
}

// Each tick, from the tick detour, before the ledger: view 0's index now, with the time.
void camfix_ring_step() {
    int idx = -1;
    if (!cur_index(view0_mc(), idx)) idx = -1;
    g_ring[g_ring_head] = RingEntry{now_ms(), idx};
    g_ring_head         = (g_ring_head + 1) % 128;
    if (g_ring_count < 128) ++g_ring_count;
}

// Why switching `mc` to camera `want` isn't safe now (nullptr: it is). camera.md 3.5.1.
const char* camfix_unsafe(void* mc, int want, int cur, char* buf, std::size_t n) {
    if (!mc) return "there's no camera director";
    if (!vtable_is(mc, VT_FMULTICAM) && !vtable_is(mc, VT_CMULTICAM)) return "the camera director isn't one it knows";
    if (cur == 16 || (cur >= 12 && cur <= 14)) return "photo mode's camera is current";
    if (want < 0 || want > 4 || cur < 0 || cur > 4) {
        std::snprintf(buf, n, "camera %d or %d isn't one of the car cameras 0 to 4", cur, want);
        return buf;
    }
    void* cam = nullptr;
    if (!cam_object(mc, want, cam) || !cam_object(mc, cur, cam)) return "the game's camera list is short";
    void* p = nullptr;
    if (!ptr_at(mc, MC_PLAYER, p)) return "the camera director has no player link (+0x1F0 is empty)";
    if (!ptr_at(mc, MC_TARGET, p)) return "the camera director has no target car (+0x1E8 is empty)";
    if (!ptr_at(mc, MC_ACTIVE, p)) return "the camera director has no active camera";
    void* a = nullptr;
    void* b = nullptr;
    void* r = nullptr;
    if (!ptr_at(VA<void>(VA_APP), 0, a) || !ptr_at(a, 0x28, b) || !ptr_at(b, 0xC0, r))
        return "the renderer's camera link isn't there";
    return nullptr;
}

using SetActiveFn = void (*)(void* mc, int index);
struct SetCall {
    void* mc;
    int index;
};
void set_active_body(void* c) {
    auto* a = static_cast<SetCall*>(c);
    reinterpret_cast<SetActiveFn>(VA<void>(VA_SETACTIVE))(a->mc, a->index);
}
