# The move from the live C release to the Rust build, on a throwaway world (ORD-45, v5 bridge).
# Runs on nelsonlaptop in its desktop session (remote-build.ps1), never on Nelson's world: its own
# label, flight folder, log, programs.conf, TEMP and no ORDOS, as ordos's regress harness isolates.
#   v5-proof.ps1 -OldDir <installed C release folder> -Dev <ordos-dev.exe> -Probe <move-proof.exe>
#       -Tool <v5-proof-tool.exe (proof/v5-tool)> -Pty <ordos entry/regress/win32-pty.ps1>
#       -ConPty <a build-fetched conpty folder> -Root <run folder> [-ScrollLines 3000] [-Window]
# -Window also attaches an at-terminal window (the release's own window.exe, a cells client) to
# session beta, keeps it through the bridge's detach, and shows it still draws and takes typed
# input after the move. It is a real window with keys sent to it: run it only on a PC nobody is
# near (where-nelson), in that PC's desktop session.
# Run it from a folder Defender skips (the sessions' Temp\claude scratch), and never copy the
# release's own files: Defender convicts copies of its conpty.dll (kb defender-exclusions).
param(
    [Parameter(Mandatory)][string]$OldDir,
    [Parameter(Mandatory)][string]$Dev,
    [Parameter(Mandatory)][string]$Probe,
    [Parameter(Mandatory)][string]$Tool,
    [Parameter(Mandatory)][string]$Pty,
    [Parameter(Mandatory)][string]$ConPty,
    [Parameter(Mandatory)][string]$Root,
    [int]$ScrollLines = 3000,
    [switch]$Window
)
$ErrorActionPreference = 'Continue'
New-Item -ItemType Directory -Force $Root, "$Root\temp", "$Root\flight", "$Root\set" | Out-Null
$LogFile = "$Root\proof.log"
function Log([string]$m) { $line = "$((Get-Date).ToString('HH:mm:ss.fff')) $m"; Add-Content -LiteralPath $LogFile -Value $line; Write-Output $line }

# The isolation.
$env:ORDOS_FLIGHT_DIR = "$Root\flight"
$env:ORDOS_LOG = "$Root\ordos.log"
$env:ORDOS_PROGRAMS_CONF = "$Root\programs.conf"
Remove-Item Env:ORDOS_PROGRAMS_TABLE, Env:ORDOS, Env:TMUX, Env:TMUX_PANE -ErrorAction SilentlyContinue
$env:TEMP = "$Root\temp"; $env:TMP = "$Root\temp"
$W = 'v5p' + (Get-Random -Minimum 1000 -Maximum 9999)

# The old build runs from its own installed folder: a copy of its conpty.dll elsewhere is
# quarantined by Defender on nelsonlaptop (its panes then use Windows' own console, which the
# C cannot hand over). Its short path has no spaces, for the pseudo-console's command line.
$Old = (New-Object -ComObject Scripting.FileSystemObject).GetFolder($OldDir).ShortPath
$O = "$Old\ordos.exe"

# A folder for a new build: its ordos.exe, the console host beside it, and a record whose only
# changed role is sessions.
function Stage([string]$dir, [string]$exe, [string]$build) {
    New-Item -ItemType Directory -Force $dir | Out-Null
    Copy-Item -LiteralPath $exe "$dir\ordos.exe"
    # The console host the build fetched, never a copy of the release's (kb defender-exclusions).
    foreach ($f in 'conpty.dll', 'OpenConsole.exe') { Copy-Item -LiteralPath "$ConPty\$f" $dir }
    $r = Get-Content "$Old\roles.json" -Raw | ConvertFrom-Json
    $r.build = $build
    $r.roles.sessions.inputs = $build
    [IO.File]::WriteAllText("$dir\roles.json", ($r | ConvertTo-Json -Depth 20), (New-Object Text.UTF8Encoding $false))
}
Stage "$Root\rust" $Dev 'ord-45-rust-dev'
Stage "$Root\probeA" $Probe 'r5-move-proof-a'
Stage "$Root\probeB" $Probe 'r5-move-proof-b'

function OldC { $out = & $O -L $W @args 2>&1 | Out-String; "[$LASTEXITCODE] $($out.TrimEnd())" }
function RustC { $out = & "$Root\rust\ordos.exe" -L $W @args 2>&1 | Out-String; "[$LASTEXITCODE] $($out.TrimEnd())" }

Log "world $W; old $O; new $Root\rust\ordos.exe"
Log "old version: $(& $O version 2>&1 | Select-Object -First 1)"

