#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dwmapi.h>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#include <vector>
#include <string>
#include <unordered_map>
#include <atomic>
#include <thread>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <algorithm>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dwmapi.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

// ===========================================================================
// OFFSETS — OB56 V7A
// ===========================================================================
namespace off {
    using u32 = uint32_t;
    inline constexpr u32 InitBase             = 0x0A3E6EF4;
    inline constexpr u32 StaticClass          = 0x5C;
    inline constexpr u32 CurrentGame          = 0x0;
    inline constexpr u32 CurrentMatch         = 0x50;
    inline constexpr u32 LocalPlayer          = 0x94;
    inline constexpr u32 DictionaryPlayers    = 0xC8;
    inline constexpr u32 DictionaryCount      = 0x10;
    inline constexpr u32 DictionaryEntries    = 0xC;
    inline constexpr u32 PlayerIsDead         = 0x50;
    inline constexpr u32 Bone_Root            = 0x4F0;
    inline constexpr u32 Bone_Head            = 0x4DC;

    inline constexpr const char* kSniperScopeSig =
        "00 70 A0 E1 A4 00 90 E5 00 00 50 E3 3C 01 00 0A "
        "10 8A 90 ED 40 8A B5 EE 10 FA F1 EE 4C 01 00 0A";
    inline constexpr uint32_t kSniperScopePatchWord  = 0x0EB48A00u;
    inline constexpr uint32_t kSniperScopeBranchWord = 0x0A00014Cu;
    inline constexpr size_t   kSniperScopeTailOff    = 28;
}

// ===========================================================================
// PROCESS
// ===========================================================================
struct Proc {
    HANDLE h = nullptr; DWORD pid = 0;

    static DWORD find_pid(const wchar_t* n) {
        HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (s == INVALID_HANDLE_VALUE) return 0;
        PROCESSENTRY32W pe{}; pe.dwSize = sizeof(pe);
        DWORD out = 0;
        if (Process32FirstW(s, &pe)) do {
            if (_wcsicmp(pe.szExeFile, n) == 0) { out = pe.th32ProcessID; break; }
        } while (Process32NextW(s, &pe));
        CloseHandle(s); return out;
    }

    bool attach(const wchar_t* exe) {
        detach();
        pid = find_pid(exe);
        if (!pid) return false;
        h = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
        return h != nullptr;
    }
    void detach() { if (h) CloseHandle(h); h = nullptr; pid = 0; }
    bool alive() const {
        if (!h) return false;
        DWORD c = 0; return GetExitCodeProcess(h, &c) && c == STILL_ACTIVE;
    }
    template<typename T> bool read(uintptr_t a, T& v) const {
        if (!h || !a) return false;
        SIZE_T n = 0;
        return ReadProcessMemory(h, (LPCVOID)a, &v, sizeof(T), &n) && n == sizeof(T);
    }
    template<typename T> bool write(uintptr_t a, T v) const {
        if (!h || !a) return false;
        SIZE_T n = 0;
        return WriteProcessMemory(h, (LPVOID)a, &v, sizeof(T), &n) && n == sizeof(T);
    }
};

// ===========================================================================
// AOB
// ===========================================================================
struct AOB { std::vector<uint8_t> b; std::string m; };
static AOB parse_aob(const char* s) {
    AOB a; const char* p = s;
    while (*p) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        if (p[0] == '?' && p[1] == '?') { a.b.push_back(0); a.m.push_back('?'); p += 2; }
        else { char t[3] = { p[0], p[1], 0 }; a.b.push_back((uint8_t)strtoul(t, nullptr, 16)); a.m.push_back('x'); p += 2; }
    }
    return a;
}
static bool scan_buf(const uint8_t* b, size_t n, const AOB& a, size_t& hit) {
    if (a.b.empty() || n < a.b.size()) return false;
    const size_t k = a.b.size();
    for (size_t i = 0; i + k <= n; ++i) {
        bool ok = true;
        for (size_t j = 0; j < k; ++j) {
            if (a.m[j] == '?') continue;
            if (b[i + j] != a.b[j]) { ok = false; break; }
        }
        if (ok) { hit = i; return true; }
    }
    return false;
}
static uintptr_t aob_scan(const Proc& p, uintptr_t lo, uintptr_t hi, const AOB& a, size_t chunk = 4u << 20) {
    if (!p.h || !lo || hi <= lo) return 0;
    const size_t k = a.b.size();
    std::vector<uint8_t> buf(chunk + k), carry;
    for (uintptr_t addr = lo; addr < hi; addr += chunk) {
        SIZE_T want = (SIZE_T)std::min<size_t>(chunk, (size_t)(hi - addr));
        SIZE_T got = 0;
        if (!ReadProcessMemory(p.h, (LPCVOID)addr, buf.data() + carry.size(), want, &got)) { carry.clear(); continue; }
        if (!got) { carry.clear(); continue; }
        size_t total = got + carry.size(), hit = 0;
        if (scan_buf(buf.data(), total, a, hit)) return addr - (uintptr_t)carry.size() + hit;
        size_t keep = std::min(k - 1, total);
        carry.assign(buf.data() + total - keep, buf.data() + total);
    }
    return 0;
}

