# USB 烧录整套固件：引导程序、分区表、启动记录、应用。把它和四个 .bin 放在同一目录（Release 里的 usb.zip 就是这样）。
# Wi-Fi、服务器地址、令牌等设置保存在 NVS（0x11000 起）里，不受影响。需要 Python 和 esptool：pip install "esptool<5"
#   .\flash.ps1 -Port COM5              自动复位进下载模式
#   .\flash.ps1 -Port COM5 -Manual      已手动进入下载模式（按住 BOOT 再按一下 RST）
param(
    [Parameter(Mandatory)][string]$Port,
    [switch]$Manual,
    [string]$Python = 'python'
)
$parts = [ordered]@{
    '0x2000'  = 'bootloader.bin'
    '0x10000' = 'partition-table.bin'
    '0x22000' = 'ota_data_initial.bin' # 清空启动记录：总是从 ota_0（0x30000）启动
    '0x30000' = 'firmware.bin'
}
$write = foreach ($addr in $parts.Keys) {
    $file = Join-Path $PSScriptRoot $parts[$addr]
    if (-not (Test-Path -LiteralPath $file)) { throw "找不到 $file" }
    $addr
    $file
}
$before = if ($Manual) { 'no_reset' } else { 'default_reset' }
$opt = '-b', '460800', '--before', $before, '--after', 'hard_reset'
# 芯片直连的 USB-OTG（底板 J8，303A:0012）：esptool 的 stub 在 v3.2 芯片上一启动 USB 就没响应，改用芯片自带的下载程序，约 3 分钟
$dev = Get-CimInstance Win32_PnPEntity | Where-Object { $_.Name -like "*($Port)*" } | Select-Object -First 1
$otg = $dev.PNPDeviceID -like '*VID_303A&PID_0012*'
if ($otg) { $opt = '--before', 'no_reset', '--after', 'no_reset', '--no-stub' }
& $Python -m esptool --chip esp32p4 -p $Port @opt write_flash @write
if ($otg -and $LASTEXITCODE -eq 0) { '写完了，请按一下 RST' }
exit $LASTEXITCODE
