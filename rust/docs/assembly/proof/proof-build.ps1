# The landed world's --locked release build (ix/launcher main with ix/ix's Cargo.lock), in the warm
# folder the branch-heads run filled under the desktop's CARGO_HOME. A watchdog ends cargo's own process
# tree the moment a crate that run already compiled (same name, version and source in both locks)
# shows Compiling, and prints Cargo's Dirty reason for it. Never lets a cold build run on.
$ErrorActionPreference = 'Continue'
$env:CARGO_NET_GIT_FETCH_WITH_CLI = 'true'
$env:GIT_CONFIG_COUNT = '1'; $env:GIT_CONFIG_KEY_0 = 'http.followRedirects'; $env:GIT_CONFIG_VALUE_0 = 'true'
$env:GIT_TERMINAL_PROMPT = '0'
Remove-Item Env:CARGO_HOME, Env:CARGO_BUILD_BUILD_DIR -ErrorAction SilentlyContinue
$root = 'D:\agents\ord45-final'
New-Item -ItemType Directory -Force $root | Out-Null
function Fresh($url, $dir) {
  if (Test-Path (Join-Path $dir '.git')) { git -C $dir fetch -q origin main; git -C $dir checkout -q -f --detach FETCH_HEAD; git -C $dir clean -fdxq }
  else { git clone -q $url $dir }
}
$l = Join-Path $root 'launcher'; $x = Join-Path $root 'ix'
Fresh 'https://forgejo.romaine.life/ix/launcher' $l
Fresh 'https://forgejo.romaine.life/ix/ix' $x
"launcher main $(git -C $l rev-parse --short=8 HEAD), ix/ix main $(git -C $x rev-parse --short=8 HEAD)"
Copy-Item (Join-Path $x 'Cargo.lock') (Join-Path $l 'Cargo.lock') -Force

# What must be Fresh: every package of the earlier run's lock found again, same version and source.
function Packages($file) {
  $set = @{}
  $name = $null; $ver = $null
  foreach ($line in Get-Content $file) {
    if ($line -match '^name = "(.+)"') { $name = $Matches[1]; $ver = $null }
    elseif ($line -match '^version = "(.+)"') { $ver = $Matches[1] }
    elseif ($line -match '^source = "(.+)"' -and $name) { $set["$name $ver"] = $Matches[1] }
  }
  $set
}
# mustfresh.py's list: same version and source in both locks with an identical whole dependency tree below
# (a changed dependency or a newly enabled optional one makes a unit the folder never held).
$now = Packages (Join-Path $l 'Cargo.lock')
$must = @{}
foreach ($k in Get-Content (Join-Path $root 'must-fresh.txt')) { if ($k) { $must[$k] = $true } }
"must be fresh: $($must.Count) of $($now.Count) locked packages"

$env:CARGO_TARGET_DIR = 'D:\agents\ci-suites\hub-builds\launcher\change-b-build'
$made = Join-Path $env:CARGO_TARGET_DIR 'x86_64-pc-windows-msvc\release\ordos-made'
New-Item -ItemType Directory -Force $made | Out-Null
# browser-test's Linux driver is skipped for this proof (it leaves the world; no cold fill): a cargo-zigbuild
# that does nothing comes first on PATH, and the kept folder holds a placeholder where the driver would be,
# which assemble copies as if built. The proof's output therefore has no real driver; it is never published.
$stub = Join-Path $root 'stub'
New-Item -ItemType Directory -Force $stub | Out-Null
if (-not (Test-Path (Join-Path $stub 'cargo-zigbuild.exe'))) {
  Set-Content (Join-Path $stub 'stub.rs') 'fn main() {}'
  rustc -O (Join-Path $stub 'stub.rs') -o (Join-Path $stub 'cargo-zigbuild.exe')
}
$env:PATH = "$stub;$env:PATH"
$driver = Join-Path $made 'browser-test-target\x86_64-unknown-linux-gnu\release\browser-test'
New-Item -ItemType Directory -Force (Split-Path $driver) | Out-Null
Set-Content $driver 'placeholder: the ORD-45 proof build skipped browser-test''s Linux driver'
"cargo-zigbuild for this run: $((Get-Command cargo-zigbuild).Source)"
# music-core's model: CI's finished made folder, reused as-is when its key (content only) still matches.
Get-ChildItem 'D:\agents\ci\cache\cargo-target\ordos-ordos' -Recurse -Depth 5 -Directory -Filter 'music-core-*' -ErrorAction SilentlyContinue |
  Where-Object { Test-Path (Join-Path $_.FullName '.made') } | Select-Object -First 1 | ForEach-Object {
    if (-not (Test-Path (Join-Path $made $_.Name))) { Copy-Item $_.FullName (Join-Path $made $_.Name) -Recurse }
    "music-core made folder seeded: $($_.Name)"
  }
Set-Location $l
$log = Join-Path $root 'warm.log'
Remove-Item $log -ErrorAction SilentlyContinue
$p = Start-Process -FilePath cargo -ArgumentList 'build -v --release --locked --target x86_64-pc-windows-msvc --keep-going -j 8' `
  -RedirectStandardError $log -RedirectStandardOutput "$log.out" -NoNewWindow -PassThru
$seen = 0; $cold = $null
while (-not $p.HasExited) {
  Start-Sleep -Milliseconds 500
  $lines = @(Get-Content $log -ErrorAction SilentlyContinue)
  for ($i = $seen; $i -lt $lines.Count; $i++) {
    if ($lines[$i] -match '^\s+Compiling (\S+) v(\S+)') {
      $k = "$($Matches[1]) $($Matches[2])"
      if ($must.ContainsKey($k)) { $cold = $k; break }
    }
  }
  $seen = $lines.Count
  if ($cold) { taskkill /PID $p.Id /T /F 2>&1 | Select-Object -Last 1; break }
}
$p.WaitForExit()
$lines = @(Get-Content $log)
if ($cold) {
  "COLD: $cold was already compiled but shows Compiling; cargo's tree ended"
  $name = $cold.Split(' ')[0]
  $lines | Where-Object { $_ -match "Dirty $([regex]::Escape($name)) " } | Select-Object -First 2
}
$fresh = @($lines | Where-Object { $_ -cmatch '^\s+Fresh ' }).Count
$compiled = @($lines | Where-Object { $_ -cmatch '^\s+Compiling ' }).Count
"compiled $compiled of $($fresh + $compiled) crates ($fresh fresh)"
$lines | Where-Object { $_ -match '^(error|warning: unused)|^\s+--> |could not compile|failed to run custom|panicked|^\s+Finished' } | Select-Object -First 200
"warm exit $($p.ExitCode)"
