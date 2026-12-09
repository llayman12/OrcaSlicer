<#
.SYNOPSIS
Times the compute-bench corpus on this Windows machine with the compute ops on the CPU, on Auto and on the
GPU, checks that the three give the same G-code, and writes results.txt to paste back.

.DESCRIPTION
Needs Python 3.8 or newer and the portable Windows build of the compute-backend branch, as the zip GitHub
gives for the artifact OrcaSlicer_Windows_*_portable or as the unpacked folder. The corpus files are
downloaded from the branch. Nothing is installed, and everything stays in -Out.

Run it from PowerShell:
    powershell -ExecutionPolicy Bypass -File time_on_windows.ps1 -App "$env:USERPROFILE\Downloads\OrcaSlicer_Windows_V2.6.0-dev_x64_portable.zip"

.github/workflows/compute_timing_check.yml runs it on a Windows runner whenever it changes.

Close other heavy programs and keep a laptop on its charger, as the times are compared with each other.

.PARAMETER App
The portable build: the downloaded artifact zip or the folder that holds orca-slicer.exe.

.PARAMETER Out
Folder for the results. Default: orca-compute-timing in the user folder, which OneDrive does not sync.

.PARAMETER Repeat
Slices per case and mode. The best of them is compared. Default: 3.

.PARAMETER Device
Only a GPU whose name contains this, for a machine with more than one. Default: the backend's choice, a
discrete GPU before an integrated one.

.PARAMETER Ref
Branch or commit of llayman12/OrcaSlicer to take the corpus from. Default: feature/compute-backend.

