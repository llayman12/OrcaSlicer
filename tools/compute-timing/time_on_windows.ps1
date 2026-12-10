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

A laptop slows a program down when it is on battery, in a power-saving mode, or not in front, and a
slowdown that lasts a few minutes would land on one mode only. So the modes take turns: each round slices
the corpus once on the CPU, once on Auto and once on the GPU. Keep the laptop on its charger, set Windows'
power mode to Best performance, and leave this window in front until it is done.

Besides the wall time of each slice, results.txt has the time of the ray casts inside it, from the
slicer's log. Those are the only part of a slice the GPU changes.

.github/workflows/compute_timing_check.yml runs it on a Windows runner whenever it changes.

.PARAMETER App
The portable build: the downloaded artifact zip or the folder that holds orca-slicer.exe.

.PARAMETER Out
Folder for the results. Default: orca-compute-timing in the user folder, which OneDrive does not sync.

.PARAMETER Repeat
Rounds; each slices every case once in each mode. The best of the rounds is compared. Default: 3.

.PARAMETER Device
Only a GPU whose name contains this, for a machine with more than one. Default: the backend's choice, a
discrete GPU before an integrated one.

.PARAMETER Ref
Branch or commit of llayman12/OrcaSlicer to take the corpus from. Default: feature/compute-backend.

.PARAMETER SoftwareDevice
Lets the backend take a software device, which is slower than the CPU. Only for checking this script on a
machine without a GPU.

.PARAMETER Model
Your own models (STL, 3MF, OBJ...) to slice as well, each as a case named after its file. They are sliced
with the corpus's printer, process and filament, and stay on this machine.

.PARAMETER OnlyModels
Slice only the models given with -Model, not the corpus.