# The world: two sessions, three tabs, a split, programs that keep printing, scrollback, a set.
$scroll = '1..' + $ScrollLines + ' | ForEach-Object { ''scroll line '' + $_ }; while ($true) { Start-Sleep 60 }'
$tick = '$i = 0; while ($true) { $i++; ''tick '' + $i; Start-Sleep 1 }'
$right = '$i = 0; while ($true) { $i++; ''right '' + $i; Start-Sleep 2 }'
Log "start: $(OldC start-server ';' option set -g history-limit 10000 ';' option set -g '@session-set-dir' "$Root\set" ';' session new -d -s alpha -x 160 -y 50 -n scroll powershell.exe -NoProfile -Command $scroll)"
Log "tab: $(OldC tab new -d -t alpha -n counter powershell.exe -NoProfile -Command $tick)"
Log "split: $(OldC pane split -d -h -t alpha:counter powershell.exe -NoProfile -Command $right)"
Log "beta: $(OldC session new -d -s beta -n idle)"
Start-Sleep 4
Log "copy mode: $(OldC pane copy-mode -u -t alpha:scroll) $(OldC pane send-keys -t alpha:scroll -X cursor-up) $(OldC pane send-keys -t alpha:scroll -X cursor-up)"

# Held waits: a command client and a tool of the live release.
$cmdOut = "$Root\cmd-wait.txt"
$cmdWait = Start-Process -FilePath $O -ArgumentList '-L', $W, 'channel', 'wait', 'cmdch' -NoNewWindow -PassThru -RedirectStandardOutput $cmdOut -RedirectStandardError "$Root\cmd-wait.err"
$toolWait = Start-Process -FilePath $Tool -ArgumentList $W, 'toolch', "$Root\tool.log" -NoNewWindow -PassThru
# The handles kept, so each exit code can be read once it has ended.
$null = $cmdWait.Handle; $null = $toolWait.Handle
Log "held: command client pid $($cmdWait.Id), tool pid $($toolWait.Id)"

# A plainly attached terminal client, in a pseudo-console.
$attach = Start-Process -FilePath powershell.exe -ArgumentList '-NoProfile', '-File', $Pty, '-Command', "`"$O -L $W session attach -t alpha`"", '-Cols', '120', '-Rows', '40', '-ResizeFile', "$Root\resize.txt" -NoNewWindow -PassThru
for ($n = 0; $n -lt 100; $n++) { $c = OldC client list -F '#{client_name}'; if ($c -match 'client-') { break }; Start-Sleep -Milliseconds 100 }
Log "clients: $(OldC client list -F '#{client_name} pid=#{client_pid} flags=#{client_flags} term=#{client_termname} session=#{client_session}')"
Start-Sleep 3

# The window: the release's own window.exe, run from its install folder, on session beta.
$win = $null
if ($Window) {
    Add-Type -AssemblyName System.Drawing
    Add-Type @'
using System; using System.Runtime.InteropServices;
public static class V5Win {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
}
'@
    $shell = New-Object -ComObject WScript.Shell
    $win = Start-Process -FilePath "$Old\window.exe" -ArgumentList '--world', $W, '--session', 'beta', '--no-create' -PassThru
    $null = $win.Handle
    for ($n = 0; $n -lt 150; $n++) { if ((OldC client list -F '#{client_pid}') -match "\b$($win.Id)\b") { break }; Start-Sleep -Milliseconds 200 }
    for ($n = 0; $n -lt 50 -and (Get-Process -Id $win.Id -ErrorAction SilentlyContinue).MainWindowHandle -eq 0; $n++) { Start-Sleep -Milliseconds 200 }
    Log "window: pid $($win.Id), clients $(OldC client list -F '#{client_name} pid=#{client_pid} flags=#{client_flags} session=#{client_session}')"
}
# The window's picture as it draws it (PrintWindow, full content), saved and hashed.
function Shot([string]$name) {
    $h = (Get-Process -Id $win.Id -ErrorAction SilentlyContinue).MainWindowHandle
    if (-not $h) { Add-Content -LiteralPath $LogFile -Value "shot $name`: no window"; return '' }
    $r = New-Object V5Win+RECT
    [V5Win]::GetWindowRect($h, [ref]$r) | Out-Null
    $bmp = New-Object Drawing.Bitmap ([Math]::Max(1, $r.R - $r.L)), ([Math]::Max(1, $r.B - $r.T))
    $g = [Drawing.Graphics]::FromImage($bmp); $dc = $g.GetHdc()
    $ok = [V5Win]::PrintWindow($h, $dc, 2)
    $g.ReleaseHdc($dc); $g.Dispose()
    $file = "$Root\window-$name.png"; $bmp.Save($file); $bmp.Dispose()
    $hash = (Get-FileHash $file -Algorithm SHA256).Hash.Substring(0, 12)
    # Logged to the file only: the hash alone is this function's value.
    Add-Content -LiteralPath $LogFile -Value "$((Get-Date).ToString('HH:mm:ss.fff')) shot $name`: $($r.R - $r.L)x$($r.B - $r.T) printed=$ok $hash"
    $hash
}
# A line typed into the window (it has the keyboard focus first), then looked for in its pane.
function TypeLine([string]$text, [scriptblock]$c) {
    $h = (Get-Process -Id $win.Id -ErrorAction SilentlyContinue).MainWindowHandle
    if ($h) { [V5Win]::SetForegroundWindow($h) | Out-Null }
    $null = $shell.AppActivate($win.Id)
    Start-Sleep -Milliseconds 500
    $shell.SendKeys("echo $text{ENTER}")
    $seen = $false
    for ($n = 0; $n -lt 50 -and -not $seen; $n++) {
        Start-Sleep -Milliseconds 200
        $seen = [bool]((& $c pane capture -p -t beta:idle) -split "`n" | Where-Object { $_ -match "^$text" })
    }
    Log "typed $text`: reached the pane $seen"
}
if ($win) {
    TypeLine 'TYPED-BEFORE-MOVE' ${function:OldC}
    $null = Shot 'before'
}