.PARAMETER SoftwareDevice
Lets the backend take a software device, which is slower than the CPU. Only for checking this script on a
machine without a GPU.
#>
param(
    [Parameter(Mandatory = $true)][string]$App,
    [string]$Out = (Join-Path $env:USERPROFILE 'orca-compute-timing'),
    [int]$Repeat = 3,
    [string]$Device = '',
    [string]$Ref = 'feature/compute-backend',
    [switch]$SoftwareDevice
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'   # Invoke-WebRequest and Expand-Archive are far slower with the bar.

# Windows PowerShell turns a native program's stderr into errors, which 'Stop' would throw on, so the
# functions that start Python run with 'Continue'.
function Find-Python {
    $ErrorActionPreference = 'Continue'
    foreach ($candidate in @(@('py', '-3'), @('python'), @('python3'))) {
        if (-not (Get-Command $candidate[0] -ErrorAction SilentlyContinue)) { continue }
        $extra = @($candidate | Select-Object -Skip 1)
        # The Store's python.exe stub prints a message and fails when Python is not installed.
        $version = & $candidate[0] @extra -c 'import sys; print(sys.version_info >= (3, 8))' 2>$null
        if ($LASTEXITCODE -eq 0 -and "$version".Trim() -eq 'True') { return , $candidate }
    }
    throw 'No Python 3.8 or newer found. Install it from https://www.python.org/downloads/ and run this again.'
}

# Runs Python with its output on the console, and returns its exit code.
function Invoke-Python([string[]]$Arguments) {
    $ErrorActionPreference = 'Continue'
    $all = @($script:Python | Select-Object -Skip 1) + $Arguments
    & $script:Python[0] @all | Out-Host
    return $LASTEXITCODE
}

# Runs Python and returns what it printed, stdout and stderr together.
function Get-PythonOutput([string[]]$Arguments) {
    $ErrorActionPreference = 'Continue'
    $all = @($script:Python | Select-Object -Skip 1) + $Arguments
    return ((& $script:Python[0] @all 2>&1 | ForEach-Object { "$_" }) -join "`n").Trim()
}

New-Item -ItemType Directory -Force -Path $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$script:Python = Find-Python
Write-Host "Python: $($script:Python -join ' ')"
foreach ($gpu in Get-CimInstance Win32_VideoController) { Write-Host "GPU: $($gpu.Name)" }

# The slicer.
if ((Test-Path $App -PathType Leaf) -and $App.ToLower().EndsWith('.zip')) {
    $appDir = Join-Path $Out 'app'
    if (Test-Path $appDir) { Remove-Item -Recurse -Force $appDir }
    Write-Host 'Unpacking the build...'
    Expand-Archive -Path $App -DestinationPath $appDir
} else {
    $appDir = $App
}
$slicer = Get-ChildItem -Path $appDir -Recurse -File -Filter 'orca-slicer.exe' | Select-Object -First 1
if (-not $slicer) { throw "No orca-slicer.exe in $App" }
Get-ChildItem -Path $slicer.DirectoryName -Recurse -File | Unblock-File
Write-Host "Slicer: $($slicer.FullName)"

# The corpus, at the paths the runner expects relative to itself.
$src = Join-Path $Out 'src'
$files = @(
    'tools/compute-bench/run_corpus.py',
    'tools/compute-bench/corpus.json',
    'scripts/gcode_fingerprint.py',
    'resources/handy_models/3DBenchy.drc',
    'resources/handy_models/Stanford_Bunny.drc',
    'resources/handy_models/OrcaCube_v2.drc',
    'resources/handy_models/OrcaSliced.3mf'
)
Write-Host "Downloading the corpus from $Ref..."
foreach ($file in $files) {
    $target = Join-Path $src $file
    New-Item -ItemType Directory -Force -Path (Split-Path $target) | Out-Null
    Invoke-WebRequest -UseBasicParsing -Uri "https://raw.githubusercontent.com/llayman12/OrcaSlicer/$Ref/$file" -OutFile $target
}
$runner = Join-Path $src 'tools/compute-bench/run_corpus.py'
$fingerprint = Join-Path $src 'scripts/gcode_fingerprint.py'

# The three modes. ORCA_COMPUTE_BACKEND takes the place of the Preferences setting. The work folder is
# shared, so the generated models are made once.
if ($SoftwareDevice) { $env:ORCA_COMPUTE_SOFTWARE_DEVICE = '1' } else { Remove-Item Env:ORCA_COMPUTE_SOFTWARE_DEVICE -ErrorAction SilentlyContinue }
if ($Device) { $env:ORCA_COMPUTE_DEVICE = $Device } else { Remove-Item Env:ORCA_COMPUTE_DEVICE -ErrorAction SilentlyContinue }
$modes = @('cpu', 'auto', 'gpu')
$failed = @()
foreach ($mode in $modes) {
    Write-Host "`n== Slicing the corpus with ORCA_COMPUTE_BACKEND=$mode, $Repeat times per case"
    $env:ORCA_COMPUTE_BACKEND = $mode
    $modeOut = Join-Path $Out $mode
    if (Test-Path $modeOut) { Remove-Item -Recurse -Force $modeOut }
    $code = Invoke-Python @($runner, '--bin', $slicer.FullName, '--out', $modeOut, '--work', (Join-Path $Out 'work'), '--repeat', "$Repeat")
    if ($code -ne 0) { $failed += $mode }
}
Remove-Item Env:ORCA_COMPUTE_BACKEND -ErrorAction SilentlyContinue

# Same G-code in every mode.
foreach ($mode in $modes) {
    Get-PythonOutput @($fingerprint, 'fingerprint', (Join-Path $Out "$mode/gcode"), '-o', (Join-Path $Out "$mode.tsv")) | Out-Null
}
$compare = @{}
foreach ($mode in @('auto', 'gpu')) {
    $compare[$mode] = Get-PythonOutput @($fingerprint, 'compare', (Join-Path $Out 'cpu.tsv'), (Join-Path $Out "$mode.tsv"))
    Set-Content -Path (Join-Path $Out "compare-cpu-$mode.txt") -Value $compare[$mode]
}

# What ran on the GPU, from the logs of the first slice of each case.
function Get-OpLines([string]$Mode) {
    $lines = @()
    foreach ($log in Get-ChildItem -Path (Join-Path $Out "$Mode/logs") -File -Filter '*.run0.log' -ErrorAction SilentlyContinue) {
        $case = $log.Name -replace '\.run0\.log$', ''
        $content = Get-Content -Path $log.FullName
        $gpu = @($content | Select-String 'Compute: count_occluded_rays on wgpu.* rays in ').Count
        $cpu = @($content | Select-String 'Compute: count_occluded_rays on the CPU.* rays in ').Count
        $lines += ('{0,-26} {1,3} ops on the GPU, {2,3} on the CPU' -f $case, $gpu, $cpu)
    }
    return $lines
}
$gpuLogs = @(Get-ChildItem -Path (Join-Path $Out 'gpu/logs') -File -Filter '*.run0.log' -ErrorAction SilentlyContinue)
$backend = @($gpuLogs | Select-String -Pattern 'Compute: (the backend is .*|no backend .*)' |
    ForEach-Object { $_.Matches[0].Groups[1].Value -replace ', made in .*$', '' } | Sort-Object -Unique)
$warnings = @($gpuLogs | Select-String -Pattern 'Compute: .*(failed|gave up|timeout|lost).*' |
    ForEach-Object { $_.Line -replace '^.*Compute: ', '' } | Sort-Object -Unique | Select-Object -First 10)

# Best wall time per case and mode.
$best = @{}
foreach ($mode in $modes) {
    $summary = Join-Path $Out "$mode/summary.json"
    if (-not (Test-Path $summary)) { continue }
    foreach ($row in (Get-Content -Raw $summary | ConvertFrom-Json)) {
        $walls = @($row.runs | ForEach-Object { [double]$_.wall_s })
        $best["$mode/$($row.id)"] = @{ best = ($walls | Measure-Object -Minimum).Minimum; status = $row.status }
    }
}
$cases = @((Get-Content -Raw (Join-Path $src 'tools/compute-bench/corpus.json') | ConvertFrom-Json).cases | ForEach-Object { $_.id })
function Format-Time($row) { if ($row) { '{0:N2}' -f $row.best } else { '-' } }
function Format-Ratio($cpu, $row) { if ($cpu -and $row -and $row.best -gt 0) { '{0:N2}' -f ($cpu.best / $row.best) } else { '-' } }

# results.txt holds no user name, computer name or path, so it can be pasted anywhere.
$cpuInfo = Get-CimInstance Win32_Processor | Select-Object -First 1
$os = Get-CimInstance Win32_OperatingSystem
$report = @()
$report += 'compute-bench timing on Windows'
$report += "CPU: $($cpuInfo.Name.Trim()), $($cpuInfo.NumberOfCores) cores, $($cpuInfo.NumberOfLogicalProcessors) threads"
foreach ($gpu in Get-CimInstance Win32_VideoController) { $report += "GPU: $($gpu.Name), driver $($gpu.DriverVersion)" }
$report += "Windows: $($os.Caption) $($os.Version)"
$report += 'RAM: {0:N0} GB' -f ($os.TotalVisibleMemorySize / 1MB)
$report += "Build: $(Split-Path $App -Leaf), corpus from $Ref, best of $Repeat"
$report += "Backend: $(if ($backend) { $backend -join '; ' } else { 'none logged' })"
$report += ''
$report += ('{0,-26} {1,9} {2,9} {3,9} {4,9} {5,9}' -f 'case', 'cpu s', 'auto s', 'gpu s', 'cpu/auto', 'cpu/gpu')
foreach ($case in $cases) {
    $c = $best["cpu/$case"]; $a = $best["auto/$case"]; $g = $best["gpu/$case"]
    if (-not $c) { continue }
    $report += ('{0,-26} {1,9} {2,9} {3,9} {4,9} {5,9}' -f $case, (Format-Time $c), (Format-Time $a), (Format-Time $g), (Format-Ratio $c $a), (Format-Ratio $c $g))
}
foreach ($mode in $modes) {
    foreach ($case in $cases) {
        $row = $best["$mode/$case"]
        if ($row -and $row.status -ne 'ok') { $report += "$mode/$case`: $($row.status)" }
    }
}
$report += ''
$report += 'G-code, auto against cpu:'
$report += $compare['auto']
$report += 'G-code, gpu against cpu:'
$report += $compare['gpu']
$report += ''
$report += 'Ops in the first slice, gpu mode:'
$report += Get-OpLines 'gpu'
$report += 'Ops in the first slice, auto mode:'
$report += Get-OpLines 'auto'
if ($warnings) {
    $report += ''
    $report += 'Backend warnings:'
    $report += $warnings
}
if ($failed) {
    $report += ''
    $report += "Modes where a case failed or did not repeat: $($failed -join ', ')"
}
$resultsFile = Join-Path $Out 'results.txt'
Set-Content -Path $resultsFile -Value $report

# The small files, for a closer look. The G-code and full logs stay in the mode folders.
$zip = Join-Path $Out 'compute-timing-results.zip'
if (Test-Path $zip) { Remove-Item -Force $zip }
$keep = @($resultsFile) + @(Get-ChildItem -Path $Out -File -Filter '*.tsv' | ForEach-Object FullName) +
    @(Get-ChildItem -Path $Out -File -Filter 'compare-*.txt' | ForEach-Object FullName) +
    @($modes | ForEach-Object { Join-Path $Out "$_/summary.json" } | Where-Object { Test-Path $_ })
Compress-Archive -Path $keep -DestinationPath $zip

Write-Host "`n$($report -join "`n")"
Write-Host "`nWritten: $resultsFile"
Write-Host 'Paste the contents of results.txt back into the chat.'
