# ROADMAP 7.3 验收①的口径自检：三种改动应该重跑哪些 example。
#
# 用法（在 cpp 目录下）：pwsh -File tests/workbench_scope.ps1 -Thesis build/bin/thesis.exe
#
# 期望（specs/example-workbench-design.md §3）：
#   1. 改 farewell 的函数体      → 只跑 farewell（1 条）
#   2. 改 greet 的函数体         → 跑 greet + shout（2 条，shout 是调用者）
#   3. 改顶层 const              → 全跑（3 条，函数之外的字节变了）
param([string]$Thesis = "build/bin/thesis.exe")

$ErrorActionPreference = "Stop"
$Thesis = (Resolve-Path $Thesis).Path

$dir = Join-Path $env:TEMP ("thesis-wb-scope-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $dir | Out-Null
$file = Join-Path $dir "scope.ths"
$log = Join-Path $dir "out.log"

function Write-Scope {
  param([string]$GreetBody, [string]$FarewellBody, [string]$Suffix)
  $text = @"
const SUFFIX: Text = "$Suffix"

fn greet(name: Text) -> Text
  intent "返回一行问候。"
  example greet("world") => "hello, world"
  otherwise → $GreetBody

fn farewell(name: Text) -> Text
  intent "返回一行道别。"
  example farewell("world") => "bye, world"
  otherwise → $FarewellBody

fn shout(name: Text) -> Text
  intent "问好并加感叹号；它调用 greet，所以 greet 改了它也要重跑。"
  example shout("world") => "hello, world!"
  otherwise → greet(name) + SUFFIX
"@
  Set-Content -Path $file -Value $text -Encoding utf8NoBOM
}

Write-Scope -GreetBody '"hello, " + name' -FarewellBody '"bye, " + name' -Suffix "!"

$proc = Start-Process -FilePath $Thesis `
  -ArgumentList @("workbench", $file, "--poll=20") `
  -RedirectStandardOutput $log -RedirectStandardError (Join-Path $dir "err.log") `
  -NoNewWindow -PassThru

function Wait-Cycle {
  param([int]$Cycle)
  $deadline = (Get-Date).AddSeconds(60)
  while ((Get-Date) -lt $deadline) {
    if (Test-Path $log) {
      $text = Get-Content -Raw -Path $log -ErrorAction SilentlyContinue
      if ($text -and $text -match "第 $Cycle 轮") { return $true }
    }
    Start-Sleep -Milliseconds 5
  }
  return $false
}

function Cycle-Line {
  param([int]$Cycle)
  (Get-Content -Path $log) | Where-Object { $_ -match "第 $Cycle 轮" } | Select-Object -Last 1
}

try {
  if (-not (Wait-Cycle -Cycle 1)) { throw "首轮没跑起来" }
  Start-Sleep -Milliseconds 100
  $results = @()

  # 1. 只改 farewell 的函数体。
  Write-Scope -GreetBody '"hello, " + name' -FarewellBody '"bye, " + name + "1"' -Suffix "!"
  if (-not (Wait-Cycle -Cycle 2)) { throw "第 2 轮没出现" }
  Start-Sleep -Milliseconds 100
  $results += "1. 改 farewell 的函数体  -> " + (Cycle-Line -Cycle 2)

  # 2. 改 greet 的函数体：shout 调用 greet，所以两条都要重跑。
  Write-Scope -GreetBody '"hello, " + name + "2"' -FarewellBody '"bye, " + name + "1"' -Suffix "!"
  if (-not (Wait-Cycle -Cycle 3)) { throw "第 3 轮没出现" }
  Start-Sleep -Milliseconds 100
  $results += "2. 改 greet 的函数体    -> " + (Cycle-Line -Cycle 3)

  # 3. 改顶层 const：函数区间之外变了，全部重跑。
  Write-Scope -GreetBody '"hello, " + name + "2"' -FarewellBody '"bye, " + name + "1"' -Suffix "?"
  if (-not (Wait-Cycle -Cycle 4)) { throw "第 4 轮没出现" }
  Start-Sleep -Milliseconds 100
  $results += "3. 改顶层 const        -> " + (Cycle-Line -Cycle 4)

  $results
}
finally {
  if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force }
  Write-Host "工作目录: $dir"
}