# Forwards TCP connections that arrive on 127.0.0.1:<ListenPort> to
# <TargetHost>:<TargetPort>, one at a time, until the stop file appears or the
# time runs out. Loopback only. Started and stopped by drive.ps1.
#
# Why it exists: the ZeDMD host library fetches its handshake from TCP port 80
# of the device, and the test harness runs in WSL where port 80 cannot be
# bound without root. This listens on port 80 on the Windows side instead.
param(
  [int]$ListenPort = 80,
  [string]$TargetHost = "127.0.0.1",
  [int]$TargetPort = 8080,
  [int]$Seconds = 60,
  [string]$StopFile = ""
)
$ErrorActionPreference = "Stop"
$listener = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Loopback, $ListenPort)
$listener.Start()
try {
  $deadline = (Get-Date).AddSeconds($Seconds)
  $buffer = New-Object byte[] 8192
  while ((Get-Date) -lt $deadline) {
    if ($StopFile -and (Test-Path $StopFile)) { break }
    if (-not $listener.Pending()) { Start-Sleep -Milliseconds 10; continue }
    $client = $listener.AcceptTcpClient()
    $server = $null
    try {
      $client.ReceiveTimeout = 2000
      $in = $client.GetStream()
      $n = 0
      try { $n = $in.Read($buffer, 0, $buffer.Length) } catch { $n = 0 }
      if ($n -gt 0) {
        $server = [System.Net.Sockets.TcpClient]::new($TargetHost, $TargetPort)
        $server.ReceiveTimeout = 3000
        $out = $server.GetStream()
        $out.Write($buffer, 0, $n)
        # The whole response, then one write: the host reads one chunk.
        $response = New-Object System.IO.MemoryStream
        while ($true) {
          $m = 0
          try { $m = $out.Read($buffer, 0, $buffer.Length) } catch { $m = 0 }
          if ($m -le 0) { break }
          $response.Write($buffer, 0, $m)
        }
        $bytes = $response.ToArray()
        if ($bytes.Length -gt 0) { $in.Write($bytes, 0, $bytes.Length) }
      }
    } finally {
      if ($server) { $server.Close() }
      $client.Close()
    }
  }
} finally {
  $listener.Stop()
}