// ===========================================================================
// GAME
// ===========================================================================
struct Vector3 { float X, Y, Z; };
struct Quat    { float x, y, z, w; };

static uintptr_t find_so_base(const Proc& p) {
    SYSTEM_INFO si{}; GetSystemInfo(&si);
    uintptr_t a = (uintptr_t)si.lpMinimumApplicationAddress;
    uintptr_t end = (uintptr_t)si.lpMaximumApplicationAddress;
    uintptr_t best = 0; size_t bestSpan = 0;
    while (a < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQueryEx(p.h, (LPCVOID)a, &mbi, sizeof(mbi))) break;
        uintptr_t b = (uintptr_t)mbi.BaseAddress;
        size_t span = mbi.RegionSize; if (!span) break;
        bool ok = mbi.State == MEM_COMMIT && !(mbi.Protect & PAGE_GUARD) && !(mbi.Protect & PAGE_NOACCESS);
        if (ok && span >= 0x1000) {
            uint8_t hdr[64]{}; SIZE_T got = 0;
            if (ReadProcessMemory(p.h, (LPCVOID)b, hdr, 64, &got) && got >= 20 &&
                hdr[0] == 0x7F && hdr[1] == 'E' && hdr[2] == 'L' && hdr[3] == 'F') {
                uint16_t em = (uint16_t)(hdr[18] | (hdr[19] << 8));
                if (em == 40 || em == 183) { if (span > bestSpan) { bestSpan = span; best = b; } }
            }
        }
        a = b + span;
    }
    return best;
}

static uintptr_t resolve_local(const Proc& p, uintptr_t soBase) {
    if (!soBase) return 0;
    uintptr_t a = 0, b = 0, c = 0, d = 0, e = 0;
    if (!p.read(soBase + off::InitBase, a) || a < 0x10000) return 0;
    if (!p.read(a + off::StaticClass, b) || b < 0x10000) return 0;
    if (!p.read(b + off::CurrentGame, c) || c < 0x10000) return 0;
    if (!p.read(c + off::CurrentMatch, d) || d < 0x10000) return 0;
    if (!p.read(d + off::LocalPlayer, e) || e < 0x10000) return 0;
    return e;
}

static uintptr_t root_matrix(const Proc& p, uintptr_t ent) {
    uintptr_t r = 0, t = 0, o = 0, m = 0;
    if (!p.read(ent + off::Bone_Root, r) || r < 0x10000) return 0;
    if (!p.read(r + 0x8, t) || t < 0x10000) return 0;
    if (!p.read(t + 0x8, o) || o < 0x10000) return 0;
    if (!p.read(o + 0x1C, m) || m < 0x10000) return 0;
    return m;
}

// ===========================================================================
// STATE
// ===========================================================================
static ID3D11Device*           g_dev = nullptr;
static ID3D11DeviceContext*    g_ctx = nullptr;
static IDXGISwapChain*         g_swap = nullptr;
static ID3D11RenderTargetView* g_rtv = nullptr;
static HWND                    g_hwnd = nullptr;
static bool                    g_clickthrough = true;
static bool                    g_open = true;

static Proc      g_proc;
static uintptr_t g_soBase = 0;
static uintptr_t g_local = 0;

