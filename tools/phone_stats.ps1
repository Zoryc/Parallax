<#
.SYNOPSIS
  Samples the scanner app on a phone: PID, thread count (/proc/<pid>/task), the
  reconstruction worker threads, and memory (dumpsys meminfo TOTAL PSS).

.DESCRIPTION
  Prints one line per sample and appends it to -Out (CSV) if given. Read-only: it never
  starts, stops or changes the app. Used for the step 3 stability checks (thread count
  must stay flat across scans; "3dr-worker" must exist at most once).

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\phone_stats.ps1 -Serial RFCR80613VR -Count 60 -Interval 5 -Out scans\x\stats.csv
#>
param(
  [Parameter(Mandatory = $true)][string]$Serial,
  [int]$Count = 1,
  [int]$Interval = 5,
  [string]$Out = '',
  [string]$Package = 'com.lvonasek.arcore3dscanner'
)
$adb = "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe"
if ($Out -and -not (Test-Path $Out)) { 'time,pid,threads,worker_threads,service_threads,pss_kb' | Out-File -Encoding ascii $Out }
for ($i = 0; $i -lt $Count; $i++) {
  $time = Get-Date -Format 'HH:mm:ss'
  $procId = (& $adb -s $Serial shell pidof $Package).Trim()
  if (-not $procId) {
    $line = "$time,,,,,"
  } else {
    $names = & $adb -s $Serial shell "cat /proc/$procId/task/*/comm 2>/dev/null"
    $threads = ($names | Measure-Object).Count
    $worker = ($names | Where-Object { $_ -match '^3dr-worker' } | Measure-Object).Count
    $service = ($names | Where-Object { $_ -match '^service-' } | Measure-Object).Count
    $mem = & $adb -s $Serial shell "dumpsys meminfo $procId" | Select-String -Pattern 'TOTAL PSS:\s+(\d+)|^\s+TOTAL\s+(\d+)' | Select-Object -First 1
    $pss = ''
    if ($mem) { $pss = ($mem.Matches[0].Groups | Where-Object { $_.Success -and $_.Value -match '^\d+$' } | Select-Object -First 1).Value }
    $line = "$time,$procId,$threads,$worker,$service,$pss"
  }
  Write-Output $line
  if ($Out) { $line | Out-File -Encoding ascii -Append $Out }
  if ($i -lt $Count - 1) { Start-Sleep -Seconds $Interval }
}
