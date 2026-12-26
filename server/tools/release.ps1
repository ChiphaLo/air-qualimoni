# 发布服务器：把已提交的 server/ 打成 airmon-server.tar.gz，各台服务器的网页上随后会出现“更新到 X.Y.Z”。
#
#   .\tools\release.ps1                                     只打包到 dist\，供检查
#   .\tools\release.ps1 -Publish -NotesFile notes.md        再建立 server-vX.Y.Z 标签和 Release（需要 gh 已登录、代码已推送）
#
# 版本号取自 airmon_server.py 的 VERSION。这类 Release 不能标成 Latest：设备在线升级找的是 Latest，那必须是固件。
param(
    [string]$Repo = 'ChiphaLo/air-qualimoni',
    [string]$NotesFile,
    [switch]$Publish
)
$ErrorActionPreference = 'Stop'
$root = Resolve-Path (Join-Path $PSScriptRoot '..\..')
if (git -C $root status --porcelain -- server LICENSE) { throw '有没提交的改动' }
$ver = [regex]::Match((git -C $root show HEAD:server/airmon_server.py | Out-String), '(?m)^VERSION = "(\d+\.\d+\.\d+)"').Groups[1].Value
if (-not $ver) { throw '读不出版本号' }
$tag = "server-v$ver"

$dist = Join-Path $PSScriptRoot "..\dist\$tag"
New-Item -ItemType Directory -Force $dist | Out-Null
$pkg = Join-Path $dist 'airmon-server.tar.gz'   # 文件名是更新程序下载时用的，不能改
git -C $root archive --format=tar.gz -o $pkg HEAD LICENSE server/README.md server/airmon_server.py server/airmon_analysis.py server/airmon_update.py server/web server/deploy
if ($LASTEXITCODE) { exit $LASTEXITCODE }
"$((Get-FileHash $pkg).Hash.ToLower())  $(Split-Path -Leaf $pkg)"

if ($Publish) {
    $sha = git -C $root rev-parse HEAD
    $notes = if ($NotesFile) { '--notes-file', $NotesFile } else { '--notes', '' }
    gh release create $tag $pkg --repo $Repo --target $sha --title "服务器 v$ver" --latest=false @notes
    exit $LASTEXITCODE
}
