$ErrorActionPreference='Stop'
Set-Location "$PSScriptRoot/.."
$dir=New-Item -ItemType Directory -Path ("output/sim-"+(Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
$log=Join-Path $dir.FullName 'progress.log'
Write-Host $dir.FullName
try {
    & "$PSScriptRoot/build.cmd" --verify 2>&1 | Tee-Object -FilePath $log
    if ($LASTEXITCODE) { throw "PC build failed: $LASTEXITCODE" }
    $exe=(Resolve-Path output/simulator/P4Simulator.exe).Path
    Set-Location $dir.FullName
    & $exe --verify 2>&1 | Tee-Object -FilePath $log -Append
    if ($LASTEXITCODE) { throw "PC checks failed: $LASTEXITCODE" }
    foreach ($file in 'home.bmp','settings.bmp') {
        if ((Get-Item $file).Length -ne 1843254) { throw "Invalid $file" }
    }
    if (!(Select-String -Path $log -Pattern '^PASS P4 simulator')) { throw 'Missing check result' }
    New-Item -ItemType File -Path '任务已完成'
} catch {
    Add-Content $log $_.Exception.Message
    New-Item -ItemType File -Path (Join-Path $dir.FullName '任务失败')
    throw
}
