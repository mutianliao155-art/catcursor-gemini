param(
    [string]$Zig = ''
)

# Reproducible build for PRJ-001 CatCursor.
# Requires Zig 0.13.0 (zig c++ / clang 18.1.6). The build intentionally does not
# invoke rc.exe/windres/zig rc: the app sets PerMonitorV2 DPI awareness in code
# and falls back to the default icon when IDI_APPICON is absent.

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
Set-Location -LiteralPath $root

$candidates = @()
if ($Zig) { $candidates += $Zig }
if ($env:ZIG_EXE) { $candidates += $env:ZIG_EXE }
$zigCmd = Get-Command zig -ErrorAction SilentlyContinue
if ($zigCmd) { $candidates += $zigCmd.Source }
$candidates += @(
    (Get-ChildItem -Path 'D:\AI\10-*\race-9a3f872e\ziglang\zig.exe' -ErrorAction SilentlyContinue |
        Select-Object -ExpandProperty FullName)
)

$zigPath = $candidates | Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
if (-not $zigPath) {
    Write-Error 'Zig executable not found. Pass -Zig <path> or set ZIG_EXE.'
    exit 2
}

$buildDir = Join-Path $root 'build'
New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
$env:ZIG_LOCAL_CACHE_DIR = Join-Path $buildDir '.zig-cache\local'
$env:ZIG_GLOBAL_CACHE_DIR = Join-Path $buildDir '.zig-cache\global'
New-Item -ItemType Directory -Force -Path $env:ZIG_LOCAL_CACHE_DIR, $env:ZIG_GLOBAL_CACHE_DIR | Out-Null
$logPath = Join-Path $buildDir 'build.log'
$errPath = Join-Path $buildDir 'build.err.log'

$zigArgs = @(
    'c++', '-O2', '-g', '-std=c++17', '-mwindows', '-municode',
    '-DUNICODE', '-D_UNICODE',
    'src\main.cpp',
    '-luser32', '-lgdi32', '-lshell32', '-lpsapi', '-ladvapi32',
    '-o', 'build\catcursor.exe'
)
$sw = [System.Diagnostics.Stopwatch]::StartNew()
if (Test-Path -LiteralPath (Join-Path $buildDir 'catcursor.exe')) {
    Remove-Item -LiteralPath (Join-Path $buildDir 'catcursor.exe') -Force
}
$proc = Start-Process -FilePath $zigPath -ArgumentList $zigArgs -WorkingDirectory $root `
    -RedirectStandardOutput $logPath -RedirectStandardError $errPath `
    -WindowStyle Hidden -Wait -PassThru
$code = $proc.ExitCode
$sw.Stop()

if (Test-Path -LiteralPath $logPath) {
    Get-Content -LiteralPath $logPath | ForEach-Object { Write-Output $_ }
}
if (Test-Path -LiteralPath $errPath) {
    Get-Content -LiteralPath $errPath | ForEach-Object { Write-Output $_ }
}
Write-Output ("build_exit={0} seconds={1:N1} zig={2}" -f $code, $sw.Elapsed.TotalSeconds, $zigPath)
if ($code -ne 0) { exit $code }
$exe = Join-Path $buildDir 'catcursor.exe'
if (-not (Test-Path -LiteralPath $exe)) {
    Write-Error 'Build succeeded but build\catcursor.exe was not produced.'
    exit 3
}
Get-Item -LiteralPath $exe | Select-Object FullName, Length, LastWriteTime | Format-List
