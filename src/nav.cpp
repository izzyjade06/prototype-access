// Navigation assistance: objective beacon, where-is-the-objective, and camera lock.
//
// Game data (prototypeenginef.dll):
//   0x1126CAF0  GameFEManager*; its MarkerManager is at +0x08
//   MarkerManager +0x0C/+0x10  begin/end of 140 marker slots, 0x40 bytes each
//     slot +0x00..+0x0C  stack of requester entries, top pointer at slot +0x10 (empty = unused slot)
//     entry +0x1C        marker type (MARKER_TYPE enum: 0 DESTROY, 1 PROTECT, 2 CONSUME, 4 MISSION, ...)
//     slot +0x24         world position (x, y, z)
//   0x1126E40C  player object handle; 0x1128348C handle table (8 bytes per entry: object*, generation)
//     object +0x1C -> transform, position at +0x34 (x), +0x38 (y), +0x3C (z)
//   Minimap: SetVariable "_level0.mcAnchor.minimapHUD.map._rotation" follows the camera heading.
// The map projects world (x, z) onto Flash (x, y), so screen-up on the minimap is camera forward.
#include "common.h"
#include "nav.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>
#include <mmsystem.h>

namespace {

constexpr float kPi = 3.14159265f;

struct Vec3 { float x, y, z; };

// Reads through raw engine pointers from a non-game thread; a stale pointer must not crash us.
template <class F> bool SafeRead(F f) {
    __try { f(); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool PlayerPos(Vec3& out) {
    bool ok = false;
    SafeRead([&] {
        unsigned handle = *reinterpret_cast<unsigned*>(EngineAddr(0x1126E40C));
        if ((handle & 0xFFFF) == 0xFFFF) return;
        auto table = *reinterpret_cast<unsigned char**>(EngineAddr(0x1128348C));
        unsigned char* entry = table + (handle & 0xFFFF) * 8;
        if (*reinterpret_cast<unsigned short*>(entry + 4) != (handle >> 16)) return;
        auto obj = *reinterpret_cast<unsigned char**>(entry);
        if (!obj) return;
        auto xf = *reinterpret_cast<float**>(obj + 0x1C);
        out = {xf[0x34 / 4], xf[0x38 / 4], xf[0x3C / 4]};
        ok = true;
    });
    return ok;
}

struct Marker { int slot; int type; Vec3 pos; };

std::vector<Marker> ActiveMarkers() {
    std::vector<Marker> out;
    SafeRead([&] {
        auto fe = *reinterpret_cast<unsigned char**>(EngineAddr(0x1126CAF0));
        if (!fe) return;
        unsigned char* mm = fe + 0x08;
        auto begin = *reinterpret_cast<unsigned char**>(mm + 0x0C);
        auto end = *reinterpret_cast<unsigned char**>(mm + 0x10);
        int slot = 0;
        for (auto m = begin; m && m < end; m += 0x40, ++slot) {
            auto top = *reinterpret_cast<unsigned char**>(m + 0x10);
            if (top == m) continue;                                  // unused slot
            auto entry = *reinterpret_cast<unsigned char**>(top - 4);
            int type = *reinterpret_cast<int*>(entry + 0x1C);
            auto p = reinterpret_cast<float*>(m + 0x24);
            out.push_back({slot, type, {p[0], p[1], p[2]}});
        }
    });
    return out;
}

const char* TypeName(int t) {
    switch (t) {
    case 0: return "destroy target";   case 1: return "protect target";
    case 2: return "consume target";   case 3: return "go to";
    case 4: return "mission";          case 5: return "web of intrigue target";
    case 7: return "UAV";              case 8: case 9: case 10: return "area";
    case 0x0B: return "strike team area"; case 0x0E: return "strike team";
    case 0x0F: return "helicopter";    case 0x10: return "radio";
    case 0x1F: return "event go to";   case 0x20: return "hive";
    case 0x22: return "base";          case 0x24: case 0x25: return "consume now";
    default: return (t >= 0x11 && t <= 0x1E) ? "event" : "marker";
    }
}

// Lower is more important. MARKER_TYPE values are from the engine's Lua enum registration.
int Priority(int t) {
    switch (t) {
    case 3: case 0x25: return 0;            // GOTO, OBJECTIVE_CONSUME_NOW: the current objective
    case 0: case 1: case 2: case 4: return 1; // DESTROY, PROTECT, CONSUME, MISSION
    case 0x1F: case 0x24: return 2;         // EVENT_GOTO, CONSUME_NOW
    case 8: case 9: case 10: return 3;      // areas (often zones you are already in)
    case 5: case 7: return 4;               // web of intrigue target, UAV
    case 6: case 0x0C: case 0x0D: return 99; // player, dots: never
    default: return 5;                      // events, radios, strike teams, hives, bases
    }
}
bool IsObjective(int t) { return Priority(t) < 99; }

std::atomic<int> gTargetSlot{-1};
std::atomic<bool> gBeaconOn{false}, gLockOn{false};

bool PickTarget(Marker& out, bool next = false) {
    Vec3 me;
    if (!PlayerPos(me)) return false;
    auto all = ActiveMarkers();
    std::vector<Marker> cands;
    for (auto& m : all) if (IsObjective(m.type)) cands.push_back(m);
    if (cands.empty()) return false;
    // most important type first, nearest first within a type
    std::sort(cands.begin(), cands.end(), [&](const Marker& a, const Marker& b) {
        auto d = [&](const Marker& m) { float dx = m.pos.x - me.x, dz = m.pos.z - me.z; return dx * dx + dz * dz; };
        int pa = Priority(a.type), pb = Priority(b.type);
        return pa != pb ? pa < pb : d(a) < d(b);
    });
    int cur = gTargetSlot;
    size_t idx = 0;
    bool found = false;
    for (size_t i = 0; i < cands.size(); ++i) if (cands[i].slot == cur) { idx = i; found = true; }
    // A chosen marker stays chosen, unless a more important one has appeared (new objective) and
    // the player didn't pick this one by hand.
    static bool manual = false;
    if (found && !next && !manual && Priority(cands[0].type) < Priority(cands[idx].type)) found = false;
    if (!found) manual = false;
    if (next && found) { idx = (idx + 1) % cands.size(); manual = true; }
    else if (!found) {
        idx = 0;
        if (cur != -1 && cands[0].slot != cur)
            Speak(std::string("New target: ") + TypeName(cands[0].type), false);
    }
    out = cands[idx];
    gTargetSlot = out.slot;
    return true;
}

// The render camera, captured from the minimap's per-frame rotation update (0x104C3660,
// thiscall(minimap, camera)). Its world matrix starts at +0x90: right axis +0x90, forward/back
// axis +0xB0, position +0xC0 (x, y, z, w per row).
std::atomic<unsigned char*> gRenderCam{nullptr};
void* gMinimapRotTramp = nullptr;
__declspec(naked) void MinimapRotStub() {
    __asm {
        mov eax, [esp + 4]
        mov gRenderCam, eax
        jmp gMinimapRotTramp
    }
}

// Bearing of the target relative to where the camera looks: 0 ahead, positive to the right, radians.
// Forward is taken from the camera to the player (the chase camera sits behind Alex), so it
// cannot come out reversed; right is the camera's own right axis.
bool Bearing(const Marker& m, float& bearing, float& dist, float& dy) {
    Vec3 me;
    unsigned char* cam = gRenderCam;
    if (!cam || !PlayerPos(me)) return false;
    float cx = 0, cz = 0, rx = 0, rz = 0, bx = 0, bz = 0;
    if (!SafeRead([&] {
            auto f = reinterpret_cast<float*>(cam);
            rx = f[0x90 / 4]; rz = f[0x98 / 4];
            bx = f[0xB0 / 4]; bz = f[0xB8 / 4];
            cx = f[0xC0 / 4]; cz = f[0xC8 / 4];
        }))
        return false;
    float fx = me.x - cx, fz = me.z - cz;
    float fl = std::sqrt(fx * fx + fz * fz);
    if (fl < 0.5f) {                        // camera on top of Alex: use its own axis instead
        static float sign = -1.0f;
        fx = sign * bx; fz = sign * bz;
        fl = std::sqrt(fx * fx + fz * fz);
        if (fl < 1e-4f) return false;
    }
    fx /= fl; fz /= fl;
    // right axis, made perpendicular to forward on the ground plane
    float rl = rx * fx + rz * fz;
    rx -= rl * fx; rz -= rl * fz;
    float rn = std::sqrt(rx * rx + rz * rz);
    if (rn < 1e-4f) { rx = -fz; rz = fx; } else { rx /= rn; rz /= rn; }
    float dx = m.pos.x - me.x, dz = m.pos.z - me.z;
    dist = std::sqrt(dx * dx + dz * dz);
    dy = m.pos.y - me.y;
    bearing = std::atan2(dx * rx + dz * rz, dx * fx + dz * fz);
    return true;
}

std::string Clock(float bearing) {
    int hour = static_cast<int>(std::lround(bearing / (2 * kPi) * 12.0f));
    hour = ((hour % 12) + 12) % 12;
    if (hour == 0) return "ahead";
    if (hour == 6) return "behind";
    char buf[32];
    std::snprintf(buf, sizeof buf, "%d o'clock", hour);
    return buf;
}

// ---- Audio beacon (waveOut, 44.1 kHz stereo) -------------------------------------
std::atomic<float> gPan{0}, gPitch{880}, gInterval{1.0f}, gOnTarget{0};
std::atomic<bool> gBeep{false};

void AudioThread() {
    constexpr int kRate = 44100, kFrames = 1024, kBuffers = 4;
    WAVEFORMATEX fmt{WAVE_FORMAT_PCM, 2, kRate, kRate * 4, 4, 16, 0};
    HWAVEOUT out;
    HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    if (waveOutOpen(&out, WAVE_MAPPER, &fmt, reinterpret_cast<DWORD_PTR>(ev), 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        Log("beacon: waveOutOpen failed");
        return;
    }
    static short data[kBuffers][kFrames * 2];
    WAVEHDR hdr[kBuffers]{};
    for (int i = 0; i < kBuffers; ++i) {
        hdr[i].lpData = reinterpret_cast<LPSTR>(data[i]);
        hdr[i].dwBufferLength = sizeof data[i];
        waveOutPrepareHeader(out, &hdr[i], sizeof hdr[i]);
        hdr[i].dwFlags |= WHDR_DONE;
    }
    double phase = 0, untilNext = 0;
    int toneLeft = 0, toneLen = 0;
    float tonePan = 0, toneFreq = 880;
    bool doubleChirp = false;
    for (;;) {
        for (int i = 0; i < kBuffers; ++i) {
            if (!(hdr[i].dwFlags & WHDR_DONE)) continue;
            for (int f = 0; f < kFrames; ++f) {
                if (toneLeft == 0 && gBeep) {
                    untilNext -= 1.0 / kRate;
                    if (untilNext <= 0) {
                        untilNext = gInterval;
                        toneLen = toneLeft = kRate * 70 / 1000;
                        tonePan = gPan; toneFreq = gPitch;
                        doubleChirp = gOnTarget > 0.5f;
                    }
                }
                float s = 0;
                if (toneLeft > 0) {
                    int pos = toneLen - toneLeft;
                    float env = std::sin(kPi * pos / toneLen);               // click-free
                    float freq = toneFreq * (doubleChirp && pos > toneLen / 2 ? 1.5f : 1.0f);
                    phase += 2 * kPi * freq / kRate;
                    s = env * 0.35f * std::sin(static_cast<float>(phase));
                    --toneLeft;
                }
                float l = std::cos((tonePan + 1) * kPi / 4), r = std::sin((tonePan + 1) * kPi / 4);
                data[i][f * 2] = static_cast<short>(s * l * 32767);
                data[i][f * 2 + 1] = static_cast<short>(s * r * 32767);
            }
            waveOutWrite(out, &hdr[i], sizeof hdr[i]);
        }
        WaitForSingleObject(ev, 50);
    }
}

// ---- Turning the camera directly ----------------------------------------------------
// proto::ChaseCamera (the on-foot camera) keeps its heading at +0x1E4 and pitch at +0x1E8; its
// update (0x10343590, thiscall) adds stick X * dt * speed to the heading. We write the heading
// at the start of that update, so the game builds the frame from our value.
std::atomic<unsigned char*> gChaseCam{nullptr};
std::atomic<bool> gBearingValid{false};
std::atomic<float> gBearingNow{0};
std::atomic<bool> gSnapPending{false};
std::atomic<float> gSnapBearing{0};
std::atomic<ULONGLONG> gSnapAt{0};
std::atomic<float> gYawSign{1.0f};       // which way the heading turns relative to our bearing
std::atomic<bool> gHoldLock{false};      // controller: lock while Back + right bumper is held
void* gChaseTramp = nullptr;

void __fastcall OnChaseCamUpdate(unsigned char* cam) {
    gChaseCam = cam;
    if (!gBearingValid) return;
    float& yaw = *reinterpret_cast<float*>(cam + 0x1E4);
    float b = gBearingNow;
    if (gSnapPending.exchange(false)) {
        gSnapBearing = b;
        gSnapAt = GetTickCount64();
        yaw += gYawSign * b;
        Log("face objective: heading %g, turned by %g", yaw, gYawSign * b);
    } else if (gLockOn || gHoldLock) {
        yaw += gYawSign * b * 0.2f;   // ease toward the objective a little every frame
    }
}

__declspec(naked) void ChaseCamStub() {
    __asm {
        pushad
        call OnChaseCamUpdate        // ecx (the camera) is still intact here
        popad
        jmp gChaseTramp
    }
}

void NavThread() {
    for (;;) {
        Sleep(20);
        bool hud = HudVar("_level0.mcAnchor.minimapHUD._visible") == "true" && GameFocused();
        bool want = (gBeaconOn || gLockOn) && hud;
        Marker m;
        float bearing, dist, dy;
        bool turning = gLockOn || gHoldLock || gSnapPending;
        if (!(want || (turning && hud)) || !PickTarget(m) || !Bearing(m, bearing, dist, dy)) {
            gBeep = false;
            gBearingValid = false;
            continue;
        }
        gBearingNow = bearing;
        gBearingValid = true;
        // After a snap, check it helped; if the error grew, the heading turns the other way.
        ULONGLONG at = gSnapAt;
        if (at && GetTickCount64() - at > 300) {
            gSnapAt = 0;
            float before = std::fabs(gSnapBearing), after = std::fabs(bearing);
            Log("face objective: bearing %.1f deg before, %.1f after", before * 180 / kPi, after * 180 / kPi);
            if (before > 0.3f && after > before * 0.6f) {
                gYawSign = -gYawSign;
                Log("face objective: heading direction flipped to %g", static_cast<float>(gYawSign));
                gSnapPending = true;   // correct the wrong turn straight away
            }
        }
        gPan = std::sin(bearing);
        gPitch = std::fabs(bearing) < kPi / 2 ? 880.0f : 440.0f;      // high in front, low behind
        gOnTarget = std::fabs(bearing) < 0.17f ? 1.0f : 0.0f;          // within about 10 degrees
        gInterval = std::fmin(1.2f, std::fmax(0.15f, dist / 150.0f));
        gBeep = gBeaconOn.load();
        static bool wasOnTarget = false;
        bool onTarget = gOnTarget > 0.5f;
        if ((gLockOn || gHoldLock) && onTarget && !wasOnTarget) Speak("On target", true);
        wasOnTarget = onTarget;
        if (gLockOn || gHoldLock) {
            static int n = 0;
            unsigned char* cam = gChaseCam;
            if (++n % 25 == 0)
                Log("lock: bearing %.1f deg, distance %.0f, camera heading %g, map rotation %s",
                    bearing * 180 / kPi, dist, cam ? *reinterpret_cast<float*>(cam + 0x1E4) : 0.0f,
                    HudVar("_level0.mcAnchor.minimapHUD.map._rotation").c_str());
        }
    }
}

} // namespace

void NavFaceObjective() {
    if (!gChaseCam) { Speak("Camera not available", true); return; }
    gSnapPending = true;
    Speak("Facing objective", true);
}

void NavHoldLock(bool held) { gHoldLock = held; }

void NavSayWhere(bool next) {
    Marker m;
    if (!PickTarget(m, next)) { Speak("No objective marker", true); return; }
    float bearing, dist, dy;
    if (!Bearing(m, bearing, dist, dy)) { Speak("Position not available", true); return; }
    char buf[160];
    const char* height = dy > 8 ? ", above you" : dy < -8 ? ", below you" : "";
    std::snprintf(buf, sizeof buf, "%s, %s, %d meters%s", TypeName(m.type), Clock(bearing).c_str(),
                  static_cast<int>(dist + 0.5f), height);
    Log("nav: slot %d type %d at (%g, %g, %g), bearing %g", m.slot, m.type, m.pos.x, m.pos.y, m.pos.z, bearing);
    Speak(buf, true);
}

void NavToggleBeacon() {
    gBeaconOn = !gBeaconOn;
    Speak(gBeaconOn ? "Beacon on" : "Beacon off", true);
}

void NavToggleLock() {
    gLockOn = !gLockOn;
    Speak(gLockOn ? "Camera lock on" : "Camera lock off", true);
}

void StartNav() {
    static const unsigned char chase[] = {0x66, 0x8B, 0x44, 0x24, 0x0C};   // mov ax,[esp+0Ch]
    gChaseTramp = InstallJmpHook("ChaseCamera update", 0x10343590, chase, sizeof chase, &ChaseCamStub);
    static const unsigned char rot[] = {0x51, 0x8B, 0x44, 0x24, 0x08};      // push ecx; mov eax,[esp+8]
    gMinimapRotTramp = InstallJmpHook("minimap rotation", 0x104C3660, rot, sizeof rot, &MinimapRotStub);
    std::thread(AudioThread).detach();
    std::thread(NavThread).detach();
}
