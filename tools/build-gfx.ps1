# Repacks the patched ActionScript into the game's menu files and copies them to the game.
# Stock .gfx files come from art.rcf, extracted to ~/prototype-decomp/rcf/art/hud.
$ErrorActionPreference = 'Stop'
$m   = Split-Path $PSScriptRoot
$as  = "$m\as"
$out = "$m\stage\art\hud"
$src = "$env:USERPROFILE\prototype-decomp\rcf\art\hud"
$ff  = "$env:USERPROFILE\tools\ffdec\ffdec.jar"
$game = "C:\Program Files (x86)\Steam\steamapps\common\Prototype\art\hud"

$patches = @{
  'protomain.gfx' = @(
    '\__Packages\focusmanager',    "$as\focusmanager.as",
    '\__Packages\stdpopupmodule',  "$as\stdpopupmodule.as",
    '\__Packages\datastorage',     "$as\datastorage.as",
    '\__Packages\screenmanager',   "$as\screenmanager.as")
  'protomainmenu.gfx' = @(
    '\frame_1\DoAction',           "$as\protomainmenu_frame1.as")
  'protonewpopup.gfx' = @(
    '\frame_1\DoAction',           "$as\newpopup_frame1.as")
  'protoingamepause.gfx' = @(
    '\__Packages\protoheader',     "$as\protoheader.as",
    '\DefineSprite_99_PauseOverlay\frame_1\DoAction', "$as\pauseoverlay_frame1.as")
}
New-Item -ItemType Directory -Force $out, $game | Out-Null
foreach ($f in $patches.Keys) {
  $log = java -jar $ff -replace "$src\$f" "$out\$f" @($patches[$f]) 2>&1 | Out-String
  if ($log -match 'not recognized|rror') { throw "$f failed:`n$log" }
  Copy-Item "$out\$f" $game
  "$f ok"
}