static bool      g_scope_armed = false;
static uintptr_t g_scope_site = 0;
static AOB       g_scope_aob;
static bool      g_scope_aob_ready = false;

static std::atomic<bool> g_spin_enabled{ false };
static std::atomic<bool> g_spin_running{ false };
static std::thread       g_spin_thread;

struct Toggle {
    const char* key; const char* label; const char* desc;
    int hotkey; const char* kind;
};
static Toggle g_toggles[] = {
    { "aim.visible",  "AIM VISIBLE",    "silent lock on visible",  VK_F1,  "not_bound" },
    { "aim.silent",   "AIM SILENT",     "no flick, no trace",      VK_F2,  "not_bound" },
    { "aim.scope",    "SNIPER SCOPE",   "aob patch scope term",    VK_F3,  "scope"     },
    { "move.nograv",  "NO GRAVITY FLY", "no-gravity + flight",     VK_F4,  "not_bound" },
    { "move.pull",    "PULL ENEMIES",   "magnetic head drag",      VK_F5,  "not_bound" },
    { "move.speed",   "SPEED LITE",     "dash-by-joystick",        VK_F6,  "not_bound" },
    { "combat.spin",  "SPIN BOT",       "yaw spin",                VK_F7,  "spin"      },
    { "combat.tpmark","TELEPORT MARK",  "jump to marked coord",    VK_F8,  "not_bound" },
    { "combat.base",  "TELEPORT BASE",  "base location toggle",    VK_F9,  "not_bound" },
    { "combat.map",   "TELEPORT MAP",   "map layer teleport",      VK_F10, "not_bound" },
    { "combat.tilt",  "ENEMY TILT",     "tilt enemy camera",       0,      "not_bound" },
    { "net.freeze",   "FREEZE LAG",     "inbound packet hold",     0,      "not_bound" },
    { "net.ghost",    "GHOST LAG",      "outbound packet hold",    0,      "not_bound" },
    { "vis.esp",      "ALL ESP LINE",   "line ESP per entity",     0,      "not_bound" },
};
static const int kToggleCount = IM_ARRAYSIZE(g_toggles);
static std::unordered_map<std::string, int>  g_hotkeys;
static std::unordered_map<std::string, bool> g_state;
static const char* g_binding = nullptr;
static ImVec4 g_accent{ 0.05f, 0.70f, 0.95f, 1.0f };

// ===========================================================================
// WORKERS
// ===========================================================================
static void spin_worker() {
    float angle = 0.0f;
    while (g_spin_running.load()) {
        if (!g_spin_enabled.load() || !g_proc.alive() || !g_local) { Sleep(80); continue; }
        uintptr_t m = root_matrix(g_proc, g_local);
        if (!m) { Sleep(50); continue; }
        angle += 720.0f * 0.016f;
        if (angle >= 360.0f) angle -= 360.0f;
        float half = angle * 0.5f * 0.01745329f;
        Quat q{ 0.0f, sinf(half), 0.0f, cosf(half) };
        for (int i = 0; i < 8; ++i) g_proc.write<Quat>(m + 0x70, q);
        Sleep(16);
    }
}

static void scope_scan() {
    if (!g_proc.alive()) return;
    if (!g_scope_aob_ready) { g_scope_aob = parse_aob(off::kSniperScopeSig); g_scope_aob_ready = true; }
    SYSTEM_INFO si{}; GetSystemInfo(&si);
    uintptr_t a = (uintptr_t)si.lpMinimumApplicationAddress;
    uintptr_t end = (uintptr_t)si.lpMaximumApplicationAddress;
    while (a < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQueryEx(g_proc.h, (LPCVOID)a, &mbi, sizeof(mbi))) break;
        uintptr_t b = (uintptr_t)mbi.BaseAddress;
        size_t span = mbi.RegionSize; if (!span) break;
        bool ok = mbi.State == MEM_COMMIT && !(mbi.Protect & PAGE_GUARD) && !(mbi.Protect & PAGE_NOACCESS);
        if (ok && span >= 0x1000) {
            uintptr_t hit = aob_scan(g_proc, b, b + span, g_scope_aob);
            if (hit) { g_scope_site = hit; return; }
        }
        a = b + span;
    }
}

