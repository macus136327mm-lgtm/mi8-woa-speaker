. "$PSScriptRoot\common.ps1"
$aud = Find-Dev 'AUDD\QCOM0262\*'
if ($aud) {
  $cur = Get-Filters $aud.InstanceId
  if ($cur -contains 'AudFilter') { Set-UpperFilters $aud.InstanceId @($cur | Where-Object { $_ -ne 'AudFilter' }) }
}
& (Need 'asl.exe') /loadtable -d (Need 'DSDT.aml')
Get-WindowsDriver -Online | Where-Object { $_.OriginalFileName -match '\\(tas2557amp|audfilter)\.inf$' } |
  ForEach-Object { & pnputil /delete-driver $_.Driver /uninstall /force }
Remove-Item "$env:SystemRoot\System32\drivers\tas2557_seq.bin" -ErrorAction SilentlyContinue
Write-Host '已卸载，请重启。'
