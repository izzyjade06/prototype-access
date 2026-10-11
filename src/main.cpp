// Prototype Access: screen-reader narration for Prototype (2009).
// Loaded as an .asi by the ASI loader that ships with Prototype Fix.
// Menus: hooks the engine's Scaleform ExternalInterface dispatcher and speaks
// ExternalInterface.call("AccSpeak", text [, interrupt]) through Prism.
// HUD: see hud.cpp.
#include "common.h"
#include <cstdio>
#include <cstring>
#include <cstdarg>
#include <deque>
#include <mutex>
#include <condition_variable>
#include <thread>
#include "prism.h"

namespace {

FILE* gLog = nullptr;
std::mutex gLogMutex;

// Speech runs on its own thread so the game thread never waits on the screen reader.
struct Utterance { std::string text; bool interrupt; };
std::mutex gMutex;
std::condition_variable gCv;
std::deque<Utterance> gQueue;

void SpeechThread() {
    PrismConfig cfg = prism_config_init();
    PrismContext* ctx = prism_init(&cfg);
    // acquire_best returns an already-initialised backend (NVDA when it is running).
    PrismBackend* backend = ctx ? prism_registry_acquire_best(ctx) : nullptr;
    Log("prism: backend %s", backend ? prism_backend_name(backend) : "(none)");
    for (;;) {
        Utterance u;
        {
            std::unique_lock lock(gMutex);
            gCv.wait(lock, [] { return !gQueue.empty(); });
            u = std::move(gQueue.front());
            gQueue.pop_front();
        }
        Log("speak%s: %s", u.interrupt ? "" : " (queued)", u.text.c_str());
        if (backend) (void)prism_backend_output(backend, u.text.c_str(), u.interrupt);
    }
}

// ExternalInterface dispatcher: __thiscall, 5 stack args, ret 0x14.
constexpr uintptr_t kDispatcherVa = 0x10873100;
const unsigned char kDispatcherPrologue[] = {0x56, 0x8B, 0x74, 0x24, 0x0C}; // push esi; mov esi,[esp+0Ch]

using Dispatcher = void(__fastcall*)(void* self, void* edx, void* movie, const char* name,
                                     const GFxValue* args, unsigned argc, GFxValue* result);
Dispatcher gOriginal = nullptr;

void __fastcall HookDispatcher(void* self, void* edx, void* movie, const char* name,
                               const GFxValue* args, unsigned argc, GFxValue* result) {
    if (name && std::strcmp(name, "AccSpeak") == 0) {
        if (argc >= 1 && (args[0].type == kTypeString || args[0].type == kTypeStringW)) {
            bool interrupt = !(argc >= 2 && args[1].type == kTypeBool && !args[1].b);
            Speak(TranslateText(GFxToString(args[0])), interrupt);
        }
        return;
    }
    gOriginal(self, edx, movie, name, args, argc, result);
}

// Prototype Fix's UnlockDevMenu can't find its pattern in this engine build ("failed to locate
// build type"). Do the same thing it describes: make fe_GetBuildType (0x104B0930,
// `mov eax, "RAD_FINAL"; ret`) return "RAD_RELEASE", which shows the dev menu. Only when the
// player has UnlockDevMenu = true in prototype_fix.ini.
void UnlockDevMenuIfAsked() {
    char exe[MAX_PATH];
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    if (char* slash = std::strrchr(exe, '\\')) std::strcpy(slash + 1, "prototype_fix.ini");
    char value[16] = {};
    GetPrivateProfileStringA("Misc", "UnlockDevMenu", "false", value, sizeof value, exe);
    if (_stricmp(value, "true") != 0) return;
    unsigned char* fn = EngineAddr(0x104B0930);
    auto finalStr = reinterpret_cast<uintptr_t>(EngineAddr(0x10E0F3AC));     // "RAD_FINAL"
    auto releaseStr = reinterpret_cast<uintptr_t>(EngineAddr(0x10E2E1E0));   // "RAD_RELEASE"
    if (fn[0] != 0xB8 || *reinterpret_cast<uint32_t*>(fn + 1) != finalStr || fn[5] != 0xC3 ||
        std::strcmp(reinterpret_cast<char*>(releaseStr), "RAD_RELEASE") != 0) {
        Log("dev menu: build type function not as expected, left alone");
        return;
    }
    DWORD old;
    VirtualProtect(fn + 1, 4, PAGE_EXECUTE_READWRITE, &old);
    *reinterpret_cast<uint32_t*>(fn + 1) = static_cast<uint32_t>(releaseStr);
    VirtualProtect(fn + 1, 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), fn, 6);
    Log("dev menu: build type set to RAD_RELEASE (UnlockDevMenu = true in prototype_fix.ini)");
}

