# ROADMAP 7.3 验收①的测量脚本：改函数体 → 新结果出现在 stdout 的时间。
#
# 用法（在 cpp 目录下）：
#   pwsh -File tests/workbench_latency.ps1 -Thesis build/bin/thesis.exe -Rounds 12
#
# 口径：从**文件写盘完成**的那一刻，到 workbench 打出这一轮结果的那一刻。
# 轮询文件的间隔是 2 ms，所以这里含了最多 2 ms 的观测误差；workbench 自己的
# `--poll` 默认 20 ms 也包含在内 —— 这两个都算在「改完到看见结果」里面。
param(
  [string]$Thesis = "build/bin/thesis.exe",
  [int]$Rounds = 12,
  [int]$Poll = 20
)

$ErrorActionPreference = "Stop"
$Thesis = (Resolve-Path $Thesis).Path

function New-WorkFile {
  param([string]$Path, [string]$FarewellBody)
  $text = @"
const SUFFIX: Text = "!"

fn greet(name: Text) -> Text
  intent "返回一行问候。"
  example greet("world") => "hello, world"
  otherwise → "hello, " + name

fn farewell(name: Text) -> Text
  intent "返回一行道别。"
  example farewell("world") => "bye, world"
  otherwise → $FarewellBody

fn shout(name: Text) -> Text
  intent "问好并加感叹号；它调用 greet，所以 greet 改了它也要重跑。"
  example shout("world") => "hello, world!"
  otherwise → greet(name) + SUFFIX
"@
  Set-Content -Path $Path -Value $text -Encoding utf8NoBOM
}

$dir = Join-Path $env:TEMP ("thesis-wb-bench-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $dir | Out-Null
$file = Join-Path $dir "bench.ths"
$log = Join-Path $dir "out.log"
New-WorkFile -Path $file -FarewellBody '"bye, " + name'

$proc = Start-Process -FilePath $Thesis `
  -ArgumentList @("workbench", $file, "--poll=$Poll") `
  -RedirectStandardOutput $log -RedirectStandardError (Join-Path $dir "err.log") `
  -NoNewWindow -PassThru

function Wait-Cycle {
  param([int]$Cycle, [datetime]$Deadline)
  while ((Get-Date) -lt $Deadline) {
    if ((Test-Path $log)) {
      $text = Get-Content -Raw -Path $log -ErrorAction SilentlyContinue
      if ($text -and $text -match "第 $Cycle 轮") { return (Get-Date) }
    }
    Start-Sleep -Milliseconds 2
  }
  return $null
}

try {
  # 第一轮（首次全跑）不算进中位数。
  if (-not (Wait-Cycle -Cycle 1 -Deadline (Get-Date).AddSeconds(60))) { throw "首轮没跑起来" }
  Start-Sleep -Milliseconds 120

  $samples = @()
  $plan = @()
  for ($i = 1; $i -le $Rounds; $i++) {
    # 每一轮换一个**等价的**函数体写法? 不行 —— 必须真的改语义，否则摘要不变、
    # 就不会重跑。所以每轮换一个不同的后缀字面量。
    $body = '"bye, " + name + "-' + $i + '"'
    New-WorkFile -Path $file -FarewellBody $body
    $written = Get-Date
    $seen = Wait-Cycle -Cycle ($i + 1) -Deadline $written.AddSeconds(30)
    if ($null -eq $seen) { throw ("第 " + ($i + 1) + " 轮没出现") }
    $ms = [math]::Round((New-TimeSpan -Start $written -End $seen).TotalMilliseconds, 1)
    $samples += $ms
    $plan += "  第 $($i+1) 轮: $ms ms"
  }
  "每一轮（改 farewell 的函数体 → 结果出现）："
  $plan
  $sorted = $samples | Sort-Object
  $median = if ($sorted.Count % 2 -eq 1) {
    $sorted[[int](($sorted.Count - 1) / 2)]
  } else {
    [math]::Round((($sorted[$sorted.Count / 2 - 1] + $sorted[$sorted.Count / 2]) / 2), 1)
  }
  ""
  "样本数: $($samples.Count)"
  "中位数: $median ms"
  "最小: $($sorted[0]) ms"
  "最大: $($sorted[-1]) ms"
  ""
  "最后一轮 workbench 的输出："
  (Get-Content -Path $log | Select-Object -Last 6)
}
finally {
  if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force }
  Write-Host "工作目录: $dir"
}
