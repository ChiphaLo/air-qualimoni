# 把 idf.py build 的结果打包成一次发布：
#   firmware.bin                     在线升级、存储卡、局域网上传共用（文件名是设备下载时用的，不能改）
#   air-qualimoni-vX.Y.Z-usb.zip     USB 烧录整套
#
#   .\tools\release.ps1                                     只打包到 dist\，供检查
#   .\tools\release.ps1 -Publish -NotesFile notes.md        再建立 vX.Y.Z 标签和 GitHub Release（需要 gh 已登录、代码已推送）
#
# 版本号取自 CMakeLists.txt 的 PROJECT_VER。镜像是公开的，编译时预置过 Wi-Fi、服务器地址或令牌的会被拒绝。
param(
    [string]$Build = (Join-Path $PSScriptRoot '..\build'),
    [string]$Repo = 'ChiphaLo/air-qualimoni',
    [string]$NotesFile,
    [switch]$Publish
)
$ErrorActionPreference = 'Stop'
$cfg = Get-Content -Raw -LiteralPath (Join-Path $Build 'config\sdkconfig.json') | ConvertFrom-Json
foreach ($k in 'AM_DEFAULT_WIFI_SSID', 'AM_DEFAULT_WIFI_PASSWORD', 'AM_DEFAULT_SERVER_URL', 'AM_DEFAULT_TOKEN', 'AM_PROVISION_ID') {
    if ($cfg.$k) { throw "这次编译预置了 $k，不能公开发布" }
}
$ver = (Get-Content -Raw -LiteralPath (Join-Path $Build 'project_description.json') | ConvertFrom-Json).project_version
$tag = "v$ver"

$dist = Join-Path $PSScriptRoot "..\dist\$tag"
$usb = Join-Path $dist 'usb'
New-Item -ItemType Directory -Force $usb | Out-Null
Copy-Item (Join-Path $Build 'air_monitor.bin') (Join-Path $dist 'firmware.bin')
Copy-Item (Join-Path $Build 'air_monitor.bin') (Join-Path $usb 'firmware.bin')
Copy-Item (Join-Path $Build 'bootloader\bootloader.bin'), (Join-Path $Build 'partition_table\partition-table.bin'),
    (Join-Path $Build 'ota_data_initial.bin'), (Join-Path $PSScriptRoot 'flash.ps1'), (Join-Path $PSScriptRoot '..\..\LICENSE') $usb
$zip = Join-Path $dist "air-qualimoni-$tag-usb.zip"
Compress-Archive -Path (Join-Path $usb '*') -DestinationPath $zip -Force
Get-FileHash (Join-Path $dist 'firmware.bin'), $zip | ForEach-Object { "$($_.Hash.ToLower())  $(Split-Path -Leaf $_.Path)" }

if ($Publish) {
    $notes = if ($NotesFile) { '--notes-file', $NotesFile } else { , '--generate-notes' }
    gh release create $tag (Join-Path $dist 'firmware.bin') $zip --repo $Repo --title $tag --latest @notes
    exit $LASTEXITCODE
}
