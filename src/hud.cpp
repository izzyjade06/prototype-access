// HUD narration: caches what the engine pushes into the Scaleform HUD and speaks it
// on hotkeys (F1-F8, or hold Back + D-pad / face button on a controller).
//
// Sources (prototypeenginef.dll):
//   0x109F43B0  GFxMovieRoot::SetVariable(path, const GFxValue*, type)   thiscall
//   0x10885820  FEMovie invoke of an ActionScript function(name, args, n)  thiscall
//   0x104D5180  FEHudHealth per-frame update                              thiscall
//   xinput1_3 ordinal 2 (XInputGetState) imported by the engine
#include "common.h"
#include <atomic>
#include <map>
#include <mutex>
#include <thread>
#include <vector>
#include <cstring>
#include <cstdio>
#include <Xinput.h>
#include <cstdlib>
#include "nav.h"

namespace {

std::mutex gHudMutex;
std::map<std::string, std::string> gVars;     // SetVariable path -> last value
std::map<std::string, std::string> gCalls;    // invoked AS function -> last args joined
std::string gLastObjective, gLastHint;
std::atomic<unsigned char*> gHealthObj{nullptr};
std::atomic<bool> gDisguiseAlarm{false};   // ActivateAlarm / ActivateUnblown on the perception HUD

std::string Var(const char* path) {
    std::lock_guard lock(gHudMutex);
    auto it = gVars.find(path);
    return it == gVars.end() ? std::string() : it->second;
}
std::string Call(const char* fn) {
    std::lock_guard lock(gHudMutex);
    auto it = gCalls.find(fn);
    return it == gCalls.end() ? std::string() : it->second;
}

// ---- SetVariable -------------------------------------------------------------
void* gSetVarTramp = nullptr;

void __cdecl OnSetVar(const char* path, const GFxValue* val) {
    if (!path || !val) return;
    if (std::strncmp(path, "_level0.mcAnchor.", 17) != 0) return;
    std::string v = GFxToString(*val);
    std::lock_guard lock(gHudMutex);
    auto [it, inserted] = gVars.try_emplace(path, v);
    if (inserted) Log("hud var: %s = %s (type %x)", path, v.c_str(), val->type);
    else it->second = v;
}

__declspec(naked) void SetVarStub() {
    __asm {
        pushad
        push dword ptr [esp + 40]   // value
        push dword ptr [esp + 40]   // path (shifted by the push above)
        call OnSetVar
        add esp, 8
        popad
        jmp gSetVarTramp
    }
}

// ---- ActionScript invokes (popups, alert state) --------------------------------
void* gInvokeTramp = nullptr;

// Text-bible lookup used by the menus' FormatText call: (args, argc, result, buf, bufSize), cdecl.
// Game thread only. Turns "$KEY" into the localised string; anything else is returned unchanged.
std::string Translate(const std::string& s) {
    if (s.size() < 2 || s[0] != '$') return s;
    using FormatTextFn = int(__cdecl*)(const GFxValue*, unsigned, GFxValue*, char*, unsigned);
    static auto formatText = reinterpret_cast<FormatTextFn>(EngineAddr(0x10883920));
    static char buf[0x1000];
    GFxValue arg{}; arg.type = kTypeString; arg.str = s.c_str();
    GFxValue res{};
    int ok = formatText(&arg, 1, &res, buf, sizeof buf);
    std::string out = GFxToString(res);   // the bible returns wide strings for some keys
    if (out.empty() || out[0] == '$') {
        Log("translate failed: %s (ret %d, type %x)", s.c_str(), ok, res.type);
        return s;
    }
    return out;
}

} // namespace
std::string TranslateText(const std::string& s);
namespace {

struct Arg { bool isText; std::string s; };
void HandleInvoke(const char* name, const std::vector<Arg>& args);

void __cdecl OnInvoke(const char* name, const GFxValue* args, unsigned argc) {
    if (!name || argc > 16) return;
    std::vector<Arg> v;
    for (unsigned i = 0; i < argc; ++i)
        v.push_back({args[i].type == kTypeString || args[i].type == kTypeStringW, GFxToString(args[i])});
    HandleInvoke(name, v);
}

// printf-style invoke: %d %u %b int, %f %hf double, %n null (no argument), %s char*, %ls wchar_t*
void __cdecl OnInvokeFmt(const char* name, const char* fmt, const char* va) {
    if (!name || !fmt || !va) return;
    std::vector<Arg> v;
    char buf[64];
    for (const char* p = fmt; *p && v.size() < 16; ++p) {
        if (*p != '%') continue;
        char c = *++p;
        if (c == 'd' || c == 'b') { std::snprintf(buf, sizeof buf, "%d", *reinterpret_cast<const int*>(va)); va += 4; v.push_back({false, buf}); }
        else if (c == 'u') { std::snprintf(buf, sizeof buf, "%u", *reinterpret_cast<const unsigned*>(va)); va += 4; v.push_back({false, buf}); }
        else if (c == 'f' || (c == 'h' && p[1] == 'f')) { if (c == 'h') ++p; std::snprintf(buf, sizeof buf, "%g", *reinterpret_cast<const double*>(va)); va += 8; v.push_back({false, buf}); }
        else if (c == 'n') v.push_back({false, ""});
        else if (c == 's') { auto s = *reinterpret_cast<const char* const*>(va); va += 4; v.push_back({true, s ? StripMarkup(s) : ""}); }
        else if (c == 'l' && p[1] == 's') {
            ++p;
            GFxValue g{}; g.type = kTypeStringW; g.wstr = *reinterpret_cast<const wchar_t* const*>(va); va += 4;
            v.push_back({true, GFxToString(g)});
        }
        else return; // unknown format: stop rather than misread the stack
    }
    HandleInvoke(name, v);
}

// Power wheel (protohud powersHUD). The engine calls, through AS_CallASFunction:
//   ShowPowerWheel(show, activeAttack, activeDefense, activeSenses, activeDisguise, suppressOutro)
//   ChangePowerSelection(group, power)     group: 0 attack, 1 defense, 2 senses, 3 disguise
//   LockPower(node, locked, power)
// Power numbers index the HUD's mPowerNames list.
const char* kPowerNames[] = {"no power", "Claws", "Blades", "Hammerfist", "Whipfist", "Musclemass",
                             "Armor", "Spines", "Shield", "Chameleonic skin", "Thermal vision",
                             "Infected vision", "no disguise", "Alex"};
const char* kPowerGroups[] = {"attack", "defense", "senses", "disguise"};
bool gPowerLocked[32];
int gPowerActive[4] = {-1, -1, -1, -1};
bool gWheelOpen = false;

void HandlePowerWheel(const std::string& fn, const std::vector<Arg>& a, size_t first) {
    auto num = [&](size_t i) { return first + i < a.size() ? std::atoi(a[first + i].s.c_str()) : -1; };
    if (fn == "LockPower") {
        int node = num(0);
        if (node >= 0 && node < 32) gPowerLocked[node] = num(1) != 0;
    } else if (fn == "ShowPowerWheel") {
        bool show = num(0) != 0;
        // the active-power arguments are ordered attack, defense, disguise, senses
        gPowerActive[0] = num(1);
        gPowerActive[1] = num(2);
        gPowerActive[3] = num(3);
        gPowerActive[2] = num(4);
        if (show && !gWheelOpen) Speak("Power wheel", true);
        gWheelOpen = show;
    } else if (fn == "ChangePowerSelection") {
        int group = num(0), power = num(1);
        std::string s;
        if (group == 3) s = (power == 13) ? "Alex" : "Disguise";
        else if (power >= 0 && power < static_cast<int>(std::size(kPowerNames))) s = kPowerNames[power];
        else s = "Power " + std::to_string(power);
        if (group >= 0 && group < 4) s += std::string(", ") + kPowerGroups[group];
        if (power >= 0 && power < 32 && gPowerLocked[power]) s += ", locked";
        else if (group >= 0 && group < 4 && gPowerActive[group] == power) s += ", active";
        Speak(s, true);
    }
}

void HandleInvoke(const char* name, const std::vector<Arg>& allArgs) {
    std::string fn = name;
    size_t first = 0;
    // AS_CallASFunction(path, function, args...) is how the engine drives most HUD widgets.
    if (fn == "AS_CallASFunction" && allArgs.size() >= 2) {
        fn = allArgs[1].s;
        first = 2;
    }
    if (auto dot = fn.rfind('.'); dot != std::string::npos) fn = fn.substr(dot + 1);
    std::vector<std::string> parts;
    std::string joined;
    for (size_t i = first; i < allArgs.size(); ++i) {
        if (allArgs[i].isText && !allArgs[i].s.empty()) parts.push_back(TranslateText(allArgs[i].s));
        joined += (i > first ? " | " : "") + allArgs[i].s;
    }
    {
        std::lock_guard lock(gHudMutex);
        auto [it, inserted] = gCalls.try_emplace(fn, joined);
        if (inserted) Log("hud call: %s %s(%s)", name, fn.c_str(), joined.c_str());
        else it->second = joined;
    }
    HandlePowerWheel(fn, allArgs, first);
    if (fn == "ActivateAlarm") gDisguiseAlarm = true;
    else if (fn == "ActivateUnblown") gDisguiseAlarm = false;
    // Popups carry readable text: speak it now and keep it for the repeat keys.
    bool popup = fn.find("Popup") != std::string::npos && fn.rfind("Show", 0) == 0;
    if (popup && !parts.empty()) {
        std::string text;
        for (auto& p : parts) text += (text.empty() ? "" : ". ") + p;
        {
            std::lock_guard lock(gHudMutex);
            if (fn.find("Objective") != std::string::npos || fn.find("Mission") != std::string::npos)
                gLastObjective = text;
            else
                gLastHint = text;
        }
        Speak(text, false);
    }
}

__declspec(naked) void InvokeStub() {
    __asm {
        pushad
        push dword ptr [esp + 44]   // count
        push dword ptr [esp + 44]   // args
        push dword ptr [esp + 44]   // name
        call OnInvoke
        add esp, 12
        popad
        jmp gInvokeTramp
    }
}

void* gInvokeFmtTramp = nullptr;
__declspec(naked) void InvokeFmtStub() {
    __asm {
        pushad
        push dword ptr [esp + 44]   // va_list
        push dword ptr [esp + 44]   // format
        push dword ptr [esp + 44]   // name
        call OnInvokeFmt
        add esp, 12
        popad
        jmp gInvokeFmtTramp
    }
}

// ---- FEHudHealth --------------------------------------------------------------
// The update hook runs on the widget's ISimulationTask sub-object, so ecx = FEHudHealth + 0x0C.
// FEHudHealth fields: +0x1C health, +0x20 critical mass (targets), +0x24/+0x28 animated copies,
// +0x2C bar scale = barConst / (maxHealth + maxCritical).
constexpr int kHealthTaskOffset = 0x0C;
void* gHealthTramp = nullptr;

// Messages to game objects: engine::Message { vtbl; int group (+4); short id (+8); ...; floats from +0x10 }.
// GetHudHealthInfoMessage is group 0x14, id 0x1F; it answers +0x0C max health, +0x10 max critical
// mass, +0x14 low-health fraction.
std::atomic<float> gMaxHealth{0}, gMaxCritical{0};
using SendMessageFn = void(__fastcall*)(void* obj, void* edx, unsigned char* msg);
SendMessageFn gSendMessage = nullptr;
void __fastcall HookSendMessage(void* obj, void* edx, unsigned char* msg) {
    gSendMessage(obj, edx, msg);
    if (*reinterpret_cast<int*>(msg + 4) == 0x14 && *reinterpret_cast<short*>(msg + 8) == 0x1F) {
        float a = *reinterpret_cast<float*>(msg + 0x0C), b = *reinterpret_cast<float*>(msg + 0x10);
        if (a != gMaxHealth || b != gMaxCritical) Log("hud health info: max health %g, max critical %g, low %g",
                                                      a, b, *reinterpret_cast<float*>(msg + 0x14));
        gMaxHealth = a;
        gMaxCritical = b;
    }
}
__declspec(naked) void HealthStub() {
    __asm {
        mov gHealthObj, ecx
        jmp gHealthTramp
    }
}

// ---- XInput: hide Back combos from the game -------------------------------------
using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
XInputGetStateFn gRealXInputGetState = nullptr;
std::atomic<bool> gBackHeld{false};
std::atomic<ULONGLONG> gInjectBackUntil{0};
constexpr WORD kComboButtons = XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN |
                               XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT |
                               XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B |
                               XINPUT_GAMEPAD_X | XINPUT_GAMEPAD_Y |
                               XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_RIGHT_SHOULDER |
                               XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB;

DWORD WINAPI HookXInputGetState(DWORD user, XINPUT_STATE* st) {
    DWORD r = gRealXInputGetState(user, st);
    if (r == ERROR_SUCCESS && st) {
        WORD& b = st->Gamepad.wButtons;
        if (b & XINPUT_GAMEPAD_BACK) b &= ~(XINPUT_GAMEPAD_BACK | kComboButtons);
        if (GetTickCount64() < gInjectBackUntil) b |= XINPUT_GAMEPAD_BACK;
    }
    return r;
}

bool PatchXInputImport() {
    auto base = reinterpret_cast<unsigned char*>(GetModuleHandleA("prototypeenginef.dll"));
    auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (auto imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
         imp->Name; ++imp) {
        if (_stricmp(reinterpret_cast<char*>(base + imp->Name), "xinput1_3.dll") != 0) continue;
        auto names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->OriginalFirstThunk);
        auto iat = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk);
        for (; names->u1.Ordinal; ++names, ++iat) {
            bool isGetState = IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)
                ? IMAGE_ORDINAL(names->u1.Ordinal) == 2
                : std::strcmp(reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData)->Name,
                              "XInputGetState") == 0;
            if (!isGetState) continue;
            gRealXInputGetState = reinterpret_cast<XInputGetStateFn>(iat->u1.Function);
            DWORD old;
            VirtualProtect(&iat->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
            iat->u1.Function = reinterpret_cast<uintptr_t>(&HookXInputGetState);
            VirtualProtect(&iat->u1.Function, sizeof(void*), old, &old);
            Log("hooked XInputGetState import");
            return true;
        }
    }
    Log("XInputGetState import not found; controller hotkeys disabled");
    return false;
}