function State([string]$who, [scriptblock]$c) {
    Log "$who server: $(& $c message show -p '#{pid} #{version} #{server_upgrade}')"
    Log "$who sessions: $(& $c session list -F '#{session_name} tabs=#{session_tabs} attached=#{session_attached}')"
    Log "$who panes: $(& $c pane list -a -F '#{session_name}:#{tab_index}.#{pane_index} #{pane_id} pid=#{pane_pid} cmd=#{pane_current_command} hist=#{history_size} mode=#{pane_in_mode}/#{pane_mode} pos=#{scroll_position} cur=#{copy_cursor_x},#{copy_cursor_y} dead=#{pane_dead}')"
    $cap = & $c pane capture -p -J -S -3000 -t alpha:scroll
    Log "$who scroll pane: $(($cap | Measure-Object -Line).Lines) lines, first '$((($cap | Select-String 'scroll line' | Select-Object -First 1).Line))', last '$((($cap | Select-String 'scroll line' | Select-Object -Last 1).Line))'"
    $t = & $c pane capture -p -t alpha:counter.0
    $r = & $c pane capture -p -t alpha:counter.1
    Log "$who ticking: '$((($t | Select-String 'tick' | Select-Object -Last 1).Line))' '$((($r | Select-String 'right' | Select-Object -Last 1).Line))'"
    $m = (& $c pane capture -p -M -t alpha:scroll) -split "`n" | Select-Object -First 2
    Log "$who copy mode's screen: '$($m -join ' | ')'"
    Log "$who set: $((Get-ChildItem "$Root\set" -Recurse -File | ForEach-Object { "$($_.Name)@$($_.LastWriteTime.ToString('HH:mm:ss'))" }) -join ' ')"
}
State 'before' ${function:OldC}

function Run-Move([string]$folder, [string]$what) {
    $p = Start-Process -FilePath $O -ArgumentList 'move', '--report', 'json', '--world', $W, $folder -NoNewWindow -PassThru -RedirectStandardOutput "$Root\move-$what.json" -RedirectStandardError "$Root\move-$what.err"
    if (-not $p.WaitForExit(180000)) { Log "move $what still running after 180 s"; Stop-Process -Id $p.Id -Force }
    Log "move $what exit $($p.ExitCode): $(Get-Content "$Root\move-$what.json" -Raw) $(Get-Content "$Root\move-$what.err" -Raw)"
}

$env:R5_ANSWER_WAIT = '2000'
# 1. With the plain client attached: the stream recorded, then the real move refused.
Run-Move "$Root\probeA" 'probe-attached'
Log "probe A read: $(Get-Content "$Root\probeA\read.txt" -Raw)"
Run-Move "$Root\rust" 'rust-attached'
State 'after-refused' ${function:OldC}
Log "clients after refusal: $(OldC client list -F '#{client_name} pid=#{client_pid}')"

# 2. The bridge's step 2: detach every client but windows, tools and command clients.
$rows = (OldC client list -F '#{client_name} #{client_pid}') -replace '^\[\d+\] ', '' -split "`r?`n" | Where-Object { $_ -match '\S' }
foreach ($row in $rows) {
    $n, $cpid = $row -split ' '
    if ($win -and $cpid -eq "$($win.Id)") { Log "keep the window's $n"; continue }
    Log "detach $n`: $(OldC client detach -t $n)"
}
$attach.WaitForExit(10000) | Out-Null
Log "attached client ended: $($attach.HasExited)"

