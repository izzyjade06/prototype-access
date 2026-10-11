#pragma once
#include <windows.h>
#include <cstdint>
#include <string>

// GFxValue as laid out in this engine: type at +0, payload at +8, 16 bytes.
struct GFxValue {
    int type;
    int pad;
    union { const char* str; const wchar_t* wstr; double num; bool b; };
};
constexpr int kTypeUndefined = 0, kTypeNull = 1, kTypeBool = 2, kTypeNumber = 3,
              kTypeString = 4, kTypeStringW = 5;

void Log(const char* fmt, ...);
void Speak(const std::string& text, bool interrupt);
std::string StripMarkup(const char* in);
std::string GFxToString(const GFxValue& v);

// Engine address helpers. Addresses are the Ghidra VAs (image base 0x10000000).
unsigned char* EngineAddr(uintptr_t va);
// Patches a 5-byte jmp at `va` after checking `expected` (the stolen bytes, which
// must be whole, position-independent instructions). Returns the trampoline that
// runs the stolen bytes and continues, or nullptr on mismatch.
void* InstallJmpHook(const char* name, uintptr_t va, const unsigned char* expected,
                     size_t stolen, void* detour);

// Replaces "$KEY" text-bible tokens with localised text. Game thread only.
std::string TranslateText(const std::string& s);

void InstallHud();
void StartHotkeys();
