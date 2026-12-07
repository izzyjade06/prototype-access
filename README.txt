Prototype Access - screen reader narration for Prototype

Needs Prototype Fix (its ASI loader and PreferLooseFiles = true).

Menus
- Screen titles, the selected item, option values, tabs and popups are spoken as you move.

In-game, spoken automatically
- Objectives, mission messages, hints and tutorials, with button icons read as button names.

Hotkeys (keyboard, or hold Back on the controller and press the button)
- F1 or Back + D-pad up: health and critical mass
- F2 or Back + D-pad right: evolution points
- F3 or Back + D-pad down: last objective message
- F4 or Back + D-pad left: alert and disguise status
- F5 or Back + A: timers and meters
- F6 or Back + B: locked target
- F7 or Back + X: repeat last hint
- F8 or Back + Y: current button prompt
- F9 or Back + right stick click: objective beacon on or off
- F10 or Back + left bumper: where is the objective (clock direction, distance, above or below)
- Shift + F10 or Back + left stick click: next objective marker
- F11 or Back + right bumper: turn the camera to face the objective
- Shift + F11: camera lock on or off (keeps facing the objective)
- Hold Back + right bumper: camera lock while held
A quick tap of Back on its own still reaches the game.

Beacon: pans toward the objective, high pitch in front and low behind, faster when closer,
and a rising double chirp when you face it.

Dev menu: if UnlockDevMenu = true in prototype_fix.ini, this mod unlocks it (Prototype Fix
can't on this version of the game).

Files
- PrototypeAccess.asi: the plugin. It writes PrototypeAccess.log next to itself.
- prism.dll: Prism 0.18.3, 32-bit (speech to NVDA and other screen readers).
- art\hud\protomain.gfx, protomainmenu.gfx, protoingamepause.gfx, protonewpopup.gfx: menu files with narration added.
- prism_orca_bridge.dll, prism_speech_dispatcher_bridge.dll and the wine folder: Prism's Wine bridges, Linux and Steam Deck only.

Linux / Steam Deck (Proton): set this Steam launch option so Proton can find the bridges:
WINEDLLPATH="$STEAM_COMPAT_INSTALL_PATH/wine" %command%

Uninstall: delete the files listed above. The originals inside the game's archives are untouched.

Status
- Work in progress. The menus and the hotkeys above work; more is planned. Reports are welcome as
  GitHub issues.

Building
- This repository holds only our own code and patches, no game files. The narrated menu files are
  built from your own copy of the game: extract the stock .gfx menu files from art.rcf, export their
  ActionScript with JPEXS Free Flash Decompiler (ffdec), apply the patches in patches/ to those
  scripts, then tools/build-gfx.ps1 repacks them with ffdec and copies them into the game.
  The plugin builds with CMakeLists.txt (32-bit).

Credits
- Prism (speech) and Prototype Fix (the ASI loader this needs) belong to their authors.
- This mod was written primarily by Claude Code (Anthropic's AI coding tool), directed and tested by
  izzyjade06.

License
- MIT, see LICENSE. The patches only add lines to the game's menu scripts; the game's own files stay
  the property of their owners.
