<#
.SYNOPSIS
  Снимает с телефона в режиме Mass Storage журналы, по которым видно, что стало со страницами в приложениях и со входом в
  учётные записи. На телефоне ничего не меняет.
  Copies from a phone in Mass Storage mode the logs that show what happens to web pages in apps and to account sign-in.
  Changes nothing on the phone.

.DESCRIPTION
  Берёт / takes:
    webview-trace.log, webauth-trace.log   журналы движка из папок приложений
    webapp-trace.log                       то же для веб-приложений (PWA); html-host.txt, webapp.txt: счётчики неудачных запусков
    Prefetch                               какие программы запускались и какие DLL загружали
    WER                                    отчёты о падениях за 14 дней, файлы до 60 МБ
    SystemData\ETW                         трассы входа в учётную запись Microsoft (SelfHostMSA), установки приложений
    AppxManifest.xml                       описания установленных приложений (видно, какие из них — веб-приложения)
    files.txt                              размеры, версии и SHA-256 системных файлов, которых касается набор; kit.txt
  Не берёт / does not take: пароли, cookies, почту, сообщения, фото, реестр.
  -TestMainOS, -TestData: для проверки на ПК, папки вместо разделов.
#>
[CmdletBinding()]
param([string]$TestMainOS, [string]$TestData)
$ErrorActionPreference = 'Stop'
$Here = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Path }
$Ru = @((Get-UICulture), (Get-Culture), [Globalization.CultureInfo]::InstalledUICulture).TwoLetterISOLanguageName -contains 'ru'     # PowerShell's UI culture falls back to en-US in some consoles
function L([string]$r, [string]$e) { if ($Ru) { $r } else { $e } }
$name = 'logs_' + (Get-Date -Format 'yyyyMMdd_HHmmss')
$out = Join-Path $(if ((Split-Path -Leaf $Here) -eq 'files') { Split-Path -Parent $Here } else { $Here }) $name     # in the kit: beside the launchers
$lines = New-Object System.Collections.Generic.List[string]
function Say([string]$t, [string]$c = 'Gray') { Write-Host $t -ForegroundColor $c; $lines.Add($t) }
# most of the phone's folders are closed even to administrators: "access denied" means that the folder is there
function Test-There([string]$p) { try { Test-Path -LiteralPath $p -ErrorAction Stop } catch { $true } }
$rc = @('/R:1', '/W:1', '/NP', '/NJH', '/NJS', '/NFL', '/NDL', '/XJ', '/COPY:DT')
if (-not $TestData) { $rc += '/B' }
function Copy-Phone([string]$src, [string]$dst, [string[]]$files, [string[]]$more) {
    if (-not (Test-There $src)) { return }
    $a = @($src, $dst) + @($files | Where-Object { $_ }) + $rc + @($more | Where-Object { $_ })
    & robocopy.exe @a | Out-Null
    if ($LASTEXITCODE -ge 8) { Say "robocopy ${src}: $LASTEXITCODE" 'Yellow' }
}
$temp = @()
function Get-Root($p) {
    if ([int][char]$p.DriveLetter -ne 0) { return "$($p.DriveLetter):\" }
    $used = @(Get-PSDrive -PSProvider FileSystem | ForEach-Object { $_.Name.ToUpperInvariant() })
    $r = @([char[]](90..68) | ForEach-Object { [string]$_ } | Where-Object { $used -notcontains $_ })[0] + ':\'
    Add-PartitionAccessPath -DiskNumber $p.DiskNumber -PartitionNumber $p.PartitionNumber -AccessPath $r
    $script:temp += [pscustomobject]@{ Part = $p; Path = $r }
    for ($i = 0; $i -lt 20 -and -not (Test-Path -LiteralPath $r); $i++) { Start-Sleep -Milliseconds 500 }
    $r
}
$exit = 0
try {
    if ($TestMainOS) { $main = $TestMainOS.TrimEnd('\') + '\'; $data = $TestData.TrimEnd('\') + '\' } else {
        $m = @(Get-Partition | Where-Object { ("$($_.Guid)" -replace '[{}]', '') -eq 'a76b8ce2-0187-4c13-8fca-8651c9b0620a' -and -not (Get-Disk -Number $_.DiskNumber).IsSystem })
        if ($m.Count -ne 1) { throw (L "Телефон найден $($m.Count) раз. Подключите один телефон, переведите его в Mass Storage и запустите ещё раз." "Phones found: $($m.Count). Connect one phone, switch it to Mass Storage and run this again.") }
        $main = Get-Root $m[0]
        $data = ''
        foreach ($p in @(Get-Partition -DiskNumber $m[0].DiskNumber | Where-Object { $_.PartitionNumber -ne $m[0].PartitionNumber -and $_.Size -gt 256MB } | Sort-Object Size -Descending)) {
            $r = Get-Root $p
            if (Test-There "${r}Programs\WindowsApps") { $data = $r; break }
        }
        if (-not $data) { throw (L 'Раздел Data телефона не найден или не читается.' 'The phone''s Data partition was not found or cannot be read.') }
    }
    New-Item -ItemType Directory -Force -Path $out | Out-Null
    Say "MainOS = $main, Data = $data, $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss zzz')"
    Say (L 'Копирую журналы, это займёт минуту-две...' 'Copying the logs, this takes a minute or two...')

    # ---- the system files
    $sys = "${main}Windows\System32"
    $list = foreach ($n in 'EdgeManager.dll', 'EdgeManagerMs.dll', 'Wabapis.dll', 'WabapisMs.dll', 'Wabapis_priv.dll', 'ci.dll', 'ntoskrnl.exe', 'edgehtml.dll', 'mshtml.dll', 'Windows.UI.dll', 'Windows.UI.Xaml.dll', 'WWAHost.exe', 'SpWebBrowserControl.dll', 'AuthHostClient.dll', 'wlidsvc.dll', 'wlidprov.dll', 'Venetium\venetium_engine.dll', 'Venetium\VenetiumWebApps.dll') {
        $f = "$sys\$n"
        if (-not (Test-There $f)) { "$n`t-"; continue }
        try { $i = Get-Item -LiteralPath $f -Force; "$n`t$($i.Length)`t$($i.VersionInfo.FileVersion)`t$((Get-FileHash -LiteralPath $f -Algorithm SHA256).Hash.ToLower())`t$($i.LastWriteTimeUtc.ToString('u'))" } catch { "$n`t$($_.Exception.Message)" }
    }
    $list | Set-Content -LiteralPath "$out\files.txt" -Encoding UTF8
    Copy-Phone "$sys\Venetium" "$out\MainOS\Venetium" @('kit.txt', 'kit.tmp', '*.log')
    Copy-Phone "$sys\winevt\Logs" "$out\MainOS\winevt" $null @('/MAX:60000000')

    # ---- the engine's logs, from every app of every profile
    foreach ($u in 'DefApps', 'Public', 'DefaultAccount', 'WPNONETWORK', 'WPNETWORK', 'WPNETWORKDRM', 'WPNETWORKPII') {
        Copy-Phone "${data}Users\$u\AppData\Local\Packages" "$out\Packages_$u" @('webview-trace*.log', 'webauth-trace*.log', 'webapp-trace*.log', 'html-host.txt', 'webapp.txt') @('/S')
        Copy-Phone "${data}Users\$u\AppData\Local\Microsoft\Windows\WER" "$out\Data\WER_$u" $null @('/S', '/MAX:60000000', '/MAXAGE:14')
    }
    # ---- what ran, what failed
    Copy-Phone "${data}Prefetch" "$out\Data\Prefetch" @('*.pf')
    Copy-Phone "${main}Windows\Prefetch" "$out\MainOS\Prefetch" @('*.pf')
    Copy-Phone "${data}ProgramData\Microsoft\Windows\WER" "$out\Data\WER" $null @('/S', '/MAX:60000000', '/MAXAGE:14')
    Copy-Phone "${data}SystemData\ETW" "$out\Data\ETW" @('SelfHostMSA*', 'SelfHostCritical*', 'DeploymentServer*')
    Copy-Phone "${data}SystemData\NonEtwLogs" "$out\Data\NonEtwLogs"
    # ---- which apps there are, and which of them are web pages in a frame (StartPage)
    Copy-Phone "${data}Programs\WindowsApps" "$out\Data\Apps" @('AppxManifest.xml') @('/S', '/LEV:2')
    Copy-Phone "${main}Windows\SystemApps" "$out\MainOS\SystemApps" @('AppxManifest.xml') @('/S', '/LEV:2')

    # ---- at a glance
    foreach ($t in @(Get-ChildItem -LiteralPath $out -Recurse -File -Filter 'web*-trace*.log' | Sort-Object LastWriteTime)) {
        $x = [IO.File]::ReadAllText($t.FullName)
        $rel = $t.FullName.Substring($out.Length + 1) -replace '^Packages_\w+\\', ''
        Say ("{0}  {1:yyyy-MM-dd HH:mm}  {2:N0} B  Venetium: {3}, EdgeHTML: {4}" -f $rel, $t.LastWriteTime, $t.Length, [regex]::Matches($x, 'engine loaded from|the window opens').Count, [regex]::Matches($x, "router: Microsoft's CreateCoreWebViewControl|stays on EdgeHTML").Count)
    }
    foreach ($t in @(Get-ChildItem -LiteralPath $out -Recurse -File | Where-Object { 'html-host.txt', 'webapp.txt' -contains $_.Name })) { Say "$(L 'не открылось в Venetium' 'did not come up in Venetium'): $($t.FullName.Substring($out.Length + 1) -replace '^Packages_\w+\\', '')  $(([IO.File]::ReadAllText($t.FullName)).Trim())" }
    foreach ($m in @(Get-ChildItem -LiteralPath $out -Recurse -File -Filter 'AppxManifest.xml')) {
        $x = [IO.File]::ReadAllText($m.FullName)
        if ($x -match 'StartPage="([^"]*)"') { Say "$(L 'веб-приложение' 'web app'): $($m.Directory.Name)  $($Matches[1] -replace '\?.*$', '')" }
    }
    [IO.File]::WriteAllLines("$out\summary.txt", $lines, (New-Object Text.UTF8Encoding $true))
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::CreateFromDirectory($out, "$out.zip", [IO.Compression.CompressionLevel]::Optimal, $false)
    Remove-Item -LiteralPath $out -Recurse -Force
    Write-Host ((L "`nГотово: {0} ({1:N1} МБ). Телефон можно отключать через «Безопасное извлечение»." "`nDone: {0} ({1:N1} MB). The phone can be ejected with Safely Remove Hardware.") -f "$out.zip", ((Get-Item -LiteralPath "$out.zip").Length / 1MB)) -ForegroundColor Green
    Write-Host (L 'В архиве есть адреса страниц и названия ваших приложений: не выкладывайте его в открытый доступ.' 'The archive holds page addresses and the names of your apps: do not publish it.') -ForegroundColor Yellow
} catch {
    $exit = 1
    Write-Host "$(L 'ОШИБКА' 'ERROR'): $($_.Exception.Message)" -ForegroundColor Red
} finally {
    foreach ($t in $temp) { try { Remove-PartitionAccessPath -DiskNumber $t.Part.DiskNumber -PartitionNumber $t.Part.PartitionNumber -AccessPath $t.Path } catch { } }
}
exit $exit
