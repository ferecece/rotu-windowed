Add-Type @"
using System;using System.Runtime.InteropServices;
public class W{[DllImport("user32.dll")]public static extern int GetWindowLong(IntPtr h,int i);[DllImport("user32.dll")]public static extern bool GetWindowRect(IntPtr h,out R r);public struct R{public int l,t,r,b;}}
"@
$p=Start-Process "C:\Games\The Incredibles ROTU\INCROTU.exe" -WorkingDirectory "C:\Games\The Incredibles ROTU" -PassThru
foreach($t in 5,10,15,20,25,30,35,40,50,60){Start-Sleep 5; $p.Refresh(); if($p.HasExited){"t~$t exited code $($p.ExitCode)";break}; $h=$p.MainWindowHandle; $r=New-Object W+R; [void][W]::GetWindowRect($h,[ref]$r); "t~$t style=0x{0:X8} rect={1},{2} {3}x{4}" -f [W]::GetWindowLong($h,-16),$r.l,$r.t,($r.r-$r.l),($r.b-$r.t)}
Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue; Start-Sleep 1
Get-Content "C:\Games\The Incredibles ROTU\windowed_hook.log" | Select-String "Reset|CreateDevice:|AV:|styled|ChangeDisp" | Select-Object -First 30
