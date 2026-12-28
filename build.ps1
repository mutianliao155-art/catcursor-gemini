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
$zigCmd = Get-Command zig -CommandType Application -ErrorAction SilentlyContinue
if ($zigCmd) { $candidates += $zigCmd.Source }

$zigPath = $candidates | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Leaf) } | Select-Object -First 1
if (-not $zigPath) {
    Write-Error 'Zig executable not found. Pass -Zig <path>, set ZIG_EXE, or add Zig to PATH.' -ErrorAction Continue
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
    'c++', '-target', 'x86_64-windows-gnu', '-mcpu=x86_64',
    '-O2', '-g', '-std=c++17', '-Wl,--subsystem,windows', '-municode',
    '-DUNICODE', '-D_UNICODE',
    'src\main.cpp',
    '-luser32', '-lgdi32', '-lshell32', '-lpsapi', '-ladvapi32', '-lole32', '-lwindowscodecs',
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
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
    Write-Error 'Build succeeded but build\catcursor.exe was not produced.' -ErrorAction Continue
    exit 3
}

# Verify IMAGE_SUBSYSTEM_WINDOWS_GUI in the PE32 or PE32+ optional header.
try {
    $reader = [System.IO.BinaryReader]::new([System.IO.File]::OpenRead($exe))
    try {
        $stream = $reader.BaseStream
        if ($stream.Length -lt 64 -or $reader.ReadUInt16() -ne 0x5A4D) {
            throw 'Invalid DOS header.'
        }
        $stream.Position = 0x3C
        $peOffset = [long]$reader.ReadUInt32()
        if ($peOffset -lt 64 -or $peOffset + 24 -gt $stream.Length) {
            throw 'Invalid PE header offset.'
        }
        $stream.Position = $peOffset
        if ($reader.ReadUInt32() -ne 0x00004550) {
            throw 'Invalid PE signature.'
        }
        $stream.Position = $peOffset + 20
        $optionalSize = $reader.ReadUInt16()
        $optionalOffset = $peOffset + 24
        if ($optionalSize -lt 70 -or $optionalOffset + $optionalSize -gt $stream.Length) {
            throw 'Invalid PE optional header size.'
        }
        $stream.Position = $optionalOffset
        $magic = $reader.ReadUInt16()
        if ($magic -ne 0x10B -and $magic -ne 0x20B) {
            throw 'Unsupported PE optional header format.'
        }
        $stream.Position = $optionalOffset + 68
        $subsystem = $reader.ReadUInt16()
        Write-Output ("PE Subsystem={0}" -f $subsystem)
        if ($subsystem -ne 2) {
            throw ("Expected PE Subsystem=2 (Windows GUI), got {0}." -f $subsystem)
        }
    }
    finally {
        $reader.Dispose()
    }
}
catch {
    Write-Error ("PE verification failed: {0}" -f $_.Exception.Message) -ErrorAction Continue
    exit 4
}
Get-Item -LiteralPath $exe | Select-Object FullName, Length, LastWriteTime | Format-List