.EXAMPLE
powershell -ExecutionPolicy Bypass -File time_on_windows.ps1 -App "$env:USERPROFILE\Downloads\OrcaSlicer_Windows_V2.6.0-dev_x64_portable.zip" -Model "$env:USERPROFILE\Downloads\lamp.stl" -OnlyModels
#>
param(
    [Parameter(Mandatory = $true)][string]$App,
    [string]$Out = (Join-Path $env:USERPROFILE 'orca-compute-timing'),
    [int]$Repeat = 3,
    [string]$Device = '',
    [string]$Ref = 'feature/compute-backend',
    [switch]$SoftwareDevice,
    [string[]]$Model = @(),
    [switch]$OnlyModels
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'   # Invoke-WebRequest and Expand-Archive are far slower with the bar.
$Invariant = [Globalization.CultureInfo]::InvariantCulture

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

# Runs Python and returns its exit code and what it printed, stdout and stderr together.
function Get-PythonOutput([string[]]$Arguments) {
    $ErrorActionPreference = 'Continue'
    $all = @($script:Python | Select-Object -Skip 1) + $Arguments
    $text = ((& $script:Python[0] @all 2>&1 | ForEach-Object { "$_" }) -join "`n").Trim()
    return @{ code = $LASTEXITCODE; text = $text }
}

function Format-Number($value, [string]$format = 'F2') {
    if ($null -eq $value) { return '-' }
    return ([double]$value).ToString($format, $Invariant)
}

function Get-Minimum($values) {
    $kept = @($values | Where-Object { $null -ne $_ })
    if (-not $kept) { return $null }
    return ($kept | Measure-Object -Minimum).Minimum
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
$corpus = Join-Path $src 'tools/compute-bench/corpus.json'

# Your own models, as cases of the corpus the runner reads. Python edits the JSON, as Windows PowerShell's
# ConvertTo-Json changes what it does not understand, from a file, as Windows PowerShell drops the double
# quotes inside an argument it passes to a program.
if ($OnlyModels -and -not $Model) { throw '-OnlyModels needs at least one -Model.' }
if ($Model) {
    $paths = @($Model | ForEach-Object {
        if (-not (Test-Path $_ -PathType Leaf)) { throw "No model at $_" }
        (Resolve-Path $_).Path
    })
    $edit = @'
import json, re, sys
corpus, only, paths = sys.argv[1], sys.argv[2] == "1", sys.argv[3:]
data = json.load(open(corpus, encoding="utf-8"))
cases = [] if only else data["cases"]
taken = {case["id"] for case in cases}
for path in paths:
    base = re.sub(r"[^a-z0-9]+", "_", re.split(r"[\\/]", path)[-1].rsplit(".", 1)[0].lower()).strip("_") or "model"
    name, n = base, 2
    while name in taken:
        name, n = f"{base}_{n}", n + 1
    taken.add(name)
    cases.append({"id": name, "model": path})
data["cases"] = cases
json.dump(data, open(corpus, "w", encoding="utf-8"), indent=1)
'@
    $editor = Join-Path $Out 'add_models.py'
    Set-Content -Path $editor -Value $edit -Encoding ASCII
    $result = Get-PythonOutput (@($editor, $corpus, $(if ($OnlyModels) { '1' } else { '0' })) + $paths)
    if ($result.code -ne 0) { throw "Could not add the models: $($result.text)" }
}
$cases = @((Get-Content -Raw $corpus | ConvertFrom-Json).cases | ForEach-Object { $_.id })
Write-Host "Cases: $($cases -join ', ')"

# The rounds. ORCA_COMPUTE_BACKEND takes the place of the Preferences setting. The work folder is shared,
# so the generated models are made once.
if ($SoftwareDevice) { $env:ORCA_COMPUTE_SOFTWARE_DEVICE = '1' } else { Remove-Item Env:ORCA_COMPUTE_SOFTWARE_DEVICE -ErrorAction SilentlyContinue }
if ($Device) { $env:ORCA_COMPUTE_DEVICE = $Device } else { Remove-Item Env:ORCA_COMPUTE_DEVICE -ErrorAction SilentlyContinue }
$modes = @('cpu', 'auto', 'gpu')
foreach ($mode in $modes) {
    $modeOut = Join-Path $Out $mode
    if (Test-Path $modeOut) { Remove-Item -Recurse -Force $modeOut }
}
$failed = @()
for ($round = 1; $round -le $Repeat; $round++) {
    foreach ($mode in $modes) {
        Write-Host "`n== Round $round of $Repeat, ORCA_COMPUTE_BACKEND=$mode"
        $env:ORCA_COMPUTE_BACKEND = $mode
        $code = Invoke-Python @($runner, '--bin', $slicer.FullName, '--out', (Join-Path $Out "$mode/round$round"),
                                '--work', (Join-Path $Out 'work'), '--repeat', '1')
        if ($code -ne 0) { $failed += "$mode round $round" }
    }
}
Remove-Item Env:ORCA_COMPUTE_BACKEND -ErrorAction SilentlyContinue

# Wall time, ray casts and backend start-up per mode, round and case.
$wall = @{}; $status = @{}; $rays = @{}; $gpuOps = @{}; $cpuOps = @{}
$startups = @(); $backend = @(); $warnings = @()
foreach ($mode in $modes) {
    for ($round = 1; $round -le $Repeat; $round++) {
        $dir = Join-Path $Out "$mode/round$round"
        $summary = Join-Path $dir 'summary.json'
        if (Test-Path $summary) {
            foreach ($row in (Get-Content -Raw $summary | ConvertFrom-Json)) {
                $key = "$mode/$round/$($row.id)"
                $status[$key] = $row.status
                if ($row.status -eq 'ok' -and $row.runs) { $wall[$key] = [double]$row.runs[0].wall_s }
            }
        }
        foreach ($case in $cases) {
            $log = Join-Path $dir "logs/$case.run0.log"
            if (-not (Test-Path $log)) { continue }
            $key = "$mode/$round/$case"
            $seconds = 0.0; $onGpu = 0; $onCpu = 0
            # Select-String reads a large log far faster than Get-Content.
            foreach ($line in (Select-String -Path $log -Pattern 'Compute: ' | ForEach-Object Line)) {
                if ($line -match 'Compute: count_occluded_rays on (.+): \d+ rays in ([0-9.eE+-]+) s') {
                    $seconds += [double]::Parse($Matches[2], $Invariant)
                    if ($Matches[1] -eq 'the CPU') { $onCpu++ } else { $onGpu++ }
                } elseif ($line -match 'Compute: the backend is (.+), made in ([0-9.eE+-]+) s') {
                    $backend += $Matches[1]
                    if ($mode -eq 'gpu') { $startups += [double]::Parse($Matches[2], $Invariant) }
                } elseif ($line -match 'Compute: (no backend .*|.* failed at .*)') {
                    $warnings += $Matches[1]
                }
            }
            if ($onGpu + $onCpu -gt 0) { $rays[$key] = $seconds }
            $gpuOps[$key] = $onGpu; $cpuOps[$key] = $onCpu
        }
    }
}

# Same G-code in every run as in the first CPU run.
$tsv = @{}
foreach ($mode in $modes) {
    for ($round = 1; $round -le $Repeat; $round++) {
        $file = Join-Path $Out "$mode-round$round.tsv"
        $result = Get-PythonOutput @($fingerprint, 'fingerprint', (Join-Path $Out "$mode/round$round/gcode"), '-o', $file)
        if ($result.code -eq 0) { $tsv["$mode/$round"] = $file }
    }
}
$gcode = @()
foreach ($mode in $modes) {
    $differ = @()
    for ($round = 1; $round -le $Repeat; $round++) {
        if ($mode -eq 'cpu' -and $round -eq 1) { continue }
        if (-not $tsv['cpu/1'] -or -not $tsv["$mode/$round"]) { $differ += "round ${round}: no G-code to compare"; continue }
        $result = Get-PythonOutput @($fingerprint, 'compare', $tsv['cpu/1'], $tsv["$mode/$round"])
        Set-Content -Path (Join-Path $Out "compare-cpu1-$mode$round.txt") -Value $result.text
        if ($result.code -ne 0 -or $result.text -notmatch 'G-code is the same') { $differ += "round ${round}: $($result.text)" }
    }
    $runs = if ($mode -eq 'cpu') { $Repeat - 1 } else { $Repeat }
    if (-not $differ) { $gcode += "${mode}: the same in all $runs runs" } else { $gcode += "${mode}: DIFFERENT"; $gcode += $differ }
}

# results.txt holds no user name, computer name or path, so it can be pasted anywhere.
$cpuInfo = Get-CimInstance Win32_Processor | Select-Object -First 1
$os = Get-CimInstance Win32_OperatingSystem
$power = 'unknown'
try {
    Add-Type -AssemblyName System.Windows.Forms
    $line = [System.Windows.Forms.SystemInformation]::PowerStatus.PowerLineStatus
    $power = if ($line -eq 'Online') { 'plugged in' } elseif ($line -eq 'Offline') { 'on battery' } else { "$line" }
    $schemes = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Power\User\PowerSchemes' -ErrorAction SilentlyContinue
    $overlay = if ($line -eq 'Offline') { $schemes.ActiveOverlayDcPowerScheme } else { $schemes.ActiveOverlayAcPowerScheme }
    $names = @{ 'ded574b5-45a0-4f42-8737-46345c09c238' = 'Best performance'; '00000000-0000-0000-0000-000000000000' = 'Balanced';
                '961cc777-2547-4f9d-8174-7d86181b8a7a' = 'Best power efficiency'; '3af9b8d9-7c97-431d-ad78-34a8bfea439f' = 'Better battery' }
    if ($overlay) { $power += ", power mode " + $(if ($names[$overlay]) { $names[$overlay] } else { $overlay }) }
} catch { }

$report = @()
$report += 'compute-bench timing on Windows'
$report += "CPU: $($cpuInfo.Name.Trim()), $($cpuInfo.NumberOfCores) cores, $($cpuInfo.NumberOfLogicalProcessors) threads"
foreach ($gpu in Get-CimInstance Win32_VideoController) { $report += "GPU: $($gpu.Name), driver $($gpu.DriverVersion)" }
$report += "Windows: $($os.Caption) $($os.Version)"
$report += 'RAM: {0} GB' -f [math]::Round($os.TotalVisibleMemorySize / 1MB)
$report += "Power: $power"
$report += "Build: $(Split-Path $App -Leaf), corpus from $Ref, $Repeat rounds, modes taking turns"
$report += "Backend: $(if ($backend) { ($backend | Sort-Object -Unique) -join '; ' } else { 'none logged' })"
if ($startups) {
    $sorted = @($startups | Sort-Object)
    $report += 'Backend start-up per slice: median {0} s, from {1} to {2} s, over {3} slices' -f (Format-Number $sorted[[int][math]::Floor(($sorted.Count - 1) / 2)] 'F3'),
        (Format-Number $sorted[0] 'F3'), (Format-Number $sorted[-1] 'F3'), $sorted.Count
}

$report += ''
$report += 'Whole slice, best of the rounds, seconds. Spread is the slowest round over the fastest, of the mode that varied most.'
$report += ('{0,-24} {1,8} {2,8} {3,8} {4,9} {5,8} {6,7}' -f 'case', 'cpu', 'auto', 'gpu', 'cpu/auto', 'cpu/gpu', 'spread')
foreach ($case in $cases) {
    $best = @{}; $spread = $null
    foreach ($mode in $modes) {
        $values = @(1..$Repeat | ForEach-Object { $wall["$mode/$_/$case"] } | Where-Object { $null -ne $_ })
        if (-not $values) { continue }
        $measure = $values | Measure-Object -Minimum -Maximum
        $best[$mode] = $measure.Minimum
        if ($measure.Minimum -gt 0) { $spread = [math]::Max([double]$(if ($spread) { $spread } else { 0 }), $measure.Maximum / $measure.Minimum) }
    }
    $ratio = { param($m) if ($best['cpu'] -and $best[$m]) { Format-Number ($best['cpu'] / $best[$m]) } else { '-' } }
    $report += ('{0,-24} {1,8} {2,8} {3,8} {4,9} {5,8} {6,7}' -f $case, (Format-Number $best['cpu']), (Format-Number $best['auto']),
        (Format-Number $best['gpu']), (& $ratio 'auto'), (& $ratio 'gpu'), (Format-Number $spread))
}

$report += ''
$report += 'Ray casts inside the slice, best of the rounds, seconds summed over the ops (ops of different objects can overlap).'
$report += ('{0,-24} {1,5} {2,9} {3,9} {4,8} {5,15}' -f 'case', 'ops', 'cpu', 'gpu', 'cpu/gpu', 'auto put on GPU')
foreach ($case in $cases) {
    $cpuRays = Get-Minimum @(1..$Repeat | ForEach-Object { $rays["cpu/$_/$case"] })
    $gpuRays = Get-Minimum @(1..$Repeat | ForEach-Object { $rays["gpu/$_/$case"] })
    $ops = [int]$gpuOps["gpu/1/$case"] + [int]$cpuOps["gpu/1/$case"]
    $auto = '{0} of {1}' -f [int]$gpuOps["auto/1/$case"], ([int]$gpuOps["auto/1/$case"] + [int]$cpuOps["auto/1/$case"])
    $ratio = if ($cpuRays -and $gpuRays) { Format-Number ($cpuRays / $gpuRays) } else { '-' }
    $report += ('{0,-24} {1,5} {2,9} {3,9} {4,8} {5,15}' -f $case, $ops, (Format-Number $cpuRays 'F3'), (Format-Number $gpuRays 'F3'), $ratio, $auto)
}
$gpuModeCpuOps = @($cases | ForEach-Object { $cpuOps["gpu/1/$_"] } | Measure-Object -Sum).Sum
if ($gpuModeCpuOps) { $report += "Ops the GPU mode left to the CPU in round 1: $gpuModeCpuOps" }

foreach ($key in ($status.Keys | Sort-Object)) {
    if ($status[$key] -ne 'ok') { $report += "${key}: $($status[$key])" }
}
$report += ''
$report += 'G-code against the first CPU run:'
$report += $gcode
if ($warnings) {
    $report += ''
    $report += 'Backend warnings:'
    $report += @($warnings | Sort-Object -Unique | Select-Object -First 10)
}
if ($failed) {
    $report += ''
    $report += "Runs where a case failed: $($failed -join ', ')"
}
$resultsFile = Join-Path $Out 'results.txt'
Set-Content -Path $resultsFile -Value $report

# The small files, for a closer look. The G-code and full logs stay in the mode folders.
$zip = Join-Path $Out 'compute-timing-results.zip'
if (Test-Path $zip) { Remove-Item -Force $zip }
$keep = @($resultsFile) + @(Get-ChildItem -Path $Out -File -Filter '*.tsv' | ForEach-Object FullName) +
    @(Get-ChildItem -Path $Out -File -Filter 'compare-*.txt' | ForEach-Object FullName)
Compress-Archive -Path $keep -DestinationPath $zip

Write-Host "`n$($report -join "`n")"
Write-Host "`nWritten: $resultsFile"
Write-Host 'Paste the contents of results.txt back into the chat.'
