# Sends hardware-scancode key presses (DirectInput sees these) to the focused game window.
# usage: sendkeys.ps1 Enter Down Down Escape ...
param([Parameter(ValueFromRemainingArguments)] [string[]] $Keys)
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class KS {
  [StructLayout(LayoutKind.Sequential)] struct KI { public ushort vk, scan; public uint flags, time; public IntPtr extra; }
  [StructLayout(LayoutKind.Explicit, Size=40)] struct IN { [FieldOffset(0)] public uint type; [FieldOffset(8)] public KI ki; }
  [DllImport("user32.dll")] static extern uint SendInput(uint n, IN[] i, int cb);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  public static void Key(ushort scan, bool ext, bool up) {
    var i = new IN[1]; i[0].type = 1; i[0].ki.scan = scan;
    i[0].ki.flags = 8u | (ext ? 1u : 0u) | (up ? 2u : 0u);
    SendInput(1, i, Marshal.SizeOf(typeof(IN)));
  }
}
"@
$map = @{ Enter=@(0x1C,$false); Escape=@(0x01,$false); Up=@(0x48,$true); Down=@(0x50,$true); Left=@(0x4B,$true); Right=@(0x4D,$true); Space=@(0x39,$false) }
$p = Get-Process prototypef -ErrorAction Stop
[KS]::SetForegroundWindow($p.MainWindowHandle) | Out-Null
Start-Sleep -Milliseconds 300
foreach ($k in $Keys) {
  $s = $map[$k]
  [KS]::Key([uint16]$s[0], $s[1], $false); Start-Sleep -Milliseconds 80
  [KS]::Key([uint16]$s[0], $s[1], $true);  Start-Sleep -Milliseconds 900
}
