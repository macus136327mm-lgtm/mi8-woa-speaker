$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole('Administrators')
if (-not $admin) { throw '请用“管理员身份”打开命令提示符后再运行' }
function Need($name) { $p = Join-Path $here $name; if (-not (Test-Path $p)) { throw "缺少文件: $name (两个压缩包要解压到同一个文件夹)" }; $p }
function Run($exe, [string[]]$a) { & $exe @a; if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne 3010 -and $LASTEXITCODE -ne 259) { throw "$exe 失败, 代码 $LASTEXITCODE" } }

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class Cfg {
  [DllImport("cfgmgr32.dll", CharSet=CharSet.Unicode)] public static extern int CM_Locate_DevNodeW(out int dn, string id, int flags);
  [DllImport("cfgmgr32.dll", CharSet=CharSet.Unicode)] public static extern int CM_Set_DevNode_Registry_PropertyW(int dn, int prop, byte[] buf, int len, int flags);
}
'@

# 0x12 = CM_DRP_UPPERFILTERS
function Set-UpperFilters([string]$id, [string[]]$list) {
  $dn = 0
  if ([Cfg]::CM_Locate_DevNodeW([ref]$dn, $id, 0) -ne 0) { throw "找不到设备 $id" }
  if ($list.Count) {
    $b = [Text.Encoding]::Unicode.GetBytes(($list -join "`0") + "`0`0")
    $r = [Cfg]::CM_Set_DevNode_Registry_PropertyW($dn, 0x12, $b, $b.Length, 0)
  } else {
    $r = [Cfg]::CM_Set_DevNode_Registry_PropertyW($dn, 0x12, $null, 0, 0)
  }
  if ($r -ne 0) { throw "写入 UpperFilters 失败, 代码 $r" }
}
function Get-Filters([string]$id) {
  @((Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Enum\$id").UpperFilters | Where-Object { $_ })
}
function Find-Dev([string]$pattern) {
  Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -like $pattern } | Select-Object -First 1
}