# 3. The stream again, then the move onto the Rust build.
Run-Move "$Root\probeB" 'probe'
Log "probe B read: $(Get-Content "$Root\probeB\read.txt" -Raw)"
Run-Move "$Root\rust" 'rust'
Start-Sleep 3
State 'after (rust client)' ${function:RustC}
State 'after (old client)' ${function:OldC}
$srv = Get-CimInstance Win32_Process -Filter "Name='ordos.exe'" | Where-Object { $_.CommandLine -match [regex]::Escape($W) -or $_.CommandLine -match ' -D ' } | Where-Object { $_.ExecutablePath -like "$Root*" }
foreach ($s in $srv) { Log "server process $($s.ProcessId): $($s.ExecutablePath) $($s.CommandLine)" }

# The window after the move: still running, still the new server's client, drawing and typed into.
if ($win) {
    Log "window after the move: running $(-not $win.HasExited); clients $(RustC client list -F '#{client_name} pid=#{client_pid} flags=#{client_flags} session=#{client_session}')"
    Start-Sleep 2
    $a = Shot 'after'
    TypeLine 'TYPED-AFTER-MOVE' ${function:RustC}
    Start-Sleep 2
    $b = Shot 'after-typed'
    Log "window drew the typed line: $([bool]($a -and $b -and $a -ne $b)) ($a, $b)"
    # The window's own word: wait-shown answers once it has presented every Draw sent before
    # the ask (its Shown), which no picture of the screen can stand in for.
    $sw = Start-Process -FilePath "$Root\rust\ordos.exe" -ArgumentList '-L', $W, 'window', 'wait-shown', '-t', 'beta' -NoNewWindow -PassThru -RedirectStandardOutput "$Root\shown.txt" -RedirectStandardError "$Root\shown.err"
    if ($sw.WaitForExit(15000)) {
        Log "window showed the new build's Draws: exit $($sw.ExitCode) '$((Get-Content "$Root\shown.txt" -Raw))' '$((Get-Content "$Root\shown.err" -Raw))'"
    } else {
        Log "window showed the new build's Draws: no answer in 15 s"
        Stop-Process -Id $sw.Id -Force -ErrorAction SilentlyContinue
    }
    Log "redraw asked: $(RustC client refresh -t $((RustC client list -F '#{client_name}') -replace '^\[\d+\] ', ''))"
    Start-Sleep 2
    $c = Shot 'after-refresh'
    Log "window drew after a redraw: $([bool]($b -and $c -and $b -ne $c)) ($b, $c)"
}

# 4. The waits answered by the Rust server; a new tab made there.
Log "held still waiting: command $(-not $cmdWait.HasExited), tool $(-not $toolWait.HasExited)"
Log "signal cmdch: $(RustC channel wait -S cmdch)"
Log "signal toolch: $(RustC channel wait -S toolch)"
$cmdWait.WaitForExit(10000) | Out-Null; $toolWait.WaitForExit(10000) | Out-Null
Log "command client: exited $($cmdWait.HasExited) code $($cmdWait.ExitCode) out '$(Get-Content $cmdOut -Raw)' err '$(Get-Content "$Root\cmd-wait.err" -Raw)'"
Log "tool: exited $($toolWait.HasExited) code $($toolWait.ExitCode) log '$(Get-Content "$Root\tool.log" -Raw)'"
Log "new tab: $(RustC tab new -d -t beta -n made-after) $(RustC session list -F '#{session_name} tabs=#{session_tabs}') $(RustC tab list -a -F '#{session_name}:#{tab_index}:#{tab_name}')"
Start-Sleep 2
Log "ticking later: $((RustC pane capture -p -t alpha:counter.0) -split "`n" | Select-String 'tick' | Select-Object -Last 1)"

# 5. End the throwaway world and anything left from this run.
Log "end: $(RustC ordos end) / $(OldC ordos end)"
Start-Sleep 2
Get-CimInstance Win32_Process | Where-Object { $_.ExecutablePath -like "$Root*" -or $_.CommandLine -match "ordos-[^ ]*-$W|-L $W " } | ForEach-Object { Log "left running: $($_.ProcessId) $($_.ExecutablePath)"; Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
foreach ($p in @($cmdWait, $toolWait, $attach, $win) | Where-Object { $_ }) { if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue } }
Log 'done'