// ---- What each hotkey says ----------------------------------------------------
std::string Percent(float f) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%d percent", static_cast<int>(f * 100.0f + 0.5f));
    return buf;
}

void SayHealth() {
    unsigned char* task = gHealthObj;
    if (!task) { Speak("Health not available yet", true); return; }
    unsigned char* h = task - kHealthTaskOffset;
    float health = *reinterpret_cast<float*>(h + 0x1C);
    float critical = *reinterpret_cast<float*>(h + 0x20);
    float maxH = gMaxHealth, maxC = gMaxCritical;
    Log("health: %g / %g, critical %g / %g", health, maxH, critical, maxC);
    std::string s;
    if (maxH > 0) s = "Health " + Percent(health / maxH);
    else s = "Health " + std::to_string(static_cast<int>(health + 0.5f));
    if (maxC > 0) s += ", critical mass " + Percent(critical / maxC);
    Speak(s, true);
}

void SayEp() {
    std::string ep = Var("_level0.mcAnchor.epHUD.mcEPText.txtEPTotal.text");
    Speak(ep.empty() ? "Evolution points not available yet" : ep + " evolution points", true);
}

void SayObjective() {
    std::lock_guard lock(gHudMutex);
    Speak(gLastObjective.empty() ? "No objective message yet" : gLastObjective, true);
}

