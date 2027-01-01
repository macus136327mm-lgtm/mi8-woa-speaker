. "$PSScriptRoot\common.ps1"
$expected = '9A97ACBBEF4869CC15EC88E5C038BEC744CF5B07D261DF8D9E6A1E1E9D841878'
$key = Get-ChildItem HKLM:\HARDWARE\ACPI\DSDT -Recurse | Where-Object { $_.Property -contains '00000000' } | Select-Object -First 1
$live = $key.GetValue('00000000')
$hash = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($live)).Replace('-', '')
if ($hash -ne $expected) { throw '当前 ACPI 表和制作补丁时的不一样(换过 UEFI?)，已停止，请重新导出发给我' }
$aml = Need 'DSDT.aml'
Write-Host '警告: 如果改完后蓝屏进不了系统，需要用电脑离线删除注册表项才能恢复。'
if ((Read-Host '已备份且有恢复办法，输入 YES 继续') -cne 'YES') { return }
# asl.exe returns 1 even when it succeeds, so check its message instead
$out = & (Need 'asl.exe') /loadtable $aml | Out-String
$out
if ($out -notmatch 'succeeded') { throw 'ACPI 表加载失败' }
Write-Host '完成。请重启，进系统后运行第3步。'
