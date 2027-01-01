. "$PSScriptRoot\common.ps1"
foreach ($c in 'tas2557amp.cer', 'AudFilter.cer') {
  $p = Need $c
  Run certutil @('-addstore', '-f', 'Root', $p)
  Run certutil @('-addstore', '-f', 'TrustedPublisher', $p)
}
Copy-Item (Need 'tas2557_seq.bin') "$env:SystemRoot\System32\drivers\tas2557_seq.bin" -Force
foreach ($i in 'tas2557amp.inf', 'AudFilter.inf') { Run pnputil @('/add-driver', (Need $i), '/install') }
Write-Host '第1步完成。确认上面没有报错后，再考虑第2步。'