void SayAlert() {
    std::string s;
    std::string watched = Call("SetAwarenessWatched");   // 0 idle, 1 watched, 2 blown
    if (watched == "2") s = "Disguise blown";
    else if (watched == "1") s = "Being watched";
    else s = "Unnoticed";
    std::string pct = Call("SetAwarenessPercent");
    if (!pct.empty() && pct != "0") s += ", awareness " + pct + " percent";
    if (gDisguiseAlarm) s += ". Military alert";
    if (Call("SetStrikeTeamState") == "1") s += ". Strike team hunting you";
    Speak(s, true);
}

void SayTimer() {
    std::string s;
    auto add = [&](const std::string& v) { if (!v.empty()) s += (s.empty() ? "" : ". ") + v; };
    if (Var("_level0.mcAnchor.timerHUD._visible") != "false")
        add(Var("_level0.mcAnchor.timerHUD.mcText.text.htmlText"));
    if (Var("_level0.mcAnchor.meterHUD._visible") == "true") {
        add(Var("_level0.mcAnchor.meterHUD.mcPulseText0.mcTextField.txtLabel.text"));
        add(Var("_level0.mcAnchor.meterHUD.mcPulseText2.mcTextField.txtLabel.text"));
    }
    Speak(s.empty() ? "No timer or meter" : s, true);
}

