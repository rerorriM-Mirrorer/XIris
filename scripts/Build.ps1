[CmdletBinding()]
param(
    [ValidateSet('RelWithDebInfo', 'Release', 'Debug')]
    [string]$Config = 'RelWithDebInfo',
    [switch]$Reconfigure,
    [switch]$Tests           # the offline test programs too (scripts\Test.ps1 builds them this way and runs them)
)
# Builds, with Visual Studio 2022 (C++ tools) and the Windows SDK 10.0.26100 (or, without it, the newest installed):
#   build\renderer\<Config>\d3d8.dll          the renderer, 32-bit
#   build\renderer\<Config>\xiris-helper.exe  ray-traced lighting, DLSS and FSR, 64-bit, beside it
#   build\renderer-tests\<Config>\...         -Tests: the test programs (and a renderer with inspection commands)
$ErrorActionPreference = 'Stop'
[System.Diagnostics.Process]::GetCurrentProcess().PriorityClass = 'BelowNormal'
$repo = Split-Path $PSScriptRoot -Parent
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -products * -latest -property installationPath
$cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
if (-not (Test-Path $cmake)) { throw "CMake not found at $cmake" }
if (-not (Test-Path (Join-Path $repo 'third_party\dlss\include\nvsdk_ngx.h'))) {
    Write-Warning 'Building without DLSS: run scripts\Get-Dlss.ps1 first to build with it.'
}
$sdk = @(if (Test-Path "${env:ProgramFiles(x86)}\Windows Kits\10\Include\10.0.26100.0") { '-DCMAKE_SYSTEM_VERSION=10.0.26100.0' })
if (-not (Test-Path (Join-Path $repo 'third_party\fidelityfx\Kits\FidelityFX\upscalers\include\ffx_upscale.h'))) {
    Write-Warning 'Building without FSR: run scripts\Get-Fsr.ps1 first to build with it.'
}
function Build-Project([string]$Source, [string]$Name, [string]$Platform, [string[]]$Options, [string[]]$Targets) {
    $build = Join-Path $repo "build\$Name"
    if ($Reconfigure -and (Test-Path $build)) { Remove-Item -Recurse -Force $build }
    & $cmake -S (Join-Path $repo $Source) -B $build -G 'Visual Studio 17 2022' -A $Platform @sdk @Options | Out-Host
    if ($LASTEXITCODE) { throw "configure failed: $Name" }
    & $cmake --build $build --config $Config --target @Targets -- /nologo /v:minimal /nodeReuse:false | Out-Host
    if ($LASTEXITCODE) { throw "build failed: $Name" }
}
Build-Project 'src\d3d8' 'renderer' 'Win32' @('-DXI12_SCENE_DEBUG=OFF') @('d3d8to9')
$out = @("build\renderer\$Config")
if ($Tests) {
    Build-Project 'src\d3d8' 'renderer-tests' 'Win32' @('-DXI12_SCENE_DEBUG=ON') @('d3d8to9',
        'm1-scene-registry-tests', 'native-processor-tests', 'body-fade-tests', 'actor-outlines-tests', 'vr-camera-tests', 'look-settings-tests',
        'vr-settings-tests', 'look-helper-tests', 'rt-pack-tests', 'material-maps-tests', 'sun-casters-tests', 'map-axes-tests', 'sun-bodies-tests',
        'native-frame-times-tests', 'celestial-time-tests', 'game-time-tests', 'local-player-tests', 'effect-lights-tests', 'effect-kinds-tests', 'crash-record-tests', 'log-trim-tests', 'vr-host-read-tests', 'file-layout-tests', 'upload-read-tests', 'left-models-tests', 'driver-keys-tests', 'panel-tests', 'screen-art-tests', 'matcher-tests')
    $out += "build\renderer-tests\$Config"
    Build-Project 'tests\sm1test' 'sm1test' 'Win32' @() @('sm1test')   # the shader translator's own test
}
Build-Project 'src\rtworker' 'helper' 'x64' @() @('xiris-helper')
foreach ($folder in $out) {
    foreach ($labels in 'material-labels.bin','material-labels-NextHD.bin') {
        Copy-Item -LiteralPath (Join-Path $repo "src/native/$labels") -Destination (Join-Path $repo $folder) -Force
    }
    foreach ($f in 'xiris-helper.exe', 'xiris-helper.pdb') {   # Release links no pdb
        $from = Join-Path $repo "build\helper\$Config\$f"
        if (Test-Path -LiteralPath $from) { Copy-Item -LiteralPath $from -Destination (Join-Path $repo $folder) -Force }
    }
    # AMD's DLLs (FSR, and Ray Regeneration where the SDK copy has it), which the helper loads from its own folder;
    # copied when missing or changed.
    foreach ($f in 'amd_fidelityfx_loader_dx12.dll', 'amd_fidelityfx_upscaler_dx12.dll', 'amd_fidelityfx_framegeneration_dx12.dll',
        'amd_fidelityfx_denoiser_dx12.dll') {
        $from = Join-Path $repo "third_party\fidelityfx\Kits\FidelityFX\signedbin\$f"
        $to = Join-Path $repo "$folder\$f"
        if ((Test-Path -LiteralPath $from) -and -not ((Test-Path -LiteralPath $to) -and (Get-Item -LiteralPath $to).Length -eq (Get-Item -LiteralPath $from).Length)) {
            Copy-Item -LiteralPath $from -Destination $to -Force
        }
    }
    $langSrc = Join-Path $repo 'lang'
    if (Test-Path -LiteralPath $langSrc) {
        $langDst = Join-Path $repo "$folder\xiris\lang"
        New-Item -ItemType Directory -Force -Path $langDst | Out-Null
        Copy-Item -Path (Join-Path $langSrc '*.txt') -Destination $langDst -Force
    }
}
Write-Host "Built $(Join-Path $repo "build\renderer\$Config")"