void InstallAll() {
    UnlockDevMenuIfAsked();
    gOriginal = reinterpret_cast<Dispatcher>(InstallJmpHook(
        "ExternalInterface dispatcher", kDispatcherVa, kDispatcherPrologue,
        sizeof kDispatcherPrologue, reinterpret_cast<void*>(&HookDispatcher)));
    InstallHud();
    StartHotkeys();
}

DWORD WINAPI Init(LPVOID) {
    // The engine DLL may load after us; wait for it.
    for (int i = 0; i < 600 && !GetModuleHandleA("prototypeenginef.dll"); ++i) Sleep(50);
    InstallAll();
    return 0;
}

} // namespace

void Log(const char* fmt, ...) {
    if (!gLog) return;
    std::lock_guard lock(gLogMutex);
    va_list ap; va_start(ap, fmt); vfprintf(gLog, fmt, ap); va_end(ap);
    fputc('\n', gLog); fflush(gLog);
}

// Scaleform text can carry HTML markup (<font>, <br>); speak only the words.
std::string StripMarkup(const char* in) {
    std::string out;
    bool inTag = false;
    for (const char* p = in; *p; ++p) {
        if (*p == '<') { inTag = true; continue; }
        if (*p == '>') { inTag = false; out += ' '; continue; }
        if (!inTag) out += (*p == '\r' || *p == '\n') ? ' ' : *p;
    }
    // collapse runs of spaces
    std::string tidy;
    for (char c : out) if (!(c == ' ' && (tidy.empty() || tidy.back() == ' '))) tidy += c;
    while (!tidy.empty() && tidy.back() == ' ') tidy.pop_back();
    return tidy;
}

std::string GFxToString(const GFxValue& v) {
    char buf[64];
    switch (v.type & 0x0F) { // high bits are Scaleform flags (managed / convert)
    case kTypeString: return v.str ? StripMarkup(v.str) : std::string();
    case kTypeStringW: {
        if (!v.wstr) return {};
        int n = WideCharToMultiByte(CP_UTF8, 0, v.wstr, -1, nullptr, 0, nullptr, nullptr);
        std::string s(n > 0 ? n - 1 : 0, '\0');
        if (n > 1) WideCharToMultiByte(CP_UTF8, 0, v.wstr, -1, s.data(), n, nullptr, nullptr);
        return StripMarkup(s.c_str());
    }
    case kTypeNumber: std::snprintf(buf, sizeof buf, "%g", v.num); return buf;
    case kTypeBool: return v.b ? "true" : "false";
    default: return {};
    }
}

void Speak(const std::string& text, bool interrupt) {
    std::string clean = StripMarkup(text.c_str());
    if (clean.empty()) return;
    {
        std::lock_guard lock(gMutex);
        if (interrupt) gQueue.clear();
        gQueue.push_back({std::move(clean), interrupt});
    }
    gCv.notify_one();
}

unsigned char* EngineAddr(uintptr_t va) {
    static auto base = reinterpret_cast<unsigned char*>(GetModuleHandleA("prototypeenginef.dll"));
    return base + (va - 0x10000000);
}

void* InstallJmpHook(const char* name, uintptr_t va, const unsigned char* expected,
                     size_t stolen, void* detour) {
    unsigned char* target = EngineAddr(va);
    if (stolen < 5 || std::memcmp(target, expected, stolen) != 0) {
        Log("hook %s: prologue mismatch at %p; unsupported game version", name, target);
        return nullptr;
    }
    auto tramp = static_cast<unsigned char*>(
        VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    std::memcpy(tramp, target, stolen);
    tramp[stolen] = 0xE9;
    *reinterpret_cast<int32_t*>(tramp + stolen + 1) =
        static_cast<int32_t>((target + stolen) - (tramp + stolen + 5));

    DWORD old;
    VirtualProtect(target, stolen, PAGE_EXECUTE_READWRITE, &old);
    target[0] = 0xE9;
    *reinterpret_cast<int32_t*>(target + 1) =
        static_cast<int32_t>(static_cast<unsigned char*>(detour) - (target + 5));
    for (size_t i = 5; i < stolen; ++i) target[i] = 0x90; // nop the tail
    VirtualProtect(target, stolen, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, stolen);
    Log("hooked %s at %p", name, target);
    return tramp;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        char path[MAX_PATH];
        GetModuleFileNameA(inst, path, MAX_PATH);
        if (char* dot = std::strrchr(path, '.')) std::strcpy(dot, ".log");
        gLog = std::fopen(path, "w");
        Log("Prototype Access loaded");
        std::thread(SpeechThread).detach();
        if (GetModuleHandleA("prototypeenginef.dll")) InstallAll();
        else CloseHandle(CreateThread(nullptr, 0, Init, nullptr, 0, nullptr));
    }
    return TRUE;
}