void SayTarget() {
    if (Var("_level0.mcAnchor.lockTargetHUD._visible") != "true") {
        Speak("No target locked", true);
        return;
    }
    std::string s = "Target locked";
    if (Var("_level0.mcAnchor.lockTargetHUD.mcTargetInfo.mcAmmo._visible") == "true") {
        std::string ammo = Var("_level0.mcAnchor.lockTargetHUD.mcTargetInfo.mcAmmo.mcAmmoCount.txtAmmo.text");
        if (!ammo.empty()) s += ", ammo " + ammo;
    }
    if (Var("_level0.mcAnchor.lockTargetHUD.mcTargetInfo.mcOffscreenArrow._visible") == "true")
        s += ", off screen";
    Speak(s, true);
}

void SayHint() {
    std::lock_guard lock(gHudMutex);
    Speak(gLastHint.empty() ? "No hint yet" : gLastHint, true);
}

void SayButtonHint() {
    std::string s;
    if (Var("_level0.mcAnchor.buttonhintHUD._visible") != "false") {
        s = Var("_level0.mcAnchor.buttonhintHUD.buttonHintText.buttonHintTextFront.text");
        std::string key = Var("_level0.mcAnchor.buttonhintHUD.keyboardButtonDownHintText.text");
        if (!s.empty() && !key.empty()) s = key + ", " + s;
    }
    Speak(s.empty() ? "No button prompt" : s, true);
}

