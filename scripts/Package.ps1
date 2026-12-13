[CmdletBinding()]
param([Parameter(Mandatory)][string]$Version, [Parameter(Mandatory)][string]$ShaderCache, [string]$Config = 'RelWithDebInfo')
# Makes the download, build\package\XIris-<Version>.zip, from scripts\Build.ps1's result. DLSS and FSR are part of every
# release: without NVIDIA's and AMD's libraries there is no package.
# -ShaderCache: a shader-cache.bin filled by playing this build, shipped in xiris\cache, so a new install or an update
# does not compile its shaders while the player is in the game (a frozen moment the first time each one is needed).
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$built = Join-Path $repo "build\renderer\$Config"
$dlss = Join-Path $repo 'third_party\dlss'
$fsr = Join-Path $repo 'third_party\fidelityfx\Kits\FidelityFX'
$out = Join-Path $repo "build\package\XIris-$Version"
$zip = "$out.zip"
if (Test-Path $out) { throw "$out is already there" }
if (Test-Path $zip) { throw "$zip is already there" }
# The renderer's own file layout (pipeline.cpp): "XI12SC1\0", then the shaders. A file without it would be rewritten empty.
$cache = Get-Item -LiteralPath $ShaderCache
$head = [System.IO.File]::ReadAllBytes($cache.FullName) | Select-Object -First 8
if ([System.Text.Encoding]::ASCII.GetString([byte[]]$head) -ne "XI12SC1`0") { throw "$ShaderCache is not a shader cache" }
if ($cache.Length -lt 64KB) { throw "$ShaderCache is nearly empty: fill it by playing this build first" }
# shortcut: nothing checks that the cache was filled by this very build; a cache from another one only misses, as none does.
if (git -C $repo status --porcelain) { throw 'There are uncommitted changes: a package is made from a commit' }
if (-not (Select-String -Quiet -LiteralPath (Join-Path $repo 'build\helper\CMakeCache.txt') -Pattern '^XIRIS_DLSS_SDK:PATH=.+') -or
    -not (Test-Path (Join-Path $repo 'build\helper\xiris-helper.vcxproj')) -or
    -not (Select-String -Quiet -LiteralPath (Join-Path $repo 'build\helper\xiris-helper.vcxproj') -Pattern 'look_sr\.cpp')) {
    throw 'The helper was built without DLSS: run scripts\Get-Dlss.ps1, then scripts\Build.ps1 -Reconfigure'
}
if (-not (Select-String -Quiet -LiteralPath (Join-Path $repo 'build\helper\xiris-helper.vcxproj') -Pattern 'look_fsr\.cpp')) {
    throw 'The helper was built without FSR: run scripts\Get-Fsr.ps1, then scripts\Build.ps1 -Reconfigure'
}
# AMD's signed loader, upscaler and frame generation (FSR) and Ray Regeneration, under the same kind of signature check.
$amd = foreach ($name in 'amd_fidelityfx_loader_dx12.dll', 'amd_fidelityfx_upscaler_dx12.dll', 'amd_fidelityfx_framegeneration_dx12.dll',
    'amd_fidelityfx_denoiser_dx12.dll') {
    $file = Join-Path $fsr "signedbin\$name"
    $signature = Get-AuthenticodeSignature -LiteralPath $file
    if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch 'O=Advanced Micro Devices') { throw "AMD's signature on $file is not valid" }
    $file
}
$library = Join-Path $dlss 'lib\Windows_x86_64\rel\nvngx_dlss.dll'
$signature = Get-AuthenticodeSignature -LiteralPath $library
if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch 'O=NVIDIA Corporation') { throw "NVIDIA's signature on $library is not valid" }
New-Item -ItemType Directory -Force "$out\xiris\lang", "$out\xiris\cache", "$out\addons\xiris", "$out\windower\xiris", "$out\licenses" | Out-Null
# Ray Reconstruction's library (path tracing), beside DLSS's, under the same signature check.
$denoiser = Join-Path $dlss 'lib\Windows_x86_64\rel\nvngx_dlssd.dll'
$signature = Get-AuthenticodeSignature -LiteralPath $denoiser
if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch 'O=NVIDIA Corporation') { throw "NVIDIA's signature on $denoiser is not valid" }
# Frame generation's library, the same way.
$framegen = Join-Path $dlss 'lib\Windows_x86_64\rel\nvngx_dlssg.dll'
$signature = Get-AuthenticodeSignature -LiteralPath $framegen
if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch 'O=NVIDIA Corporation') { throw "NVIDIA's signature on $framegen is not valid" }
# Beside the game: d3d8.dll alone. Everything else of ours is in the xiris folder (src/front/file_layout.hpp).
Copy-Item -LiteralPath "$built\d3d8.dll" -Destination $out
Copy-Item -LiteralPath "$built\material-labels.bin","$built\material-labels-NextHD.bin" -Destination "$out\xiris"
Copy-Item -LiteralPath $cache.FullName -Destination "$out\xiris\cache\shader-cache.bin"
# The helper with NVIDIA's and AMD's DLLs, in the xiris folder that goes beside d3d8.dll (look_helper.inl's helper_dir).
Copy-Item -LiteralPath (@("$built\xiris-helper.exe", $library, $denoiser, $framegen) + $amd) -Destination "$out\xiris"
Copy-Item -Path (Join-Path $repo 'lang\*.txt') -Destination "$out\xiris\lang"
Copy-Item -LiteralPath (Join-Path $repo 'addons\xiris\xiris.lua') -Destination "$out\addons\xiris"
Copy-Item -LiteralPath (Join-Path $repo 'addons\windower\xiris\xiris.lua') -Destination "$out\windower\xiris"
Copy-Item -LiteralPath (Join-Path $repo 'README.md'), (Join-Path $repo 'CHANGELOG.md') -Destination $out
Copy-Item -LiteralPath (Join-Path $repo 'LICENSE') -Destination "$out\licenses\XIris.txt"
Copy-Item -LiteralPath (Join-Path $repo 'THIRD_PARTY_NOTICES.md') -Destination "$out\licenses"
Copy-Item -LiteralPath (Join-Path $repo 'licenses\DLSS-third-party.txt') -Destination "$out\licenses"
Copy-Item -LiteralPath (Join-Path $dlss 'LICENSE.txt') -Destination "$out\licenses\NVIDIA-RTX-SDKs-License.txt"
Copy-Item -LiteralPath (Join-Path $fsr 'docs\license.md') -Destination "$out\licenses\AMD-FidelityFX-License.md"
Compress-Archive -Path "$out\*" -DestinationPath $zip
Write-Host ('{0} ({1:N1} MB), commit {2}' -f $zip, ((Get-Item $zip).Length / 1MB), (git -C $repo rev-parse --short HEAD))
Get-ChildItem -Recurse -File $out | ForEach-Object { '{0}  {1}' -f (Get-FileHash -LiteralPath $_.FullName).Hash, $_.FullName.Substring($out.Length + 1) }
