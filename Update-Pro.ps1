param([switch]$CheckOnly)
$ErrorActionPreference='Stop'
$project=Join-Path $PSScriptRoot 'firmware\brookesia'
$sdk='C:\P4-Pro-SDK'
function Get-ProPort {
    $id=Get-Content -Raw -LiteralPath 'C:\P4JK工具\P4-usb.local.json' -Encoding UTF8 | ConvertFrom-Json
    if($id.uart -notmatch '^[a-z0-9]+$' -or $id.native -notmatch '^([0-9a-f]{2}:){5}[0-9a-f]{2}$'){throw 'USB 绑定无效'}
    $base='HKLM:\SYSTEM\CurrentControlSet\Enum'
    $parent=Join-Path $base ('USB\VID_303A&PID_1001\'+$id.native)
    $cid=Get-ItemPropertyValue -LiteralPath $parent -Name ContainerID -ErrorAction SilentlyContinue
    $ports=[IO.Ports.SerialPort]::GetPortNames()
    $native=@()
    foreach($d in (Get-CimInstance Win32_PnPEntity -Filter "PNPClass='Ports' AND ConfigManagerErrorCode=0")){
        $key=$d.PNPDeviceID
        $uart=$key -eq ('USB\VID_1A86&PID_55D3\'+$id.uart)
        if(!$uart -and $key -notlike 'USB\VID_303A&PID_1001&MI_00\*'){continue}
        $reg=Join-Path $base $key
        if(!$uart -and (!$cid -or (Get-ItemPropertyValue -LiteralPath $reg -Name ContainerID) -ne $cid)){continue}
        $port=Get-ItemPropertyValue -LiteralPath (Join-Path $reg 'Device Parameters') -Name PortName
        if($port -notmatch '^COM[0-9]+$' -or $ports -notcontains $port){continue}
        if($uart){return $port}
        $native+=$port
    }
    if($native.Count -eq 1){return $native[0]}
    throw '无法唯一识别绑定的 P4，请检查 USB TO UART 数据线和电源'
}
function Assert-ProIdle {
    $busy=Get-CimInstance Win32_Process -Filter "Name='python.exe' OR Name='ninja.exe' OR Name='cmake.exe' OR Name='arduino-cli.exe' OR Name='esptool.exe'" |
        Where-Object { $_.Name -in 'ninja.exe','cmake.exe','esptool.exe' -or $_.CommandLine -match 'idf\.py|esptool(\.py)?\s|arduino-cli.*\s(compile|upload)\s' }
    if($busy){throw '发现正在编译或上传的任务，本次不重复启动'}
}
$lock=New-Object Threading.Mutex($false,'Local\P4JKProUpdate')
$held=$false
$rc=1
try {
    try {$held=$lock.WaitOne(0)} catch [Threading.AbandonedMutexException] {$held=$true}
    if(!$held){throw '更新窗口已经打开'}
    Write-Host '[1/4] 检查设备和工程' -ForegroundColor Cyan
    Assert-ProIdle
    $port=Get-ProPort
    Write-Host "已识别 P4  $port"
    Set-Location -LiteralPath $project
    if(!(Select-String -Path sdkconfig -Pattern '^CONFIG_ESP_BOARD_NAME="esp32_p4_wifi6_touch_lcd_7b"$' -Quiet) -or
       !(Select-String -Path components\gen_bmgr_codes\gen_board_metadata.yaml -Pattern '^board: esp32_p4_wifi6_touch_lcd_7b\s*$' -Quiet)){throw '开发板配置与 7B 不匹配'}
    if((Get-Item components\Remote\cn22.asset).Length -ne 7551962){throw '中文字库不完整'}
    Write-Host '[2/4] 加载 ESP-IDF 环境' -ForegroundColor Cyan
    $env:IDF_GITHUB_ASSETS='dl.espressif.cn/github_assets'
    $env:PIP_INDEX_URL='https://pypi.tuna.tsinghua.edu.cn/simple'
    $env:PATH="$env:LOCALAPPDATA\Programs\Python\Python312;$env:PATH"
    $env:PYTHONUTF8='1'
    $vars=& $env:ComSpec /d /c 'call C:\P4-Pro-SDK\export.bat >nul && set'
    if($LASTEXITCODE){throw '加载 SDK 失败'}
    foreach($line in $vars){
        if($line -match '^(PATH|IDF_[A-Z_0-9]+|ESP_[A-Z_0-9]+|OPENOCD_SCRIPTS|VIRTUAL_ENV)=(.+)$'){
            [Environment]::SetEnvironmentVariable($Matches[1],$Matches[2],'Process')
        }
    }
    $py=Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts\python.exe'
    $idf=Join-Path $sdk 'tools\idf.py'
    if($env:IDF_PATH -ne $sdk -or !(Test-Path $py)){throw 'SDK 路径异常'}
    & $py $idf --version
    if($LASTEXITCODE){throw 'ESP-IDF 环境检查失败'}
    if($CheckOnly){Write-Host '检查通过，未编译、未刷机'} else {
        Write-Host '[3/4] 增量编译，请查看 [已完成/总数]' -ForegroundColor Cyan
        & $py $idf build
        if($LASTEXITCODE){throw '编译失败，未刷机'}
        if(!(Select-String -Path build\flash_args -Pattern '^0x1400000\s+.*cn22\.asset\s*$' -Quiet)){throw '刷机清单缺少字库，请检查分区配置'}
        Assert-ProIdle
        if((Get-ProPort) -ne $port){throw '设备或串口发生变化，请重新运行'}
        Write-Host "[4/4] 正在写入固件和字库  $port" -ForegroundColor Cyan
        & $py $idf -p $port flash
        if($LASTEXITCODE){throw '刷机失败，请检查串口是否被占用及上方错误'}
        Write-Host "更新成功  $port" -ForegroundColor Green
    }
    $rc=0
} catch {
    Write-Host "已停止  $($_.Exception.Message)" -ForegroundColor Red
} finally {
    if($held){$lock.ReleaseMutex()}
    $lock.Dispose()
}
exit $rc