struct Hotkey { int vk; WORD pad; void (*say)(); bool down = false; };
Hotkey gKeys[] = {
    {VK_F1, XINPUT_GAMEPAD_DPAD_UP, SayHealth},
    {VK_F2, XINPUT_GAMEPAD_DPAD_RIGHT, SayEp},
    {VK_F3, XINPUT_GAMEPAD_DPAD_DOWN, SayObjective},
    {VK_F4, XINPUT_GAMEPAD_DPAD_LEFT, SayAlert},
    {VK_F5, XINPUT_GAMEPAD_A, SayTimer},
    {VK_F6, XINPUT_GAMEPAD_B, SayTarget},
    {VK_F7, XINPUT_GAMEPAD_X, SayHint},
    {VK_F8, XINPUT_GAMEPAD_Y, SayButtonHint},
    {VK_F9, XINPUT_GAMEPAD_RIGHT_THUMB, NavToggleBeacon},
    {VK_F10, XINPUT_GAMEPAD_LEFT_SHOULDER, [] { NavSayWhere((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0); }},
    {VK_F11, XINPUT_GAMEPAD_RIGHT_SHOULDER,
     [] { if (GetAsyncKeyState(VK_SHIFT) & 0x8000) NavToggleLock(); else NavFaceObjective(); }},
    {0, XINPUT_GAMEPAD_LEFT_THUMB, [] { NavSayWhere(true); }},   // Back + left stick click: next objective
};

void HotkeyThread() {
    WORD prevPad = 0;
    ULONGLONG backDownAt = 0;
    bool comboUsed = false;
    for (;;) {
        Sleep(20);
        bool focused = GameFocused();

        WORD pad = 0;
        if (gRealXInputGetState) {
            XINPUT_STATE st{};
            for (DWORD u = 0; u < 4; ++u)
                if (gRealXInputGetState(u, &st) == ERROR_SUCCESS) { pad = st.Gamepad.wButtons; break; }
        }
        bool back = pad & XINPUT_GAMEPAD_BACK;
        if (back && !(prevPad & XINPUT_GAMEPAD_BACK)) { backDownAt = GetTickCount64(); comboUsed = false; }
        if (!back && (prevPad & XINPUT_GAMEPAD_BACK) && !comboUsed &&
            GetTickCount64() - backDownAt < 500)
            gInjectBackUntil = GetTickCount64() + 150;   // a plain tap of Back still reaches the game

        for (auto& k : gKeys) {
            bool kb = focused && k.vk && (GetAsyncKeyState(k.vk) & 0x8000);
            bool padNow = back && (pad & k.pad);
            bool padPrev = (prevPad & XINPUT_GAMEPAD_BACK) && (prevPad & k.pad);
            if (padNow) comboUsed = true;
            if ((kb && !k.down) || (focused && padNow && !padPrev)) k.say();
            k.down = kb;
        }
        // Holding Back + right bumper keeps the camera on the objective (after the first snap).
        static ULONGLONG rbSince = 0;
        bool rbHeld = focused && back && (pad & XINPUT_GAMEPAD_RIGHT_SHOULDER);
        if (rbHeld && !rbSince) rbSince = GetTickCount64();
        if (!rbHeld) rbSince = 0;
        NavHoldLock(rbHeld && GetTickCount64() - rbSince > 500);
        prevPad = pad;
    }
}

} // namespace

