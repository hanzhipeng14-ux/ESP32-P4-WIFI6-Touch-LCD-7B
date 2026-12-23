param([switch]$CheckOnly,[switch]$WarmOnly,[switch]$FullFlash,[switch]$Auto,[switch]$BuildOnly)
$ErrorActionPreference='Stop'
$project=Join-Path $PSScriptRoot 'firmware\brookesia'
$sdk='C:\P4-Pro-SDK'
function Get-ProFileSha256 {
    param([Parameter(Mandatory=$true)][string]$LiteralPath)
    $path=(Get-Item -LiteralPath $LiteralPath -ErrorAction Stop).FullName
    $sha=[System.Security.Cryptography.SHA256]::Create()
    try {
        $stream=[IO.File]::OpenRead($path)
        try { return [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-','') }
        finally { $stream.Dispose() }
    } finally { $sha.Dispose() }
}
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
    if($native.Count -eq 0 -and $Auto){return $null}
    throw '无法唯一识别绑定的 P4，请检查 USB TO UART 数据线和电源'
}
function Assert-ProIdle {
    $busy=Get-CimInstance Win32_Process -Filter "Name='python.exe' OR Name='ninja.exe' OR Name='cmake.exe' OR Name='arduino-cli.exe' OR Name='esptool.exe'" |
        Where-Object { $_.Name -in 'ninja.exe','cmake.exe','esptool.exe' -or $_.CommandLine -match 'idf\.py|esptool(\.py)?\s|arduino-cli.*\s(compile|upload)\s' }
    if($busy){throw '发现正在编译或上传的任务，本次不重复启动'}
}
function Get-P4MonitorProcess {
    Get-CimInstance Win32_Process -Filter "Name='python.exe' OR Name='pythonw.exe'" |
        Where-Object { $_.CommandLine -and $_.CommandLine -match 'p4_monitor\.py' }
}
function Stop-P4Monitor {
    $monitors=@(Get-P4MonitorProcess)
    if(!$monitors.Count){return $false}
    Write-Host '检测到 P4 监控器正在运行，先关闭以释放串口' -ForegroundColor Cyan
    $ids=@($monitors | ForEach-Object {[int]$_.ProcessId})
    $parents=@($monitors | ForEach-Object {[int]$_.ParentProcessId})
    $deadline=(Get-Date).AddSeconds(8)
    try {
        foreach($id in $ids){
            $p=Get-Process -Id $id -ErrorAction Stop
            if($p.MainWindowHandle -ne 0){[void]$p.CloseMainWindow()}
        }
    } catch {}
    while((Get-Date) -lt $deadline){
        $alive=@(Get-P4MonitorProcess | Where-Object {$ids -contains [int]$_.ProcessId})
        if(!$alive.Count){break}
        Start-Sleep -Milliseconds 300
    }
    $alive=@(Get-P4MonitorProcess | Where-Object {$ids -contains [int]$_.ProcessId})
    if($alive.Count){
        foreach($m in $alive){
            try {Stop-Process -Id ([int]$m.ProcessId) -Force -ErrorAction Stop} catch {}
        }
        Start-Sleep -Milliseconds 500
        Write-Host '监控器未在 8 秒内正常退出，已强制关闭' -ForegroundColor Yellow
    } else {
        Write-Host 'P4 监控器已关闭' -ForegroundColor Cyan
    }
    foreach($parentId in $parents){
        try {
            $parent=Get-CimInstance Win32_Process -Filter "ProcessId=$parentId" -ErrorAction Stop
            if($parent.CommandLine -match '运行监控器\.cmd|p4_monitor'){
                Stop-Process -Id $parentId -Force -ErrorAction SilentlyContinue
            }
        } catch {}
    }
    return $true
}
function Start-P4Monitor {
    $launcher=Join-Path $PSScriptRoot 'p4-monitor\运行监控器.cmd'
    if(!(Test-Path -LiteralPath $launcher)){Write-Host '未找到监控器启动脚本，跳过自动打开' -ForegroundColor Yellow;return}
    Start-Process -FilePath $launcher -WorkingDirectory (Split-Path -LiteralPath $launcher) -WindowStyle Normal
    Write-Host '已重新打开 P4 监控器，将自动连接 COM6' -ForegroundColor Cyan
}
$lock=New-Object Threading.Mutex($false,'Local\P4JKProUpdate')
$held=$false
$rc=1
$monitorStopped=$false
try {
    try {$held=$lock.WaitOne(0)} catch [Threading.AbandonedMutexException] {$held=$true}
    if(!$held){throw '更新窗口已经打开'}
    Write-Host '[1/4] 检查设备和工程' -ForegroundColor Cyan
    Assert-ProIdle
    if(!$WarmOnly -and !$BuildOnly){
        $port=Get-ProPort
        if($port){Write-Host "已识别 P4  $port，编译通过后自动刷机"}
        else {$BuildOnly=$true; Write-Host '未连接绑定的 P4，本次只预编译'}
    }
    Set-Location -LiteralPath $project
    if(!(Select-String -Path sdkconfig -Pattern '^CONFIG_ESP_BOARD_NAME="esp32_p4_wifi6_touch_lcd_7b"$' -Quiet) -or
       !(Select-String -Path components\gen_bmgr_codes\gen_board_metadata.yaml -Pattern '^board: esp32_p4_wifi6_touch_lcd_7b\s*$' -Quiet)){throw '开发板配置与 7B 不匹配'}
    if((Get-Item components\Remote\cn22.asset).Length -ne 7551962){throw '中文字库不完整'}
    Write-Host '[2/4] 加载 ESP-IDF 环境' -ForegroundColor Cyan
    $env:IDF_GITHUB_ASSETS='dl.espressif.cn/github_assets'
    $env:PIP_INDEX_URL='https://pypi.tuna.tsinghua.edu.cn/simple'
    $env:PATH="$env:LOCALAPPDATA\Programs\Python\Python312;$env:PATH"
    $env:PYTHONUTF8='1'
    $started=[Diagnostics.Stopwatch]::StartNew()
    $dir=Join-Path $env:LOCALAPPDATA 'P4JK-Pro'
    [void][IO.Directory]::CreateDirectory($dir)
    $cache=Join-Path $dir 'sdk-v1.json'
    $tools=Join-Path $HOME '.espressif'
    $venv=Join-Path $tools 'python_env\idf5.5_py3.12_env'
    $stamp=@($env:PATH,$sdk,$env:IDF_TOOLS_PATH,$env:IDF_PATH)
    foreach($path in @("$sdk\export.bat","$sdk\tools\tools.json","$sdk\tools\activate.py","$sdk\tools\idf.py","$sdk\tools\export_utils","$sdk\tools\requirements","$venv\Scripts\python.exe","$venv\Lib\site-packages","$tools\idf-env.json","$tools\tools")){
        $stamp+="$path=$([IO.File]::GetLastWriteTimeUtc($path).Ticks)"
    }
    $stamp+=Get-ChildItem "$tools\tools\*\*" -Directory | ForEach-Object {$_.FullName}
    $key=$stamp -join '|'
    $vars=$null
    if(!$WarmOnly -and (Test-Path $cache)){
        try {
            $saved=Get-Content -LiteralPath $cache -Raw -Encoding UTF8 | ConvertFrom-Json
            $prevPath=($saved.key -split '\|',2)[0]
            $savedPath=($saved.vars | Where-Object {$_ -like 'PATH=*'})
            if($prevPath -and $savedPath -and $savedPath.EndsWith($prevPath) -and
               $saved.key.Substring($prevPath.Length) -ceq $key.Substring($env:PATH.Length) -and (Get-Item $cache).LastWriteTime -gt (Get-Date).AddDays(-7)){
                $vars=@($saved.vars | Where-Object {$_ -notlike 'PATH=*'})
                $vars+=($savedPath.Substring(0,$savedPath.Length-$prevPath.Length)+$env:PATH)
            }
        } catch {$vars=$null}
    }
    if(!$vars){
        Write-Host '首次准备或环境有变化，正在刷新本机工具缓存'
        $vars=& $env:ComSpec /d /c 'call C:\P4-Pro-SDK\export.bat >nul && set'
        if($LASTEXITCODE){throw '加载 SDK 失败'}
        $vars=@($vars | Where-Object {$_ -match '^(PATH|IDF_PATH|IDF_TOOLS_PATH|IDF_PYTHON_ENV_PATH|IDF_VERSION|ESP_IDF_VERSION|ESP_ROM_ELF_DIR|OPENOCD_SCRIPTS|VIRTUAL_ENV|IDF_PYTHON_CHECK_CONSTRAINTS)='})
        $fresh=$true
    } else {Write-Host '已复用 ESP-IDF 工具环境'}
    foreach($line in $vars){
        if($line -match '^(PATH|IDF_[A-Z_0-9]+|ESP_[A-Z_0-9]+|OPENOCD_SCRIPTS|VIRTUAL_ENV)=(.+)$'){
            [Environment]::SetEnvironmentVariable($Matches[1],$Matches[2],'Process')
        }
    }
    $py=Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts\python.exe'
    $idf=Join-Path $sdk 'tools\idf.py'
    if($env:IDF_PATH -ne $sdk -or !(Test-Path $py)){throw 'SDK 路径异常'}
    Write-Host ('工具环境就绪 {0:N1} 秒' -f $started.Elapsed.TotalSeconds)
    if($fresh -or $CheckOnly){
        & $py $idf --version
        if($LASTEXITCODE){throw 'ESP-IDF 环境检查失败'}
    }
    if($fresh){
        @{key=$key;vars=$vars} | ConvertTo-Json | Set-Content -LiteralPath $cache -Encoding UTF8
    }
    Write-Host ('环境准备耗时 {0:N1} 秒' -f $started.Elapsed.TotalSeconds)
    if($CheckOnly -or $WarmOnly){Write-Host '检查通过，未编译、未刷机'} else {
        if(!$BuildOnly){$monitorStopped=Stop-P4Monitor}
        Write-Host '[3/4] 增量编译，请查看 [已完成/总数]' -ForegroundColor Cyan
        $ready=Join-Path $dir 'prebuilt.txt'
        $head=git rev-parse HEAD
        if($LASTEXITCODE){throw '无法检查源码版本'}
        $state=git status --porcelain --untracked-files=normal -- .
        if($LASTEXITCODE){throw '无法检查工作区'}
        if($Auto -and $state){throw '固件目录有未提交内容，停止自动更新'}
        $fingerprint="$((Get-ProFileSha256 sdkconfig))|$key"
        $reuse=(Test-Path $ready) -and (Test-Path build\build.ninja) -and
               (Test-Path build\CMakeCache.txt) -and ([IO.File]::ReadAllText($ready) -ceq $fingerprint)
        [IO.File]::WriteAllText($ready,'')
        if($reuse){
            Write-Host '命中预编译记录，使用 Ninja 检查依赖并补编变化文件'
            & ninja.exe -C build
        } else {
            & $py $idf build
        }
        if($LASTEXITCODE){throw '编译失败，未刷机'}
        if(!(Select-String -Path build\flash_args -Pattern '^0x1400000\s+.*cn22\.asset\s*$' -Quiet)){throw '刷机清单缺少字库，请检查分区配置'}
        $currentHead=git rev-parse HEAD
        if($LASTEXITCODE -or $currentHead -ne $head){throw '编译期间版本发生变化，已停止'}
        $after=git status --porcelain --untracked-files=normal -- .
        if($LASTEXITCODE -or (!$state -and $after)){throw '编译期间工程发生变化，已停止'}
        if($fingerprint -ceq "$((Get-ProFileSha256 sdkconfig))|$key"){
            [IO.File]::WriteAllText($ready,$fingerprint)
        }
        if($BuildOnly){
            Write-Host '预编译完成。接板后双击一键更新即可。' -ForegroundColor Green
            exit 0
        }
        Assert-ProIdle
        if((Get-ProPort) -ne $port){throw '设备或串口发生变化，请重新运行'}
        $manifest=Get-Content build\flasher_args.json -Raw | ConvertFrom-Json
        if($manifest.app.offset -ne '0x200000' -or $manifest.extra_esptool_args.chip -ne 'esp32p4'){throw '固件或芯片不匹配'}
        $record=Join-Path $dir 'flash-success.txt'
        $signature=@((Get-ProFileSha256 'C:\P4JK工具\P4-usb.local.json'),(Get-ProFileSha256 build\flash_args))
        foreach($image in $manifest.flash_files.psobject.Properties){
            if($image.Name -ne $manifest.app.offset){
                $signature+=(Get-ProFileSha256 -LiteralPath (Join-Path 'build' $image.Value))
            }
        }
        $signature=$signature -join '|'
        $mode='flash'
        if(!$FullFlash -and (Test-Path $record) -and ([IO.File]::ReadAllText($record) -ceq $signature)){
            $mode='app-flash'
            Write-Host "[4/4] 配套资源未变，仅更新应用  $port" -ForegroundColor Cyan
        } else {
            Write-Host "[4/4] 首次更新或资源变化，完整刷写  $port" -ForegroundColor Cyan
            [IO.File]::WriteAllText($record,'')
        }
        & $py $idf -p $port -b 921600 $mode
        if($LASTEXITCODE){
            Write-Host '921600 波特率刷写失败，降回 460800 重试' -ForegroundColor Yellow
            & $py $idf -p $port -b 460800 $mode
        }
        if($LASTEXITCODE){throw '刷机失败，请检查串口是否被占用及上方错误'}
        if($mode -eq 'flash'){[IO.File]::WriteAllText($record,$signature)}
        Write-Host "更新成功  $port" -ForegroundColor Green
    }
    $rc=0
} catch {
    Write-Host "已停止  $($_.Exception.Message)" -ForegroundColor Red
} finally {
    if($monitorStopped){
        try {Start-P4Monitor} catch {Write-Host "监控器自动打开失败  $($_.Exception.Message)" -ForegroundColor Yellow}
    }
    if($held){$lock.ReleaseMutex()}
    $lock.Dispose()
}
exit $rc
