# PACEBORNE: Formula - Windows x64 package builder
#
#   powershell -ExecutionPolicy Bypass -File tools/package_win.ps1 [-OutDir <dir>]
#
# -OutDir defaults to dist/. tools/verify.py passes a scratch directory so the
# "delivered layout actually runs" gate can test a package without clobbering dist/.
#
# Produces dist/paceborne-formula-<version>-win64-avx2-static.zip containing the static
# exe plus exactly the assets the game loads at runtime:
#   assets/maps/**          map authoring data + baked .rushmap
#   assets/models/cars/     baked car visuals (.cvb)
#   assets/audio/           DSP tuning tables (read at startup by src/audio/AudioBridge.h)
#   assets/import/textures/ the four CC0 surface sets referenced by geometry.cpp
#   assets/cars/            CarSpec data for --lap-sim
#   CREDITS.txt             CC BY / ODbL attribution (required by the licences)
#
# It deliberately does NOT ship assets/import/*.glb (source models) or the
# .cvb build pipeline; those live in the repo only. It also never ships the test
# binary (apex-tests.exe lives in the build tree, see docs/architecture.md §8.1).

param(
    [string]$OutDir = ""
)

$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent $PSScriptRoot
Set-Location $repo

$exe = Join-Path $repo "build-static-avx2\apex-rush.exe"
if (-not (Test-Path $exe)) {
    throw "missing $exe - configure+build with: cmake --build --preset release-static-avx2"
}

$version = (Select-String -Path (Join-Path $repo "CMakeLists.txt") `
        -Pattern 'project\(ApexRushOnline VERSION ([0-9.]+)').Matches[0].Groups[1].Value
$name = "paceborne-formula-$version-win64-avx2-static"
$dist = if ($OutDir) { $OutDir } else { Join-Path $repo "dist" }
if (-not (Test-Path $dist)) { New-Item -ItemType Directory -Path $dist -Force | Out-Null }
$stage = Join-Path $dist $name
$zip = Join-Path $dist "$name.zip"

if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
if (Test-Path $zip) { Remove-Item $zip -Force }
New-Item -ItemType Directory -Path $stage -Force | Out-Null

# --- exe -------------------------------------------------------------------
Copy-Item $exe $stage

# The package ships the game only. Test entry points live in apex-tests.exe in
# the build tree (docs/architecture.md §8.1) and must never reach a player.
$leaked = Get-ChildItem $stage -Recurse -Filter "apex-tests*" -ErrorAction SilentlyContinue
if ($leaked) {
    throw "test binary must not be packaged: $($leaked[0].Name)"
}

# --- assets ----------------------------------------------------------------
function Copy-Asset([string]$relative) {
    $src = Join-Path $repo $relative
    if (-not (Test-Path $src)) { throw "missing asset: $relative" }
    $dst = Join-Path $stage $relative
    New-Item -ItemType Directory -Path (Split-Path -Parent $dst) -Force | Out-Null
    Copy-Item $src $dst -Recurse -Force
}

Copy-Asset "assets\maps"
Copy-Asset "assets\models\cars"
Copy-Asset "assets\cars"

# The DSP core reads these four tables at startup (src/audio/AudioBridge.h). They were
# absent from the v3.0.0 / v3.1.0 packages, so shipped builds came up with no audio while
# the repo-side --audio-selftest stayed green (it ran against the working tree).
# tools/verify.py now runs that selftest inside this exact layout, so a missing table fails.
foreach ($csv in @("tuning.csv", "engine_harmonics.csv", "events.csv", "engine_level.csv")) {
    if (-not (Test-Path (Join-Path $repo "assets\audio\$csv"))) {
        throw "missing audio table: assets/audio/$csv"
    }
}
Copy-Asset "assets\audio"

# Keep the material companions together with their CC0 attribution.
foreach ($surface in @("asphalt_pit_lane", "anti_slip_concrete", "gravel_floor_02", "leafy_grass")) {
    foreach ($layer in @("diff", "nor_gl", "arm")) {
        $tex = "${surface}_${layer}_1k.jpg"
        $src = Join-Path $repo "assets\import\textures\$tex"
        if (-not (Test-Path $src)) { throw "missing texture: $tex" }
    }
}
Copy-Asset "assets\import\textures"

# --- attribution -----------------------------------------------------------
Copy-Item (Join-Path $repo "CREDITS.txt") $stage
$readme = Join-Path $repo "docs\release-v3.2.0.md"
if (Test-Path $readme) { Copy-Item $readme (Join-Path $stage "RELEASE-NOTES.md") }

# Stale baked maps are a classic "why is my fix not showing" trap: every map dir
# must have a .rushmap newer than the newest csv mapconv actually bakes from.
# limits.csv is excluded on purpose - it is read at runtime by Game, not by
# mapconv, so touching it must not demand a reburn.
foreach ($map in Get-ChildItem (Join-Path $repo "assets\maps") -Directory) {
    $rush = Join-Path $repo ("assets\maps\" + $map.Name + ".rushmap")
    if (-not (Test-Path $rush)) {
        throw "missing baked map: assets/maps/$($map.Name).rushmap (run mapconv)"
    }
    $newestCsv = Get-ChildItem $map.FullName -Filter *.csv |
        Where-Object { $_.Name -ne "limits.csv" } |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if ($newestCsv -and $newestCsv.LastWriteTime -gt (Get-Item $rush).LastWriteTime) {
        throw "$($map.Name).rushmap is older than $($newestCsv.Name) - reburn with mapconv"
    }
    Copy-Item $rush (Join-Path $stage ("assets\maps\" + $map.Name + ".rushmap"))
}

# --- zip -------------------------------------------------------------------
Compress-Archive -Path (Join-Path $stage "*") -DestinationPath $zip -CompressionLevel Optimal

$exeMb = [math]::Round((Get-Item $exe).Length / 1MB, 2)
$zipMb = [math]::Round((Get-Item $zip).Length / 1MB, 2)
Write-Host ""
Write-Host "packaged $name"
Write-Host "  exe   $exeMb MB"
Write-Host "  zip   $zipMb MB"
Write-Host "  path  $zip"
