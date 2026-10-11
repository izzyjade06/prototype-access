#pragma once
#include <string>

// hud.cpp
std::string HudVar(const char* path);   // last value the engine set at a HUD path
bool GameFocused();
bool PadConnected();

// nav.cpp
void StartNav();
void NavSayWhere(bool next);            // speak the objective's direction and distance; next = cycle target
void NavToggleBeacon();
void NavToggleLock();                   // camera lock on/off (keeps facing the objective)
void NavFaceObjective();                // turn the camera to face the objective once
void NavHoldLock(bool held);            // camera lock while a controller combo is held
