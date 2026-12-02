#Requires -Version 5.1
<#
.SYNOPSIS
    把电脑当前时间写入开发板（7 字节协议），可选循环保持对齐。

.DESCRIPTION
    协议：年(0-99 表示 2000-2099) 月 日 星期(1-7) 时 分 秒，共 7 字节，115200 8N1。
    发送前会等到电脑时钟秒边界附近（毫秒 < 60）再组包，减少 1 秒级的抖动。

    开发板每收到 1 个字节返回 1 个累计计数字节，因此正确应答恰好是 7 个
    连续递增（255 后回 0）的字节。

.PARAMETER Port
    串口名，如 COM22。省略时自动挑选唯一的非蓝牙串口。

.PARAMETER Watch
    大于 0 时进入循环，每 Watch 秒重新对齐一次（Ctrl+C 退出）。

.PARAMETER WaitSeconds
    端口被占用时最多重试多少秒。

.EXAMPLE
    .\sync_pc_time.ps1
.EXAMPLE
    .\sync_pc_time.ps1 -Watch 30
#>
param(
    [string]$Port,
    [int]$Watch = 0,
    [int]$WaitSeconds = 10
)

$ErrorActionPreference = 'Stop'

function Find-BoardPort {
    $candidates = Get-CimInstance Win32_PnPEntity |
        Where-Object { $_.Name -match '\(COM\d+\)' -and $_.Name -notmatch '蓝牙|Bluetooth' }
    if ($candidates.Count -eq 1 -and $candidates[0].Name -match '\((COM\d+)\)') {
        return $matches[1]
    }
    $all = [System.IO.Ports.SerialPort]::GetPortNames() | Sort-Object
    if ($candidates.Count -gt 1) {
        Write-Host "检测到多个非蓝牙串口，请用 -Port 指定：" -ForegroundColor Yellow
        $candidates | ForEach-Object { Write-Host ("  " + $_.Name) }
    } elseif ($all.Count -eq 0) {
        Write-Host "未检测到任何串口，请检查 USB 线是否插好。" -ForegroundColor Red
    }
    return $null
}

function Open-BoardPort([string]$name, [int]$waitSeconds) {
    $sp = New-Object System.IO.Ports.SerialPort($name, 115200,
        [System.IO.Ports.Parity]::None, 8, [System.IO.Ports.StopBits]::One)
    $sp.Handshake = [System.IO.Ports.Handshake]::None
    $sp.DtrEnable = $false
    $sp.RtsEnable = $false
    $deadline = (Get-Date).AddSeconds($waitSeconds)
    while ($true) {
        try {
            $sp.Open()
            return $sp
        } catch {
            if ((Get-Date) -gt $deadline) {
                $holder = Get-Process UartAssist, sscom, XCOM, putty -ErrorAction SilentlyContinue
                Write-Host ("无法打开 " + $name + "：" + $_.Exception.Message) -ForegroundColor Red
                if ($holder) {
                    Write-Host ("占用者可能是：" + (($holder | ForEach-Object { $_.ProcessName + "(PID " + $_.Id + ")" }) -join ", ")) -ForegroundColor Yellow
                }
                Write-Host "请先关闭串口调试助手 / 退出调试会话，再重新运行。" -ForegroundColor Yellow
                return $null
            }
            Start-Sleep -Milliseconds 400
        }
    }
}

function Sync-Once([System.IO.Ports.SerialPort]$sp) {
    # 等到秒边界附近再发，避免刚发完电脑就进下一秒
    while ((Get-Date).Millisecond -gt 60) { Start-Sleep -Milliseconds 5 }

    $t0 = Get-Date
    $dow = [int]$t0.DayOfWeek
    if ($dow -eq 0) { $dow = 7 }                     # 周日 = 7，与协议一致
    $tx = [byte[]]@(($t0.Year - 2000), $t0.Month, $t0.Day, $dow,
                    $t0.Hour, $t0.Minute, $t0.Second)

    $sp.DiscardInBuffer()
    $sp.Write($tx, 0, 7)
    $sp.BaseStream.Flush()

    $rx = New-Object 'System.Collections.Generic.List[byte]'
    $deadline = (Get-Date).AddSeconds(2)
    while ((Get-Date) -lt $deadline -and $rx.Count -lt 14) {
        if ($sp.BytesToRead -gt 0) { $rx.Add([byte]$sp.ReadByte()) }
        else { Start-Sleep -Milliseconds 5 }
    }

    $continuous = $rx.Count -eq 7
    for ($i = 1; $i -lt $rx.Count; $i++) {
        if ($rx[$i] -ne (($rx[$i - 1] + 1) -band 255)) { $continuous = $false }
    }

    [pscustomobject]@{
        Time       = $t0
        Weekday    = $dow
        Tx         = ($tx | ForEach-Object { $_.ToString('X2') }) -join ' '
        RxCount    = $rx.Count
        Rx         = if ($rx.Count -gt 0) { ($rx | ForEach-Object { $_.ToString('X2') }) -join ' ' } else { '(无)' }
        Continuous = $continuous
    }
}

# ---------------------------------------------------------------- 主流程
if (-not $Port) { $Port = Find-BoardPort }
if (-not $Port) { exit 1 }

$sp = Open-BoardPort $Port $WaitSeconds
if (-not $sp) { exit 1 }

try {
    $weekdayEn = @('Monday', 'Tuesday', 'Wednesday', 'Thursday', 'Friday', 'Saturday', 'Sunday')
    $first = $true
    while ($true) {
        $r = Sync-Once $sp

        if ($first) {
            Write-Host ("端口     : " + $Port) -ForegroundColor Cyan
            $first = $false
        }

        $line = "{0}   TX={1}   应答={2} 字节 {3}" -f `
            $r.Time.ToString('HH:mm:ss'), $r.Tx, $r.RxCount, $r.Rx

        if ($r.RxCount -eq 7 -and $r.Continuous) {
            Write-Host ($line + "   OK") -ForegroundColor Green
        } elseif ($r.RxCount -eq 0) {
            Write-Host ($line + "   无应答：确认固件已烧录、串口未被其他程序占用") -ForegroundColor Red
        } else {
            Write-Host ($line + "   应答异常：检查分组对齐，必要时复位开发板") -ForegroundColor Red
        }

        if ($Watch -le 0) {
            Write-Host ""
            Write-Host ("LCD 应显示：" + $r.Time.ToString('HH:mm:ss')) -ForegroundColor Cyan
            Write-Host ("             {0}-{1:D2}-{2:D2}  {3}" -f $r.Time.Year, $r.Time.Month,
                        $r.Time.Day, $weekdayEn[$r.Weekday - 1]) -ForegroundColor Cyan
            break
        }

        # 循环模式：等到下一个对齐点
        $next = $r.Time.AddSeconds($Watch)
        while ((Get-Date) -lt $next) { Start-Sleep -Milliseconds 50 }
    }
}
finally {
    if ($sp.IsOpen) { $sp.Close() }
}
