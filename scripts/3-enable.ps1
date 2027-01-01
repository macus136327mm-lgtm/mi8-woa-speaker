. "$PSScriptRoot\common.ps1"
$amp = Find-Dev 'ACPI\TTAS2557\*'
$flt = Find-Dev 'ACPI\AFLT0001\*'
$aud = Find-Dev 'AUDD\QCOM0262\*'
"功放设备:   $($amp.Status)  $($amp.InstanceId)"
"过滤设备:   $($flt.Status)  $($flt.InstanceId)"
"高通声卡:   $($aud.Status)  $($aud.InstanceId)"
if (-not $amp -or $amp.Status -ne 'OK') { throw '功放驱动没有正常启动，请把上面内容拍照发给我' }
if (-not (Test-Path HKLM:\SYSTEM\CurrentControlSet\Services\AudFilter)) { throw 'AudFilter 服务不存在，请拍照发给我' }
if (-not $aud) { throw '没有高通声卡设备: 先安装高通音频驱动包，再运行本步' }
$cur = Get-Filters $aud.InstanceId
if ($cur -notcontains 'AudFilter') { Set-UpperFilters $aud.InstanceId @(@($cur) + 'AudFilter' | Where-Object { $_ }) }
Write-Host '完成。请重启，然后把音量调到最低再测试。'