static void scope_apply(bool on) {
    if (!g_scope_site) return;
    uintptr_t wa = g_scope_site + off::kSniperScopeTailOff;
    if (on) g_proc.write<uint32_t>(wa, off::kSniperScopePatchWord);
    else {
        uint32_t cur = 0;
        if (g_proc.read(wa, cur) && cur == off::kSniperScopePatchWord)
            g_proc.write<uint32_t>(wa, off::kSniperScopeBranchWord);
    }
}

static void scope_tick() {
    if (!g_scope_armed) return;
    if (!g_scope_site) { scope_scan(); return; }
    uintptr_t wa = g_scope_site + off::kSniperScopeTailOff;
    uint32_t cur = 0;
    if (g_proc.read(wa, cur) && cur != off::kSniperScopePatchWord)
        g_proc.write<uint32_t>(wa, off::kSniperScopePatchWord);
}

static void set_toggle(Toggle& t, bool v) {
    g_state[t.key] = v;
    std::string k(t.kind);
    if (k == "spin")  { g_spin_enabled.store(v); return; }
    if (k == "scope") {
        g_scope_armed = v;
        if (v && !g_scope_site) scope_scan();
        if (!v) scope_apply(false);
        return;
    }
}

static void poll_hotkeys() {
    if (g_binding) {
        for (int vk = 0x08; vk <= 0xFE; ++vk) {
            if (vk == VK_ESCAPE) { g_binding = nullptr; return; }
            if (GetAsyncKeyState(vk) & 1) { g_hotkeys[g_binding] = vk; g_binding = nullptr; return; }
        }
        return;
    }
    for (int i = 0; i < kToggleCount; ++i) {
        Toggle& t = g_toggles[i];
        int vk = g_hotkeys.count(t.key) ? g_hotkeys[t.key] : t.hotkey;
        if (vk <= 0) continue;
        if (GetAsyncKeyState(vk) & 1) set_toggle(t, !g_state[t.key]);
    }
}

// ===========================================================================
// OVERLAY
// ===========================================================================
static bool create_device(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    D3D_FEATURE_LEVEL lvl;
    if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        0, nullptr, 0, D3D11_SDK_VERSION, &sd, &g_swap, &g_dev, &lvl, &g_ctx))) return false;
    ID3D11Texture2D* back = nullptr;
    g_swap->GetBuffer(0, IID_PPV_ARGS(&back));
    g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release(); return true;
}
static void set_clickthrough(bool on) {
    if (on == g_clickthrough) return;
    g_clickthrough = on;
    LONG_PTR ex = GetWindowLongPtrW(g_hwnd, GWL_EXSTYLE);
    if (on) ex |= WS_EX_TRANSPARENT | WS_EX_LAYERED; else ex &= ~WS_EX_TRANSPARENT;
    SetWindowLongPtrW(g_hwnd, GWL_EXSTYLE, ex);
}
static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (ImGui_ImplWin32_WndProcHandler(h, m, w, l)) return true;
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(h, m, w, l);
}

static void apply_style() {
    ImGui::StyleColorsDark();
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 12; s.FrameRounding = 7; s.GrabRounding = 7; s.PopupRounding = 7;
    s.ScrollbarRounding = 7; s.WindowBorderSize = 0; s.FrameBorderSize = 0;
    s.WindowPadding = ImVec2(18, 18); s.FramePadding = ImVec2(12, 9);
    s.ItemSpacing = ImVec2(12, 11); s.WindowTitleAlign = ImVec2(0, 0.5f);
    auto& c = s.Colors;
    c[ImGuiCol_WindowBg]       = ImVec4(0.055f, 0.065f, 0.085f, 0.97f);
    c[ImGuiCol_ChildBg]        = ImVec4(0.075f, 0.090f, 0.115f, 1.00f);
    c[ImGuiCol_FrameBg]        = ImVec4(0.115f, 0.135f, 0.170f, 1.00f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.150f, 0.175f, 0.220f, 1.00f);
    c[ImGuiCol_CheckMark]      = g_accent;
    c[ImGuiCol_Button]         = ImVec4(0.130f, 0.150f, 0.195f, 1.00f);
    c[ImGuiCol_ButtonHovered]  = ImVec4(g_accent.x, g_accent.y, g_accent.z, 0.90f);
    c[ImGuiCol_ButtonActive]   = g_accent;
    c[ImGuiCol_Header]         = ImVec4(0.115f, 0.135f, 0.175f, 1.00f);
    c[ImGuiCol_HeaderHovered]  = ImVec4(g_accent.x, g_accent.y, g_accent.z, 0.35f);
    c[ImGuiCol_Separator]      = ImVec4(0.180f, 0.200f, 0.245f, 1.00f);
    c[ImGuiCol_Text]           = ImVec4(0.900f, 0.920f, 0.950f, 1.00f);
    c[ImGuiCol_TextDisabled]   = ImVec4(0.430f, 0.470f, 0.540f, 1.00f);
}

