[CmdletBinding()]
param(
    [switch]$NoHelper,          # leave out the helper's test, the only one that uses the graphics card (about a minute)
    [string[]]$ClientImages     # FFXiMain.dll as unpacked images (not distributed): the tests that search the game's code need them.
                                # Without it, the environment variable XIRIS_CLIENT_IMAGES names them (separated by ;)
)
# Builds (scripts\Build.ps1 -Tests) and runs every offline test. The exit code is the number that failed or could not run.
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
& (Join-Path $PSScriptRoot 'Build.ps1') -Tests
$bin = Join-Path $repo 'build\renderer-tests\RelWithDebInfo'
$tests = @(
    @{ Name = 'look settings'; Run = "$bin\look-settings-tests.exe" },
    @{ Name = 'VR settings'; Run = "$bin\vr-settings-tests.exe" },
    @{ Name = 'VR camera'; Run = "$bin\vr-camera-tests.exe" },
    @{ Name = 'VR host read'; Run = "$bin\vr-host-read-tests.exe" },
    @{ Name = 'body fade'; Run = "$bin\body-fade-tests.exe" },
    @{ Name = 'plugin outlines'; Run = "$bin\actor-outlines-tests.exe" },
    @{ Name = 'frame times'; Run = "$bin\native-frame-times-tests.exe" },
    @{ Name = 'crash record'; Run = "$bin\crash-record-tests.exe" },
    @{ Name = 'log size limit'; Run = "$bin\log-trim-tests.exe" },
    @{ Name = 'file layout'; Run = "$bin\file-layout-tests.exe" },
    @{ Name = 'upload memory reads'; Run = "$bin\upload-read-tests.exe" },
    @{ Name = 'models left to the game'; Run = "$bin\left-models-tests.exe" },
    @{ Name = 'screen art filtering'; Run = "$bin\screen-art-tests.exe" },
    @{ Name = 'pattern search'; Run = "$bin\matcher-tests.exe" },
    @{ Name = 'driver keys'; Run = "$bin\driver-keys-tests.exe" },
    @{ Name = 'sun and moon clock'; Run = "$bin\celestial-time-tests.exe" },
    @{ Name = 'game clock'; Run = "$bin\game-time-tests.exe" },
    @{ Name = 'your character'; Run = "$bin\local-player-tests.exe" },
    @{ Name = 'effect lights'; Run = "$bin\effect-lights-tests.exe" },
    @{ Name = 'effect kinds'; Run = "$bin\effect-kinds-tests.exe" },
    @{ Name = 'sun casters'; Run = "$bin\sun-casters-tests.exe" },
    @{ Name = 'shadow map axes'; Run = "$bin\map-axes-tests.exe" },
    @{ Name = 'sun bodies'; Run = "$bin\sun-bodies-tests.exe" },
    @{ Name = 'model pack'; Run = "$bin\rt-pack-tests.exe" },
    @{ Name = 'material maps'; Run = "$bin\material-maps-tests.exe" },
    @{ Name = 'settings panel'; Run = "$bin\panel-tests.exe" }
)
if (-not $ClientImages -and $env:XIRIS_CLIENT_IMAGES) { $ClientImages = @($env:XIRIS_CLIENT_IMAGES -split ';' | Where-Object { $_ }) }
if ($ClientImages) {
    $tests += @{ Name = 'scene registry'; Run = "$bin\m1-scene-registry-tests.exe"; With = $ClientImages },
        @{ Name = 'scene registry, data only'; Run = "$bin\m1-scene-registry-tests.exe"; With = @('--data-only') + $ClientImages }
    foreach ($image in $ClientImages) { $tests += @{ Name = "client discovery, $image"; Run = "$bin\native-processor-tests.exe"; With = , $image } }
} else {
    # Most of the scene registry test needs no game file: that part still runs.
    $tests += @{ Name = 'scene registry, without the game''s code'; Run = "$bin\m1-scene-registry-tests.exe" }
    Write-Host 'Without -ClientImages: the tests that search the game''s code are left out.'
}
$failed = @()
# A test left out for want of a tool: said on a developer's PC, a failure on GitHub (CI is set there). Its workflow
# installs both tools, so a pull request cannot pass with either test not run.
function Skip-Test([string]$Name, [string]$Tool) {
    if ($env:CI) { $script:failed += $Name; Write-Host ('COULD NOT RUN {0}: {1} is missing' -f $Name, $Tool) -ForegroundColor Red }
    else { Write-Host ('Without {0}: the {1} test is left out.' -f $Tool, $Name) }
}
# The shader translator's test assembles its programs with D3DX (d3dx9_43.dll, the old DirectX runtime).
if (Test-Path "$env:WINDIR\SysWOW64\d3dx9_43.dll") { $tests += @{ Name = 'shader translator'; Run = (Join-Path $repo 'build\sm1test\RelWithDebInfo\sm1test.exe') } }
else { Skip-Test 'shader translator' 'd3dx9_43.dll' }
# The Windower add-on's test is Lua, as the add-on is (Windower runs LuaJIT).
if (Get-Command luajit -ErrorAction SilentlyContinue) { $tests += @{ Name = 'Windower add-on'; Run = 'luajit'; With = , (Join-Path $repo 'tests\xiris-windower-addon-test.lua') } }
else { Skip-Test 'Windower add-on' 'luajit' }
if (-not $NoHelper) {
    $tests += @{ Name = 'helper'; Run = "$bin\look-helper-tests.exe"; With = "$bin\xiris-helper.exe", '--debug' }
}
Push-Location $repo
try {
    foreach ($t in $tests) {
        $with = @($t.With | Where-Object { $_ })
        $missing = @(@($t.Run) + $with | Where-Object { $_ -match '\\' -and -not (Test-Path -LiteralPath $_) })
        if ($missing) { $failed += $t.Name; Write-Host ('COULD NOT RUN {0}: missing {1}' -f $t.Name, ($missing -join ', ')) -ForegroundColor Red; continue }
        $ErrorActionPreference = 'Continue'   # a test's own error output is its report, not ours
        $out = & $t.Run @with 2>&1 | ForEach-Object { "$_" }
        $code = $LASTEXITCODE
        $ErrorActionPreference = 'Stop'
        if ($code) {
            $failed += $t.Name
            Write-Host ('FAILED {0} (exit {1})' -f $t.Name, $code) -ForegroundColor Red
            $out | Select-Object -Last 15 | ForEach-Object { "    $_" }
        } else { Write-Host ('passed {0}: {1}' -f $t.Name, ($out | Select-Object -Last 1)) }
    }
} finally { Pop-Location }
if ($failed) { Write-Host ('{0} failed or could not run ({1} tests listed): {2}' -f $failed.Count, $tests.Count, ($failed -join '; ')) -ForegroundColor Red }
else { Write-Host ('All {0} passed.' -f $tests.Count) -ForegroundColor Green }
exit $failed.Count
