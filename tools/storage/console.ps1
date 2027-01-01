# iOS's USB console on Windows. usage: console.ps1 -Out FILE [-Seconds N] [-Shot FILE.txt] [-Send "command"]
# Writes the live log to FILE; -Shot also stores the screen as text rows (console.py turns them into a PNG).
param([string]$Out,[int]$Seconds=60,[string]$Shot,[string]$Send,[int]$Step=4)
$end=(Get-Date).AddSeconds($Seconds); $name=$null
while(-not $name -and (Get-Date) -lt $end){
  $d=@(Get-CimInstance Win32_PnPEntity -Filter "PNPDeviceID LIKE 'USB%VID_FFFF&PID_0128%'" -ErrorAction SilentlyContinue)
  foreach($x in $d){ if($x.Name -match '\((COM\d+)\)'){$name=$Matches[1]} }
  if(-not $name){Start-Sleep -Milliseconds 500}
}
if(-not $name){ "no console; Windows sees: " + (($d | ForEach-Object {$_.Name + ' code ' + $_.ConfigManagerErrorCode}) -join '; '); exit 1 }
"console on $name at " + (Get-Date -Format HH:mm:ss)
$p=New-Object System.IO.Ports.SerialPort $name,115200; $p.DtrEnable=$true; $p.RtsEnable=$true; $p.ReadTimeout=200; $p.WriteTimeout=2000
$p.Encoding=[System.Text.Encoding]::GetEncoding(28591); $p.ReadBufferSize=1048576
$log=New-Object System.IO.StreamWriter $Out,$false,$p.Encoding
function Ask([string]$c){
  $p.Write($c+"`n"); $t=New-Object System.Text.StringBuilder; $stop=(Get-Date).AddSeconds(3)
  while((Get-Date) -lt $stop){ $s=$p.ReadExisting(); if($s){[void]$t.Append($s); if($t.ToString().Contains("DitingUSB END $c")){break}}else{Start-Sleep -Milliseconds 3} }
  $t.ToString()
}
try{
  $p.Open(); Start-Sleep -Milliseconds 300
  if($Send){ $r=Ask $Send; $log.Write($r); $r }
  if($Shot){
    $rows=New-Object System.IO.StreamWriter $Shot; $y=0; $h=1
    while($y -lt $h){
      $r=Ask "display pixels band $y 6 $Step"
      if($r -notmatch 'BAND w=(\d+) h=(\d+)'){ "no picture at line ${y}: " + $r.Substring(0,[Math]::Min(160,$r.Length)); break }
      $h=[int]$Matches[2]; $n=0
      foreach($m in [regex]::Matches($r,'(?m)^R(\d{4})\s+([0-9a-f]+)\s*$')){ $rows.WriteLine($m.Groups[1].Value+' '+$m.Groups[2].Value); $n++ }
      if(-not $n){break}; $y+=$n*$Step
    }
    $rows.Close(); "picture lines read up to $y of $h"
  }
  if(-not $Send -or $Seconds -gt 60){ while((Get-Date) -lt $end){ $s=$p.ReadExisting(); if($s){$log.Write($s);$log.Flush()}else{Start-Sleep -Milliseconds 20} } }
}catch{ "ended: " + $_.Exception.Message } finally{ $log.Close(); $p.Dispose() }