static std::string hk_label(int vk) {
    if (vk >= VK_F1 && vk <= VK_F12) return "F" + std::to_string(vk - VK_F1 + 1);
    if (vk >= 'A' && vk <= 'Z') return std::string(1, (char)vk);
    if (vk >= '0' && vk <= '9') return std::string(1, (char)vk);
    char b[16]; snprintf(b, sizeof(b), "0x%02X", vk); return b;
}

static void draw_header() {
    ImGui::PushStyleColor(ImGuiCol_Text, g_accent);
    ImGui::SetWindowFontScale(1.4f);
    ImGui::TextUnformatted("RAVZIX CHEATS");
    ImGui::SetWindowFontScale(1.0f);
    ImGui::PopStyleColor();

    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.48f, 0.56f, 1.0f));
    ImGui::Text("  //  OB56 V7A");
    ImGui::PopStyleColor();

    ImGui::SameLine(ImGui::GetWindowWidth() - 250);
    const bool live = g_proc.alive() && g_local != 0;
    ImVec4 col = live ? ImVec4(0.35f, 0.85f, 0.55f, 1) : ImVec4(0.90f, 0.35f, 0.35f, 1);
    ImGui::PushStyleColor(ImGuiCol_Text, col);
    if (!g_proc.alive()) ImGui::TextUnformatted("● no emulator");
    else if (!g_soBase) ImGui::TextUnformatted("● scanning .so");
    else if (!g_local)  ImGui::TextUnformatted("● waiting match");
    else                ImGui::TextUnformatted("● in match");
    ImGui::PopStyleColor();

    ImGui::Separator();
    ImGui::Spacing();
}

static void draw_row(Toggle& t) {
    ImGui::PushID(t.key);
    bool cur = g_state[t.key];
    const bool bound = std::string(t.kind) != "not_bound";
    if (!bound) ImGui::BeginDisabled();
    if (ImGui::Checkbox("##cb", &cur)) set_toggle(t, cur);
    if (!bound) ImGui::EndDisabled();
    ImGui::SameLine();
    ImVec4 col = cur ? g_accent : (bound ? ImVec4(0.86f, 0.89f, 0.94f, 1)
                                         : ImVec4(0.45f, 0.48f, 0.56f, 1));
    ImGui::PushStyleColor(ImGuiCol_Text, col);
    ImGui::TextUnformatted(t.label);
    ImGui::PopStyleColor();
    ImGui::SameLine(ImGui::GetWindowWidth() * 0.52f);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.48f, 0.56f, 1.0f));
    ImGui::TextUnformatted(bound ? t.desc : "not bound yet");
    ImGui::PopStyleColor();
    ImGui::SameLine(ImGui::GetWindowWidth() - 100);
    const int vk = g_hotkeys.count(t.key) ? g_hotkeys[t.key] : t.hotkey;
    const std::string lbl = (g_binding == t.key) ? "..." : (vk ? hk_label(vk) : "-");
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.09f, 0.10f, 0.13f, 1.0f));
    if (ImGui::Button(lbl.c_str(), ImVec2(64, 0))) g_binding = t.key;
    ImGui::PopStyleColor();
    ImGui::PopID();
}

