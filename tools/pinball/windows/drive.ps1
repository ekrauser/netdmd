# Runs dmdext's console program against the harness and returns when it has
# exited. Everything it starts, it stops. Used by ../run_dmdext.sh.
#
#   -Dir         folder holding dmdext.exe, dmdext.log.config and relay.ps1
#   -HttpTarget  port the harness's HTTP side listens on (reached as localhost)
#   -Millis      how long dmdext shows its test image before it quits by itself
param(
  [Parameter(Mandatory = $true)][string]$Dir,
  [int]$HttpTarget = 8080,
  [int]$Millis = 6000,
  [string]$Format = "rgb24"
)
$ErrorActionPreference = "Stop"
$stop = Join-Path $Dir "relay.stop"
Remove-Item -Force -ErrorAction SilentlyContinue $stop

$relay = Start-Process -FilePath "powershell.exe" -WindowStyle Hidden -PassThru -ArgumentList @(
  "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", "`"$(Join-Path $Dir 'relay.ps1')`"",
  "-ListenPort", "80", "-TargetHost", "127.0.0.1", "-TargetPort", "$HttpTarget",
  "-Seconds", "120", "-StopFile", "`"$stop`"")
Start-Sleep -Milliseconds 1000
if ($relay.HasExited) { throw "the relay could not listen on 127.0.0.1:80 (is the port in use?)" }

try {
  # Only the ZeDMD WiFi output: "-d auto" would also probe USB displays.
  $dmdext = Start-Process -FilePath (Join-Path $Dir "dmdext.exe") -WorkingDirectory $Dir `
    -WindowStyle Hidden -PassThru `
    -RedirectStandardOutput (Join-Path $Dir "dmdext.out.txt") `
    -RedirectStandardError (Join-Path $Dir "dmdext.err.txt") `
    -ArgumentList @("test", "-d", "zedmdwifi", "--zedmd-wifi-address=127.0.0.1",
                    "--format", $Format, "--skip-analytics", "--quit-after", "$Millis")
  if (-not $dmdext.WaitForExit($Millis + 20000)) {
    Stop-Process -Id $dmdext.Id -Force
    Write-Output "dmdext did not quit by itself and was stopped"
  }
} finally {
  New-Item -ItemType File -Path $stop -Force | Out-Null
  if (-not $relay.WaitForExit(5000)) { Stop-Process -Id $relay.Id -Force }
  Remove-Item -Force -ErrorAction SilentlyContinue $stop
}