std::string HudVar(const char* path) { return Var(path); }

bool GameFocused() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

bool PadConnected() {
    XINPUT_STATE st{};
    if (!gRealXInputGetState) return false;
    for (DWORD u = 0; u < 4; ++u) if (gRealXInputGetState(u, &st) == ERROR_SUCCESS) return true;
    return false;
}

// Button icons: the text bible maps each action symbol to a glyph in the HUD's button font
// (for example "PRESS £ to perform BASIC ATTACKS"). Look the glyphs up through the engine so
// they follow the current controller setup, and speak a button name instead.
// The symbols resolve differently per control scheme: with a gamepad each is an icon glyph
// (BAT -> "£"); with keyboard and mouse most are readable key text ("[E]", "[SPACE]") and the
// mouse buttons are icons. Readable text needs no help; icons are replaced by the button that
// the symbol stands for. The table is rebuilt whenever the scheme changes.
struct Glyph { std::string glyph, name; };
std::vector<Glyph> gGlyphs;
std::string gGlyphScheme;   // what $BJU_SYMBOL resolved to when the table was built

void RefreshGlyphs() {
    std::string scheme = Translate("$BJU_SYMBOL");
    if (scheme == gGlyphScheme && !gGlyphs.empty()) return;
    gGlyphScheme = scheme;
    gGlyphs.clear();
    // name with a gamepad, name with keyboard and mouse (only used if that scheme gives an icon)
    struct { const char* key; const char* pad; const char* keyboard; } symbols[] = {
        {"$BAT_SYMBOL", "X", "left mouse button"}, {"$BSP_SYMBOL", "Y", "right mouse button"},
        {"$BJU_SYMBOL", "A", "jump key"},          {"$BGR_SYMBOL", "B", "grab key"},
        {"$BL1_SYMBOL", "left bumper", "left bumper key"},
        {"$BR1_SYMBOL", "right bumper", "right bumper key"},
        {"$BL2_SYMBOL", "left trigger", "target key"},
        {"$BR2_SYMBOL", "right trigger", "sprint key"},
        {"$BR3_SYMBOL", "right stick click", "right stick key"},
        {"$BSE_SYMBOL", "Back", "map key"},
        {"$ALE_SYMBOL", "left stick", "movement keys"}, {"$ARI_SYMBOL", "right stick", "mouse"},
        {"$DPA_SYMBOL", "D-pad", "quick select keys"},
        {"$DPU_SYMBOL", "D-pad up", "quick select up"}, {"$DPD_SYMBOL", "D-pad down", "quick select down"},
        {"$DPL_SYMBOL", "D-pad left", "quick select left"}, {"$DPR_SYMBOL", "D-pad right", "quick select right"},
        {"$PHOVER_SYMBOL", "hover button", "hover key"}, {"$PTARG_SYMBOL", "target button", "target key"},
        {"$PWALK_SYMBOL", "walk button", "walk key"},
    };
    bool keyboard = !scheme.empty() && static_cast<unsigned char>(scheme[0]) < 0x80;
    Log("button symbols refreshed for %s scheme (jump = '%s')", keyboard ? "keyboard" : "gamepad", scheme.c_str());
    for (auto& s : symbols) {
        std::string g = Translate(s.key);
        bool icon = false;
        for (unsigned char c : g) icon |= c >= 0x80;
        // only icon glyphs; readable text like "[E]" is already fine, and replacing a plain
        // letter would clobber ordinary words
        if (g.empty() || g[0] == '$' || g.size() > 8 || !icon) continue;
        const char* name = keyboard ? s.keyboard : s.pad;
        Log("  %s = %s -> %s", s.key, g.c_str(), name);
        gGlyphs.push_back({g, name});
    }
}

