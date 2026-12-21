# SPDX-License-Identifier: GPL-3.0-or-later
#
# The command line on Windows: redirected stdout and stderr, with the exit code read
# from the process. The exe is a windowed program (it asks
# for administrator rights through its manifest, which the runner has), so a terminal
# would not wait for it; Start-Process -Wait does.
#
#   pwsh packaging/checks/cli-smoke.ps1 -Exe <Syntheon.exe> -Schema docs/schema/syntheon-result-1.0.schema.json -Mode devhooks
#   pwsh packaging/checks/cli-smoke.ps1 -Exe stage-zip/Syntheon.exe  -Schema ...                               -Mode packaged
#
# devhooks: SYNTHEON_SMOKE=1 (stubs at a fast time scale, a throwaway history), the real CPU and RAM tests.
# packaged: the real exe reads no environment variable, so only -V, -l and one short real
#           sub-test (CPU integer) run, with --no-history.
param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [Parameter(Mandatory = $true)][string]$Schema,
    [ValidateSet('devhooks', 'packaged')][string]$Mode = 'devhooks',
    [int]$TimeoutSeconds = 240
)
$ErrorActionPreference = 'Stop'
$Exe = (Resolve-Path $Exe).Path
$work = Join-Path ([IO.Path]::GetTempPath()) ("syn-cli-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null

if ($Mode -eq 'devhooks') { $env:SYNTHEON_SMOKE = '1' } else { Remove-Item Env:SYNTHEON_SMOKE -ErrorAction SilentlyContinue }

function Invoke-Syntheon([string]$Arguments) {
    $out = Join-Path $work 'stdout.txt'
    $err = Join-Path $work 'stderr.txt'
    $p = Start-Process -FilePath $Exe -ArgumentList $Arguments -PassThru -NoNewWindow -RedirectStandardOutput $out -RedirectStandardError $err
    $null = $p.Handle
    if (-not $p.WaitForExit($TimeoutSeconds * 1000)) {
        & taskkill /T /F /PID $p.Id | Out-Null
        throw "Syntheon $Arguments did not finish in $TimeoutSeconds s"
    }
    Write-Host "== Syntheon $Arguments -> exit $($p.ExitCode)"
    Get-Content $out -TotalCount 20 | ForEach-Object { Write-Host "   $_" }
    Get-Content $err -Tail 20 | ForEach-Object { Write-Host "   (err) $_" }
    return $p.ExitCode
}

if ((Invoke-Syntheon '-V') -ne 0) { throw '-V did not exit 0' }
if ((Get-Content (Join-Path $work 'stdout.txt') -Raw) -notmatch '(?m)^Syntheon \S+ \([^\r\n]+\), result schema 1\.0\r?$') {
    throw '-V did not print the version and schema to redirected stdout'
}
if ((Invoke-Syntheon '-h') -ne 0) { throw '-h did not exit 0' }
if ((Invoke-Syntheon '-c -t bogus') -ne 2) { throw 'a bad test name did not exit 2' }
if ((Invoke-Syntheon '-l') -ne 0) { throw '-l did not exit 0' }

# Exercise quoting and Unicode on the same run, rather than defaulting to ASCII paths.
$json = Join-Path $work ("result " + [char]0x6E2C + ".json")
if ($Mode -eq 'devhooks') {
    $code = Invoke-Syntheon "-c -t cpu ram -j -o `"$json`" -q"
} else {
    $code = Invoke-Syntheon "-c -t cpu -s cpu.int -n -j -o `"$json`" -q"
}
if ($code -ne 0) { throw "the run exited $code, not 0" }
if (-not (Test-Path $json)) { throw 'the run wrote no JSON file' }

python -m pip install --quiet jsonschema
$repo = Split-Path (Split-Path $PSScriptRoot)
python (Join-Path $PSScriptRoot 'validate-result-json.py') $Schema (Join-Path $repo 'docs/schema/sample-1.0.json') $json
if ($LASTEXITCODE -ne 0) { throw 'the result file does not match the schema' }
Remove-Item -Recurse -Force $work
