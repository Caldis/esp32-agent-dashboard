# dev_flash.ps1 - one-shot build + flash + verify with bridge & port handling.
#
# Usage:
#   pwsh tools/dev_flash.ps1                 # full build + flash + verify
#   pwsh tools/dev_flash.ps1 -Fast           # build + flash + ?stat + ?hw (skip golden diff)
#   pwsh tools/dev_flash.ps1 -NoBridge       # leave bridge stopped after flash
#   pwsh tools/dev_flash.ps1 -Port COM9      # override harness.json port
param(
    [switch]$NoBridge,
    [switch]$Fast,
    [string]$Port = ""
)

$repo  = Split-Path $PSScriptRoot -Parent
$state = Join-Path $env:TEMP 'claude_buddy_hook_state.json'

if (-not $Port) {
    $hlPath = Join-Path $repo 'hardware.local.json'
    if (Test-Path $hlPath) {
        try {
            $hl = Get-Content $hlPath -Raw | ConvertFrom-Json
            $def = $hl.default_board
            if ($def -and $hl.boards.$def.port) { $Port = $hl.boards.$def.port }
        } catch {}
    }
}
if (-not $Port) {
    $hjPath = Join-Path $repo 'harness.json'
    if (Test-Path $hjPath) {
        try {
            $hj = Get-Content $hjPath -Raw | ConvertFrom-Json
            if ($hj.port) { $Port = $hj.port }
        } catch {}
    }
}
if (-not $Port) {
    Write-Error "No serial port configured. Pass -Port <PORT> or create hardware.local.json."
    exit 10
}

# 1. hook cooldown (1h ceiling; removed in finally long before that)
$ts = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds() + 3600
"{""start_ts"": $ts}" | Set-Content -Path $state

# 2. kill bridge - match python processes only
Get-CimInstance Win32_Process -Filter "Name = 'python.exe' OR Name = 'pythonw.exe'" |
    Where-Object { $_.CommandLine -match 'claude_buddy_bridge\.py' } |
    ForEach-Object {
        Write-Host "stopping bridge PID $($_.ProcessId)"
        try { Stop-Process -Id $_.ProcessId -Force -ErrorAction Stop } catch {}
    }
Start-Sleep -Milliseconds 1500  # let Windows release the COM handle

# 3. build + flash (+ verify or fast probe)
$env:PYTHONUTF8 = '1'
$env:CLAUDE_BUDDY_AUTOSTART = '0'
$code = 1
try {
    Push-Location $repo
    if ($Fast) {
        Write-Host "[dev_flash] building..."
        python -m esp_harness build --project .
        $code = $LASTEXITCODE
        if ($code -eq 0) {
            Write-Host "[dev_flash] flashing $Port..."
            python -m esp_harness flash --project . --port $Port
            $code = $LASTEXITCODE
        }
        if ($code -eq 0) {
            Start-Sleep -Milliseconds 3500
            # Drain any residual boot-log bytes glued onto the first USB-CDC line
            python -m esp_harness console --port $Port --cmd "?stat" 2>$null | Out-Null
            Write-Host "[dev_flash] probing ?stat and ?hw on $Port..."
            python -m esp_harness console --port $Port --cmd "?stat" --json
            python -m esp_harness console --port $Port --cmd "?hw" --json
            $code = $LASTEXITCODE
        }
    } else {
        python -m esp_harness cycle --port $Port
        $code = $LASTEXITCODE
    }
    Pop-Location
}
finally {
    # 4. re-enable hook autostart no matter what happened above
    Remove-Item $state -Force -ErrorAction SilentlyContinue
    Remove-Item Env:\CLAUDE_BUDDY_AUTOSTART -ErrorAction SilentlyContinue
    if ($code -eq 0 -and -not $NoBridge) {
        Start-Process -FilePath python `
            -ArgumentList 'tools/claude_buddy_bridge.py','serve','--port-kind','serial','--port',$Port `
            -WorkingDirectory $repo -WindowStyle Hidden
        Write-Host "bridge restarted on $Port"
    } elseif ($code -ne 0) {
        Write-Host "flash FAILED (exit $code) - bridge NOT restarted so $Port stays free for recovery."
        Write-Host "Recover with: python -m esp_harness flash --project $repo --port $Port"
    }
}
exit $code