std::string ReplaceGlyphs(std::string s) {
    RefreshGlyphs();
    for (auto& g : gGlyphs)
        for (size_t at; (at = s.find(g.glyph)) != std::string::npos;)
            s.replace(at, g.glyph.size(), g.name);
    for (unsigned char c : s) {
        if (c >= 0x80) { Log("unmapped button glyph in: %s", s.c_str()); break; }
    }
    return s;
}

std::string TranslateKeys(const std::string& s);

// Localises "$KEY" tokens, then turns button-font glyphs into button names.
std::string TranslateText(const std::string& s) {
    return ReplaceGlyphs(TranslateKeys(s));
}

// Replaces every "$KEY" token (letters, digits, underscores) in `s` with its localised text.

std::string TranslateKeys(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        if (s[i] == '$') {
            size_t j = i + 1;
            while (j < s.size() && (isalnum(static_cast<unsigned char>(s[j])) || s[j] == '_')) ++j;
            if (j > i + 1) { out += Translate(s.substr(i, j - i)); i = j; continue; }
        }
        out += s[i++];
    }
    return out;
}

void InstallHud() {
    static const unsigned char setVar[] = {0x83, 0xEC, 0x18, 0x56, 0x8B, 0xF1};     // sub esp,18h; push esi; mov esi,ecx
    static const unsigned char invoke[] = {0xB8, 0x58, 0x10, 0x00, 0x00};           // mov eax,1058h
    static const unsigned char health[] = {0x83, 0xEC, 0x5C, 0xF3, 0x0F, 0x10, 0x44, 0x24, 0x68}; // sub esp,5Ch; movss xmm0,[esp+68h]
    gSetVarTramp = InstallJmpHook("SetVariable", 0x109F43B0, setVar, sizeof setVar, &SetVarStub);
    gInvokeTramp = InstallJmpHook("FEMovie invoke", 0x10885820, invoke, sizeof invoke, &InvokeStub);
    static const unsigned char invokeFmt[] = {0x81, 0xEC, 0x64, 0x0A, 0x00, 0x00};  // sub esp,0A64h
    gInvokeFmtTramp = InstallJmpHook("FEMovie invoke (format)", 0x10885A60, invokeFmt, sizeof invokeFmt, &InvokeFmtStub);
    gHealthTramp = InstallJmpHook("FEHudHealth update", 0x104D5180, health, sizeof health, &HealthStub);
    static const unsigned char send[] = {0x56, 0x57, 0x8B, 0x7C, 0x24, 0x0C};       // push esi; push edi; mov edi,[esp+0Ch]
    gSendMessage = reinterpret_cast<SendMessageFn>(
        InstallJmpHook("object SendMessage", 0x107E0810, send, sizeof send, reinterpret_cast<void*>(&HookSendMessage)));
    PatchXInputImport();
}

void StartHotkeys() {
    std::thread(HotkeyThread).detach();
    StartNav();
}
