// Director Mode: the guarded readers every read of game memory goes through (SPEC.txt section 2), from CamProbe
// (camprobe.cpp 107-150) and restore\src\game_ops_real.inc. Owner: spine. Included inside the anonymous namespace of
// ops.cpp and gate.cpp; each has its own copy and its own g_base, set once the game's code is ready.
//
// No plain dereference of game memory anywhere: every load is a call to a copy routine through a volatile pointer,
// inside read_ok's __try, so clang can't lift it out of the guarded region (clang's SEH covers only calls inside the __try).
// The __try helpers hold no objects with destructors (WreckingBall 630cbea).

char* g_base = nullptr; // where the game is mapped once its code is ready: 0x140000000 on Windows, elsewhere under
                        // Proton or Wine (1.0; D4 refused that before)
constexpr uintptr_t kImageSize = 0x3A18000; // SizeOfImage of the 24 Nov 2015 build

template <class T = char> T* G(uintptr_t rva) { return reinterpret_cast<T*>(g_base + rva); }
// A full address as linked (0x14...) to this run's mapping.
template <class T = char> T* VA(uintptr_t va) { return reinterpret_cast<T*>(g_base + (va - 0x140000000ull)); }
// How far this mapping is from 0x140000000: what the loader added to every pointer stored in the image (vtable slots,
// vtable[-1]); code is rip-relative and doesn't change. 0 on Windows.
[[maybe_unused]] uintptr_t base_delta() { return reinterpret_cast<uintptr_t>(g_base) - 0x140000000ull; }

void* (*volatile g_copy)(void*, const void*, std::size_t) = std::memcpy;

[[maybe_unused]] __attribute__((noinline)) bool read_ok(const void* p, void* out, std::size_t n) {
    if (!p) return false;
    __try {
        g_copy(out, p, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
[[maybe_unused]] __attribute__((noinline)) bool write_ok(void* p, const void* in, std::size_t n) {
    if (!p) return false;
    __try {
        g_copy(p, in, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
template <class T> bool rd(const void* p, T& out) { return read_ok(p, &out, sizeof out); }
template <class T> bool rd_at(const void* p, std::ptrdiff_t off, T& out) {
    return p && read_ok(static_cast<const char*>(p) + off, &out, sizeof out);
}
template <class T> bool wr_at(void* p, std::ptrdiff_t off, const T& v) {
    return p && write_ok(static_cast<char*>(p) + off, &v, sizeof v);
}
[[maybe_unused]] bool ptr_at(const void* p, std::ptrdiff_t off, void*& out) {
    out = nullptr;
    return rd_at(p, off, out) && out;
}
[[maybe_unused]] bool vtable_is(const void* obj, uintptr_t va) {
    const void* vt = nullptr;
    return obj && rd(obj, vt) && vt == VA<void>(va);
}
[[maybe_unused]] const void* vtable_of(const void* obj) {
    const void* vt = nullptr;
    if (!obj || !rd(obj, vt)) return nullptr;
    return vt;
}
[[maybe_unused]] bool in_image(const void* p) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p), b = reinterpret_cast<uintptr_t>(g_base);
    return g_base && a >= b && a < b + kImageSize;
}
[[maybe_unused]] bool same(float a, float b) { return std::memcmp(&a, &b, sizeof a) == 0; } // the stores are exact: compare bits

// "Camera::CCamFollow" from an object's vtable (MSVC RTTI: vtable[-1] -> CompleteObjectLocator -> TypeDescriptor),
// every read inside the exe image (CamProbe mod_camera.inc class_name). "?" if it can't be read.
[[maybe_unused]] void class_name_of_vt(const void* vt, char* out, std::size_t n) {
    std::snprintf(out, n, "?");
    void* col   = nullptr;
    uint32_t td = 0;
    if (!vt || !in_image(vt) || !rd(static_cast<const char*>(vt) - 8, col) || !in_image(col) || !rd_at(col, 12, td) ||
        td >= kImageSize)
        return;
    char raw[96] = {};
    if (!read_ok(g_base + td + 16, raw, sizeof raw - 1)) return;
    raw[sizeof raw - 1] = 0;
    if (std::strncmp(raw, ".?AV", 4) != 0 && std::strncmp(raw, ".?AU", 4) != 0) return;
    // ".?AVCCamFree@Camera@@" -> "Camera::CCamFree": the parts come innermost first.
    const char* parts[4];
    int lens[4], np = 0;
    for (const char* s = raw + 4; *s && *s != '@' && np < 4;) {
        const char* at = std::strchr(s, '@');
        if (!at) break;
        parts[np]  = s;
        lens[np++] = static_cast<int>(at - s);
        s          = at + 1;
    }
    if (!np) return;
    std::size_t k = 0;
    out[0]        = 0;
    for (int i = np - 1; i >= 0 && k + 2 < n; --i)
        k += static_cast<std::size_t>(std::snprintf(out + k, n - k, "%s%.*s", i == np - 1 ? "" : "::", lens[i], parts[i]));
    for (std::size_t i = 0; out[i]; ++i)
        if (out[i] < 0x20 || out[i] > 0x7E) out[i] = '?';
}

// The world's modules (CamProbe timeworld.md 3.7, mod_timeworld.inc tw_find_modules): walk World+0xF8's list for the
// first object with each vtable in `vts`. False if there's no world; a module that isn't there is null.
constexpr uintptr_t VA_WM_PTR = 0x1434C0F40; // EntityModel::WorldManager* (R5a reads it)
constexpr uintptr_t VT_WM     = 0x142CD1F20; // EntityModel::WorldManager
[[maybe_unused]] bool find_modules(const uintptr_t* vts, int count, void** out) {
    for (int k = 0; k < count; ++k) out[k] = nullptr;
    void* wm    = nullptr;
    void* world = nullptr;
    void* head  = nullptr;
    void* node  = nullptr;
    if (!ptr_at(VA<void>(VA_WM_PTR), 0, wm) || !vtable_is(wm, VT_WM) || !ptr_at(wm, 0x8, world) ||
        !ptr_at(world, 0xF8, head) || !ptr_at(head, 0x0, node))
        return false;
    for (int i = 0; i < 512 && node && node != head; ++i) {
        uint64_t used  = 0;
        void* e        = nullptr;
        void* holder   = nullptr;
        void* obj      = nullptr;
        const void* vt = nullptr;
        if (rd_at(node, 0x20, used) && used && ptr_at(node, 0x18, e) && ptr_at(e, 0x0, holder) &&
            ptr_at(holder, 0x10, obj) && rd(obj, vt))
            for (int k = 0; k < count; ++k)
                if (!out[k] && vt == VA<void>(vts[k])) out[k] = obj;
        void* next = nullptr;
        if (!ptr_at(node, 0x0, next)) break;
        node = next;
    }
    return true;
}

// The site table's reader for the mod: guarded, at the row's full address in this run's mapping.
[[maybe_unused]] bool site_read_guarded(const void* p, void* out, std::size_t n) {
    return read_ok(VA<char>(reinterpret_cast<uintptr_t>(p)), out, n);
}