static void draw_panel() {
    if (!g_open) return;
    ImGui::SetNextWindowSize(ImVec2(680, 620), ImGuiCond_FirstUseEver);
    ImGui::Begin("RAVZIX CHEATS", &g_open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar);
    draw_header();

    static const char* kCats[] = { "AIM", "MOVEMENT", "COMBAT", "NET", "VISUAL" };
    static int cat = 2;
    for (int i = 0; i < IM_ARRAYSIZE(kCats); ++i) {
        if (i) ImGui::SameLine();
        if (ImGui::Button(kCats[i], ImVec2(110, 0))) cat = i;
    }
    ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();

    if (ImGui::BeginChild("rows", ImVec2(0, -46), false)) {
        for (int i = 0; i < kToggleCount; ++i) {
            Toggle& t = g_toggles[i];
            std::string k(t.key);
            const char* tab =
                k.rfind("aim.", 0) == 0 ? "AIM" :
                k.rfind("move.", 0) == 0 ? "MOVEMENT" :
                k.rfind("combat.", 0) == 0 ? "COMBAT" :
                k.rfind("net.", 0) == 0 ? "NET" :
                k.rfind("vis.", 0) == 0 ? "VISUAL" : "";
            if (std::string(kCats[cat]) != tab) continue;
            draw_row(t);
        }
        if (std::string(kCats[cat]) == "AIM" && g_scope_armed) {
            ImGui::Spacing();
            ImGui::TextDisabled("scope site: %s", g_scope_site ? "found — patched" : "searching...");
        }
    }
    ImGui::EndChild();

    ImGui::Separator();
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.48f, 0.56f, 1.0f));
    ImGui::TextUnformatted("INSERT hide/show   click a key chip to rebind   ESC cancel");
    ImGui::PopStyleColor();
    ImGui::End();
}

// ===========================================================================
// ENTRY
// ===========================================================================
int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int) {
    WNDCLASSEXW wc{}; wc.cbSize = sizeof(wc); wc.lpfnWndProc = WndProc;
    wc.hInstance = inst; wc.lpszClassName = L"RavzixOverlay";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);

    g_hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT,
        L"RavzixOverlay", L"RAVZIX CHEATS", WS_POPUP,
        0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN),
        nullptr, nullptr, inst, nullptr);
    if (!g_hwnd) return 1;
    SetLayeredWindowAttributes(g_hwnd, 0, 255, LWA_ALPHA);
    MARGINS m = { -1, -1, -1, -1 };
    DwmExtendFrameIntoClientArea(g_hwnd, &m);
    if (!create_device(g_hwnd)) return 1;

    ShowWindow(g_hwnd, SW_SHOW); UpdateWindow(g_hwnd);

    IMGUI_CHECKVERSION(); ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO(); io.IniFilename = nullptr;
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(g_dev, g_ctx);
    apply_style();

    for (int i = 0; i < kToggleCount; ++i)
        if (g_toggles[i].hotkey) g_hotkeys[g_toggles[i].key] = g_toggles[i].hotkey;

    g_proc.attach(L"HD-Player.exe");
    if (g_proc.alive()) g_soBase = find_so_base(g_proc);

    g_spin_running.store(true);
    g_spin_thread = std::thread(spin_worker);

    MSG msg{};
    while (true) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg); DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) goto done;
        }
        if (GetAsyncKeyState(VK_INSERT) & 1) { g_open = !g_open; set_clickthrough(!g_open); }
        if (!g_proc.alive()) { g_proc.attach(L"HD-Player.exe"); g_soBase = 0; g_local = 0; }
        if (g_proc.alive() && !g_soBase) g_soBase = find_so_base(g_proc);
        if (g_proc.alive() && g_soBase) g_local = resolve_local(g_proc, g_soBase);

        poll_hotkeys();
        scope_tick();

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        draw_panel();
        ImGui::Render();

        const float clear[4] = { 0, 0, 0, 0 };
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swap->Present(1, 0);
    }
done:
    g_spin_enabled.store(false);
    g_spin_running.store(false);
    if (g_spin_thread.joinable()) g_spin_thread.join();
    if (g_scope_armed) scope_apply(false);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    if (g_rtv)    g_rtv->Release();
    if (g_swap)   g_swap->Release();
    if (g_ctx)    g_ctx->Release();
    if (g_dev)    g_dev->Release();
    DestroyWindow(g_hwnd);
    return 0;
}
