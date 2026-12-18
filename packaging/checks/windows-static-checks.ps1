# SPDX-License-Identifier: GPL-3.0-or-later
#
# All the static checks on a Windows stage tree, as ONE script that really
# fails. (In a PowerShell CI step only the LAST native command's exit code
# counts, so a failing no-dev-hooks.ps1 followed by a passing check used to go
# unnoticed.) Each check's exit status is tested here and the script throws.
#
#   pwsh packaging/checks/windows-static-checks.ps1 -Tree <stage> -Arch x64|arm64
param(
    [Parameter(Mandatory = $true)][string]$Tree,
    [Parameter(Mandatory = $true)][ValidateSet('x64', 'arm64')][string]$Arch
)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
if (-not (Test-Path $Tree)) { throw "no such tree: $Tree" }

function Check([string]$name, [scriptblock]$run) {
    $global:LASTEXITCODE = 0
    & $run
    if ($LASTEXITCODE -ne 0) { throw "static check failed: $name (exit code $LASTEXITCODE)" }
    Write-Host "ok: $name"
}

Check 'no developer hooks in the binaries' { & "$here/no-dev-hooks.ps1" -Tree $Tree }
Check 'no test-only binaries' { & bash "$here/no-test-binaries.sh" ($Tree -replace '\\', '/') }
Check "every file is $Arch and every dependency is present" { & "$here/pe-check.ps1" -Tree $Tree -Arch $Arch }

# The C/C++ runtime ships app-local (P16): the installers have no redistributable
# step, so these must be IN the tree. (vcruntime140_1.dll is the x64-only helper.)
$crt = @('vcruntime140.dll', 'msvcp140.dll')
if ($Arch -eq 'x64') { $crt += 'vcruntime140_1.dll' }
$missing = $crt | Where-Object { -not (Test-Path (Join-Path $Tree $_)) }
if ($missing) { throw "the app-local VC++ runtime is missing from the tree: $($missing -join ', ')" }
Write-Host "ok: the VC++ runtime is in the tree ($($crt -join ', '))"

# The CPU test's encryption worker ships next to Syntheon.exe (Phase 2 §11.3);
# pe-check.ps1 above has checked its architecture and dependencies.
if (-not (Test-Path (Join-Path $Tree 'syntheon-cpucrypto.exe'))) { throw 'syntheon-cpucrypto.exe (the encryption worker) is missing from the tree' }
# The GPU test's worker, likewise (Phase 4a §2.2).
if (-not (Test-Path (Join-Path $Tree 'syntheon-gpu.exe'))) { throw 'syntheon-gpu.exe (the GPU worker) is missing from the tree' }
# The Qualcomm NPU test's worker (Phase 4d §5.1) exists for Windows on ARM64 only; there pe-check.ps1 has checked its
# architecture and dependencies, and it must be in the tree or the Qualcomm NPU test can't start.
if ($Arch -eq 'arm64' -and -not (Test-Path (Join-Path $Tree 'syntheon-npu-worker.exe'))) { throw 'syntheon-npu-worker.exe (the Qualcomm NPU worker) is missing from the tree' }
# The GPU worker links Qt (Gui) and loads it from its own folder only (/DEPENDENTLOADFLAG:0xA00), so it
# must sit in the same folder as the Qt DLLs and the platform plugins, as Syntheon.exe does. Its probe and
# its headless mode use the offscreen platform, which windeployqt doesn't deploy (deploy.ps1 copies it):
# without it the probe fails and the GPU test is N/A on every machine.
foreach ($f in 'Qt6Core.dll', 'Qt6Gui.dll', 'platforms\qwindows.dll', 'platforms\qoffscreen.dll') {
    if (-not (Test-Path (Join-Path $Tree $f))) { throw "$f is not next to syntheon-gpu.exe: the GPU worker would not start" }
}
# D11: the licence and the third-party notices go into every package.
foreach ($f in 'LICENSE.txt', 'THIRD-PARTY-NOTICES.txt') {
    if (-not (Test-Path (Join-Path $Tree $f))) { throw "$f is missing from the tree" }
}
Write-Host 'ok: the encryption worker is in the tree'

$global:LASTEXITCODE = 0
exit 0
