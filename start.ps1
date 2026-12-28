param(
    [switch]$Build,
    [switch]$Restore,
    [switch]$SelfTest,
    [switch]$Bench,
    [int]$BenchSeconds = 4
)

# Launch helper for PRJ-001 CatCursor (Windows).
# Examples:
#   .\start.ps1                # launch the desktop cat (builds first if exe is missing)
#   .\start.ps1 -Build         # force a rebuild, then launch
#   .\start.ps1 -SelfTest      # run the built-in self-test
#   .\start.ps1 -Restore       # restore the user's original mouse cursors
#   .\start.ps1 -Bench -BenchSeconds 4

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$rootExe = Join-Path $root 'catcursor.exe'
$buildExe = Join-Path $root 'build\catcursor.exe'
$buildScript = Join-Path $root 'build.ps1'

if (-not $Build -and (Test-Path -LiteralPath $rootExe -PathType Leaf)) {
    $exe = $rootExe
} else {
    $exe = $buildExe
}

if ($Build -or -not (Test-Path -LiteralPath $exe -PathType Leaf)) {
    if (-not (Test-Path -LiteralPath $buildScript -PathType Leaf)) {
        Write-Error "catcursor.exe not found and build.ps1 is not present in $root."
        exit 1
    }
    & $buildScript
    if ($LASTEXITCODE -ne 0) {
        Write-Error "Build failed with exit code $LASTEXITCODE."
        exit $LASTEXITCODE
    }
    $exe = $buildExe
}

if ($Restore) {
    & $exe --restore
    exit $LASTEXITCODE
}
if ($SelfTest) {
    & $exe --self-test
    exit $LASTEXITCODE
}
if ($Bench) {
    & $exe --bench $BenchSeconds
    exit $LASTEXITCODE
}

Start-Process -FilePath $exe -WorkingDirectory $root
Write-Output "CatCursor started: $exe"
