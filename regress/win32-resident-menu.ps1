# A program that stays running and draws menus for the server (resident.c), in
# place of fzt-automate --serve, for win32-palette-resident.sh. It speaks the
# frames fzt-automate's serve.go describes on its standard input and output,
# and keeps what it is sent in Dir, the folder RESIDENT_DIR names:
#
#   starts          a line with this process's id as it starts
#   open-<id>       a menu's arguments, a line each, then its rows
#   dir-<id>        the folder the menu runs for, the caller's
#   pid-<id>        the process that ran menu <id>
#   input-<id>      what tmux sent the menu, each byte as two hex digits
#   size-<id>       the menu's columns and rows, after each resize
#   closed-<id>     appears when tmux closes the menu
#
# Each menu draws "menu <id> <arguments>" and what it has been sent, and ends on
# its keys: Enter prints the id of the row named in Dir/pick and exits 0 (a
# picker's, its arguments starting with pick, prints its first row),
# Escape (CSI 27 u) exits 130, q exits 130 and then says a new release has
# replaced this one, and ! ends the whole program with status 3.
$ErrorActionPreference = 'Stop'
$dir = $env:RESIDENT_DIR
$in = [Console]::OpenStandardInput()
$out = [Console]::OpenStandardOutput()
$utf8 = [Text.UTF8Encoding]::new($false)

# The test reads these files as they are written, and Windows refuses a write
# to a file another process has open, so each write is tried again.
function Keep([scriptblock]$write) {
    for ($i = 0; ; $i++) {
        try { & $write; return } catch { if ($i -ge 100) { throw } }
        Start-Sleep -Milliseconds 20
    }
}
function Save([string]$name, [string]$text) {
    Keep { [IO.File]::WriteAllText("$dir/$name", $text, $utf8) }
}
function Append([string]$name, [string]$line) {
    Keep { [IO.File]::AppendAllText("$dir/$name", "$line`n", $utf8) }
}

Append 'starts' $PID

function Read-Exactly([int]$n) {
    $buf = [byte[]]::new($n)
    $got = 0
    while ($got -lt $n) {
        $r = $in.Read($buf, $got, $n - $got)
        if ($r -le 0) { return $null }
        $got += $r
    }
    return , $buf
}

function Send-Frame([char]$kind, [uint32]$id, [byte[]]$payload) {
    $h = [byte[]]::new(9)
    $h[0] = [byte]$kind
    [BitConverter]::GetBytes($id).CopyTo($h, 1)
    [BitConverter]::GetBytes([uint32]$payload.Length).CopyTo($h, 5)
    $out.Write($h, 0, 9)
    if ($payload.Length) { $out.Write($payload, 0, $payload.Length) }
    $out.Flush()
}

function Send-Exit([uint32]$id, [int]$code, [string]$stdout) {
    $p = [BitConverter]::GetBytes([uint32]$code) + $utf8.GetBytes($stdout)
    Send-Frame 'X' $id $p
}

$menus = @{}

function Draw([uint32]$id) {
    $m = $menus[$id]
    $text = "$([char]27)[H$([char]27)[2Jmenu $id $($m.args -join ' ')`r`ngot $($m.got)"
    Send-Frame 'D' $id $utf8.GetBytes($text)
}

function Pick-Row([string]$rows) {
    $want = [IO.File]::ReadAllText("$dir/pick", $utf8).Trim()
    foreach ($row in $rows -split "`n") {
        $f = $row -split "`t"
        if ($f.Length -ge 5 -and $f[1] -eq $want) { return $f[4] }
    }
    return ''
}

while ($true) {
    $h = Read-Exactly 9
    if ($null -eq $h) { exit 0 }
    $kind = [char]$h[0]
    $id = [BitConverter]::ToUInt32($h, 1)
    $len = [BitConverter]::ToUInt32($h, 5)
    $p = if ($len) { Read-Exactly $len } else { [byte[]]::new(0) }
    switch ($kind) {
        'O' {
            $cols = [BitConverter]::ToUInt32($p, 0)
            $rowsN = [BitConverter]::ToUInt32($p, 4)
            $argc = [BitConverter]::ToUInt32($p, 8)
            $at = 12
            $a = @()
            for ($i = 0; $i -lt $argc; $i++) {
                $n = [BitConverter]::ToUInt32($p, $at); $at += 4
                $a += $utf8.GetString($p, $at, $n); $at += $n
            }
            $n = [BitConverter]::ToUInt32($p, $at); $at += 4
            $rows = $utf8.GetString($p, $at, $n); $at += $n
            $cwd = ''
            if ($at + 4 -le $p.Length) {
                $n = [BitConverter]::ToUInt32($p, $at); $at += 4
                $cwd = $utf8.GetString($p, $at, $n)
            }
            Save "dir-$id" $cwd
            $menus[$id] = @{ args = $a; rows = $rows; got = '' }
            Save "pid-$id" "$PID"
            Save "size-$id" "$cols $rowsN"
            Save "open-$id" (($a -join "`n") + "`n" + $rows)
            Draw $id
        }
        'I' {
            $m = $menus[$id]
            if ($null -eq $m) { continue }
            Append "input-$id" (($p | ForEach-Object { $_.ToString('x2') }) -join '')
            $s = $utf8.GetString($p)
            if ($s -eq "`r") {
                $menus.Remove($id)
                if ($m.args[0] -eq 'pick') {
                    Send-Exit $id 0 ((($m.rows -split "`n")[0]) + "`n")
                } else {
                    Send-Exit $id 0 ((Pick-Row $m.rows) + "`n")
                }
            } elseif ($s -eq "$([char]27)[27u") {
                $menus.Remove($id)
                Send-Exit $id 130 ''
            } elseif ($s -eq 'q') {
                $menus.Remove($id)
                Send-Exit $id 130 ''
                Send-Frame 'Q' 0 ([byte[]]::new(0))
            } elseif ($s -eq '!') {
                exit 3
            } else {
                $m.got += $s
                Draw $id
            }
        }
        'R' {
            $c = [BitConverter]::ToUInt32($p, 0)
            $r = [BitConverter]::ToUInt32($p, 4)
            Save "size-$id" "$c $r"
        }
        'C' {
            $menus.Remove($id)
            Save "closed-$id" ''
        }
    }
}
