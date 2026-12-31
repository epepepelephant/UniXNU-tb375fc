#Requires -Version 5.1
<#
================================================================================
 TB375FC 考前 Windows 一键预检（precheck-tb375fc.ps1）
 项目：UniXNU-TB375FC（Lenovo 小新 Pad Pro 12.7 2025 原生 macOS + 保留原厂 Android）
 用途：上机周（2027-01-11 起）之前，在 Windows 电脑上把
       「文件齐不齐、哈希对不对、工具能不能动」一次性提前验掉。
 本脚本只读：不修改任何物料文件、绝不接触平板；唯一写入 = 自己的日志文件。

 【用法】（Windows 自带 PowerShell 5.1 或 PowerShell 7.x 均可）
   1) 打开 PowerShell：Win+X → 「Windows PowerShell」
      先放行本会话的执行策略（只影响当前窗口，不改系统全局设置）：
        Set-ExecutionPolicy -Scope Process Bypass
   2) cd 到脚本所在目录后运行：
        .\precheck-tb375fc.ps1                # 完整预检：含 ~25 GB 固件哈希，约 5-15 分钟
        .\precheck-tb375fc.ps1 -Quick         # 快速：跳过大文件哈希，只比对字节数（强校验已足够抓错拷/断拷）
        .\precheck-tb375fc.ps1 -FixTips       # 每个失败/警告项附补救指引（抄自 op-cards.md）
      或不 cd 直接：
        powershell -ExecutionPolicy Bypass -File C:\path\to\precheck-tb375fc.ps1 -FixTips
   3) 参数：
        -Root <目录>          物料根目录（默认 C:\tb375fc，即 op-cards §1.2 约定）
        -Quick                跳过 >1 GiB 文件的 SHA256（仍校验大小）
        -FixTips              打印 FAIL/WARN 项的补救指引
        -SevenZipPath <路径>  手动指定 7z.exe（默认自动找 PATH 与常见安装位）
        -NoPause              结束后不停留（默认会等一次回车，方便看结果）
   4) 结果：逐项 [PASS]/[FAIL]/[WARN]/[INFO] + 总结；
      日志写入 <Root>\logs\precheck-YYYYMMDD-HHmmss.txt（logs 不存在则写 %TEMP%）。
      退出码：0 = 无 FAIL（可以开始 Day1）；1 = 有 FAIL（还缺 N 项）；2 = 环境错误。

 【它检查什么】（依据 rescue-kit.md §2-§3 / op-cards.md §1.2-§1.4 / ready-to-flash-kit.md 镜像矩阵）
   A 目录结构：C:\tb375fc\{firmware,tools,backup,unlock,images,logs}
   B 固件包 4 个：091/103/287/TB373FU-029 在场 + 字节数 + SHA256（期望值内置）；
      103 包密码验证（7z t -p'FC(fv:SknR'，需 7-Zip，约 1-3 分钟）
   C 关键工具：SPFT（091 包内 tool\SPFlashToolV6.exe 主用 / SPFT_V6.2404 备用）；
      platform-tools 的 adb.exe/fastboot.exe 且 fastboot --version 能跑；
      mtkclient-main.zip；UsbDk 1.0.22 x64
   D LK 物料：社区 lk_a（16,777,216 B，MD5 2c01 开头/SHA256 0ee389 开头）；
      LPMBOX-LK patched（MD5 9f107694 开头）
   E 镜像：C:\tb375fc\images\ 下已知 boot_a/userdata 镜像逐个哈希核对；
      没拷则打印「该拷哪些源文件」；已解压的 091/103 包内关键镜像也核哈希
   F 驱动（尽力而为，只 WARN 不 FAIL）：MTK VCOM/PreLoader、Android Bootloader
      Interface、UsbDk —— 设备没插过时没有记录属正常

 【声明】
   - 期望值逐字抄自仓库文档（2026-12-30/31 版 rescue-kit.md、op-cards.md、
     ready-to-flash-kit.md）；文档更新时请同步脚本内的期望值表。
   - 本脚本在 Linux 上编写，只做过 PowerShell 语法解析级验证，
     未在真 Windows 上跑过 —— 首跑如遇小错请按提示修正（或回报 loop-log.md）。
================================================================================
#>

param(
    [string]$Root = 'C:\tb375fc',
    [switch]$Quick,
    [switch]$FixTips,
    [string]$SevenZipPath = '',
    [switch]$NoPause
)

$ErrorActionPreference = 'Continue'
$script:Results = @()
$script:Log = New-Object System.Collections.Generic.List[string]
$script:Sw = [System.Diagnostics.Stopwatch]::StartNew()
$Fw103Password = 'FC(fv:SknR'

# ---------- 输出工具 ----------

function Out-Line {
    param([string]$Text, [string]$Color = 'Gray')
    Write-Host $Text -ForegroundColor $Color
    $script:Log.Add($Text)
}

function Out-Head {
    param([string]$Text)
    Out-Line '' 'Gray'
    Out-Line ('== ' + $Text + ' ==') 'Cyan'
}

function Add-Res {
    param([string]$Cat, [string]$Item, [string]$Status, [string]$Detail, [string]$Fix = '')
    $script:Results += [PSCustomObject]@{ Cat = $Cat; Item = $Item; Status = $Status; Detail = $Detail; Fix = $Fix }
}

function Get-FileLen {
    param([string]$Path)
    $it = Get-Item -LiteralPath $Path -ErrorAction SilentlyContinue
    if ($null -eq $it) { return -1 }
    return [long]$it.Length
}

function Get-SHA256Of {
    param([string]$Path)
    try {
        return (Get-FileHash -LiteralPath $Path -Algorithm SHA256 -ErrorAction Stop).Hash.ToLowerInvariant()
    } catch { return $null }
}

function Get-MD5Of {
    param([string]$Path)
    try {
        return (Get-FileHash -LiteralPath $Path -Algorithm MD5 -ErrorAction Stop).Hash.ToLowerInvariant()
    } catch { return $null }
}

function Test-HashEq {
    param([string]$Got, [string]$Want)
    if ([string]::IsNullOrEmpty($Got)) { return $false }
    return ($Got -eq $Want.ToLowerInvariant())
}

function Find-FileUnder {
    # 在目录下（含子目录）按文件名通配找文件；返回命中（0 个、1 个或多个 FileInfo）
    # 注意：不要用 return ,$out —— 配合调用方的 @(...) 会双重包一层，取 [0] 会拿到内层数组
    param([string]$Dir, [string]$Filter)
    $out = @()
    if (Test-Path -LiteralPath $Dir -PathType Container) {
        $out = @(Get-ChildItem -LiteralPath $Dir -Recurse -Filter $Filter -File -ErrorAction SilentlyContinue)
    }
    return $out
}

function Format-Bytes {
    param([long]$N)
    if ($N -ge 1073741824) { return ('{0:N2} GiB' -f ($N / 1073741824)) }
    if ($N -ge 1048576) { return ('{0:N1} MiB' -f ($N / 1048576)) }
    return ('{0} B' -f $N)
}

function Get-Elapsed {
    return $script:Sw.Elapsed.ToString('hh\:mm\:ss')
}

# ---------- 开场 ----------

$psVer = $PSVersionTable.PSVersion
if ($psVer.Major -lt 5) {
    Write-Host ('需要 PowerShell 5.1 或更高版本，当前 ' + $psVer.ToString()) -ForegroundColor Red
    exit 2
}

Out-Line ('TB375FC 考前预检  ' + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss') + '  PowerShell ' + $psVer.ToString() + '  根目录 ' + $Root) 'White'
if ($Quick) { Out-Line '模式：-Quick（跳过 >1 GiB 文件哈希，只比大小）' 'Yellow' }
else { Out-Line '模式：完整（含大文件哈希，固件包部分约 5-15 分钟）' 'White' }
Out-Line '红线：本脚本只读，不写任何物料文件，绝不接触平板。' 'DarkGray'

# ---------- A. 目录结构 ----------

Out-Head 'A. 目录结构（op-cards §1.2：C:\tb375fc\{firmware,tools,backup,unlock,images,logs}）'

$needDirs = @('firmware', 'tools', 'backup', 'unlock', 'images', 'logs')
$missingDirs = @()
foreach ($d in $needDirs) {
    $p = Join-Path $Root $d
    if (-not (Test-Path -LiteralPath $p -PathType Container)) { $missingDirs += $d }
}
if ($missingDirs.Count -eq 0) {
    Add-Res 'A目录' ('6 个子目录') 'PASS' ((Join-Path $Root '') + ' 下 firmware/tools/backup/unlock/images/logs 全部在') ''
} else {
    $fix = '在 PowerShell 里执行： foreach ($d in @("' + ($missingDirs -join '","') + '")) { New-Item -ItemType Directory -Force -Path (Join-Path "' + $Root + '" $d) }'
    Add-Res 'A目录' ('6 个子目录') 'FAIL' ('缺 ' + ($missingDirs -join '、')) $fix
}

# ---------- B. 固件包 ----------

Out-Head 'B. 固件包 4 个（rescue-kit.md §2.1 / op-cards §1.2-§1.3 期望值）'

$Firmwares = @(
    [PSCustomObject]@{
        Key = '091'; SubDir = 'firmware\091'
        Name = 'TB375FC_CN_OPEN_USER_M1.491_U_ZUI_16.0.20.091_ST_250117.7z'
        Size = [long]5409124544
        Sha = 'ab7c25e4e0c9149b7ea7b7fb9264dc45610bb0834541b4683fff8887ad8e6ca7'
        Required = $true
        Desc = 'CN 16.0.20.091 降级包（Day2 解锁前降级用；无密码；Day1 还要从它解压 SPFT）'
        Src = '/media/ep/unixnu-build/rescue/firmware/TB375FC_CN_16.0.20.091/'
    },
    [PSCustomObject]@{
        Key = '103'; SubDir = 'firmware\103'
        Name = 'TB375FC_ZUX_1.5.10.103_Tool.7z'
        Size = [long]6802409458
        Sha = '4939675b8a34f11999cc23db44927f494e8e46ccd35c6b241b6141b62a955ae9'
        Required = $true
        Desc = 'CN 1.5.10.103 回厂整包（救援备胎；7z 密码 FC(fv:SknR）'
        Src = '/media/ep/unixnu-build/rescue/firmware/TB375FC_CN_1.5.10.103/'
    },
    [PSCustomObject]@{
        Key = '287'; SubDir = 'firmware\287'
        Name = 'TB375FC_CN_OPEN_USER_M21.814_V_ZUI_17.0.04.287_ST_251031.7z'
        Size = [long]6015218929
        Sha = '1e95e3b39ef05a711fc623f2fa7cabb38ebf324b14a2a0004010dac30a22f490'
        Required = $false
        Desc = 'CN 17.0.04.287（跨区 Red State 排障参考；本路线不需要，可选）'
        Src = '/media/ep/unixnu-build/rescue/firmware/TB375FC_CN_17.0.04.287/'
    },
    [PSCustomObject]@{
        Key = '029'; SubDir = 'firmware\029'
        Name = 'XT2571-1_ROW_MOTO_USER_M21.814_A16_ZUI_17.5.10.029_ST_260525.zip'
        Size = [long]6566659230
        Sha = '81344b95e4997644dce8c8a5f14a43b6a46043d4179d9c2f4e286f648ef2920f'
        Required = $false
        Desc = 'TB373FU ROW 17.5.10.029 全球版备胎（本路线不需要，可选）'
        Src = '/media/ep/unixnu-build/rescue/firmware/TB373FU_ROW_17.5.10.029/'
    }
)

$fwTarget = @{}
foreach ($fw in $Firmwares) {
    $dir = Join-Path $Root $fw.SubDir
    $expectPath = Join-Path $dir $fw.Name
    $target = $null
    $renamed = $false
    if (Test-Path -LiteralPath $expectPath -PathType Leaf) {
        $target = $expectPath
    } elseif (Test-Path -LiteralPath $dir -PathType Container) {
        $cands = @(Get-ChildItem -LiteralPath $dir -File -ErrorAction SilentlyContinue |
            Where-Object { ($_.Extension -eq '.7z') -or ($_.Extension -eq '.zip') })
        if ($cands.Count -ge 1) { $target = $cands[0].FullName; $renamed = $true }
    }
    $fwTarget[$fw.Key] = $target

    $label = ('固件 ' + $fw.Key + '（' + $fw.Desc + '）')
    if ($null -eq $target) {
        $fix = ('从 Linux 主机 ' + $fw.Src + ' 复制 ' + $fw.Name + ' 到 ' + $dir + '（op-cards §1.2 表）')
        if ($fw.Required) { Add-Res 'B固件' $label 'FAIL' ('缺失：' + $expectPath) $fix }
        else { Add-Res 'B固件' $label 'WARN' ('缺失（可选包）：' + $expectPath) $fix }
        continue
    }

    $len = Get-FileLen $target
    $nameNote = ''
    if ($renamed) { $nameNote = '（目录内按扩展名找到：' + (Split-Path $target -Leaf) + '，文件名与文档不一致，请确认没拷错）' }
    if ($len -ne $fw.Size) {
        Add-Res 'B固件' $label 'FAIL' ('字节数不符：' + $target + ' = ' + $len + ' B，期望 ' + $fw.Size + ' B' + $nameNote) ('重新复制/重新下载（op-cards §1.3：任何一项不符 → 不继续）；记录到 logs\hash-check.txt')
        continue
    }
    if ($Quick) {
        Add-Res 'B固件' $label 'PASS' ('在 + 大小一致（' + (Format-Bytes $len) + '；-Quick 未算 SHA256）' + $nameNote) ''
        continue
    }
    Out-Line ('   算 SHA256：' + $target + '（' + (Format-Bytes $len) + '）...') 'DarkGray'
    $got = Get-SHA256Of $target
    if (Test-HashEq $got $fw.Sha) {
        Add-Res 'B固件' $label 'PASS' ('SHA256 一致（' + $got.Substring(0, 12) + '...）' + $nameNote) ''
    } else {
        $d = 'SHA256 不符！实际 ' + $got + '，期望 ' + $fw.Sha
        Add-Res 'B固件' $label 'FAIL' $d ('不继续：重新复制/换来源，实际值记入 logs\hash-check.txt（op-cards §1.3）')
    }
}

# B+ 103 包密码验证（7z t 全量测试）
$sevenZip = $null
if ($SevenZipPath -and (Test-Path -LiteralPath $SevenZipPath -PathType Leaf)) {
    $sevenZip = $SevenZipPath
} else {
    $zc = Get-Command '7z.exe' -ErrorAction SilentlyContinue
    if ($null -eq $zc) { $zc = Get-Command '7z' -ErrorAction SilentlyContinue }
    if ($null -eq $zc) { $zc = Get-Command '7za.exe' -ErrorAction SilentlyContinue }
    if ($null -ne $zc -and $zc.Source) { $sevenZip = $zc.Source }
    if ($null -eq $sevenZip) {
        $cands = @('C:\Program Files\7-Zip\7z.exe', 'C:\Program Files (x86)\7-Zip\7z.exe')
        if ($env:LOCALAPPDATA) { $cands += (Join-Path $env:LOCALAPPDATA 'Programs\7-Zip\7z.exe') }
        foreach ($p in $cands) {
            if (Test-Path -LiteralPath $p -PathType Leaf) { $sevenZip = $p; break }
        }
    }
}

if ($null -eq $sevenZip) {
    Add-Res 'B固件' '103 包密码验证（7z t）' 'WARN' '未找到 7-Zip，跳过密码测试' '装 7-Zip（7-zip.org；op-cards §1.1 要求已装 7-Zip），或用 -SevenZipPath 指定；D1-7 也要用它解压 091'
} else {
    $t103 = $fwTarget['103']
    if ($null -eq $t103) {
        Add-Res 'B固件' '103 包密码验证（7z t）' 'WARN' '103 包不在，跳过' ''
    } else {
        Out-Line ('   7z t 全量测试 103 包（' + (Format-Bytes (Get-FileLen $t103)) + '，约 1-3 分钟，用密码 ' + $Fw103Password + '）...') 'DarkGray'
        $code = -1
        $outTxt = ''
        try {
            $out = & $sevenZip 't' ('-p' + $Fw103Password) $t103 '-y' 2>&1
            $code = $LASTEXITCODE
            $outTxt = ($out | Out-String)
        } catch {
            $outTxt = $_.Exception.Message
        }
        if ($code -eq 0) {
            Add-Res 'B固件' '103 包密码验证（7z t）' 'PASS' ('Everything is Ok（7z ' + $sevenZip + '）') ''
        } elseif ($code -eq 1) {
            Add-Res 'B固件' '103 包密码验证（7z t）' 'WARN' '7z 返回 1（有非致命警告），多数可继续；建议重跑看输出' ''
        } else {
            $tail = ($outTxt.Trim() -split "`n" | Select-Object -Last 2) -join ' | '
            if ($outTxt -match 'Wrong password|错误的密码') {
                Add-Res 'B固件' '103 包密码验证（7z t）' 'FAIL' '密码错误' ("密码必须是 FC(fv:SknR（rescue-kit §2.2，LPMBox 源码 UNZIP_PASSWORD）；若确认密码对仍失败 → 包损坏，重新复制")
            } else {
                Add-Res 'B固件' '103 包密码验证（7z t）' 'FAIL' ('7z 退出码 ' + $code + '：' + $tail) ('包可能损坏/被改 → 按 §1.3 重拷；若确认密码对仍失败，回 LPMBox/4pda 核对密码（op-cards D1-7：C2）')
            }
        }
    }
}

# ---------- C. 关键工具 ----------

Out-Head 'C. 关键工具（SPFT / platform-tools / mtkclient / UsbDk）'

# C1 SPFT：091/103 解压目录内 tool\SPFlashToolV6.exe 主用；tools\SPFT_V6（V6.2404 备用）
$spftHits091 = @()
foreach ($r in @('C:\fw\TB375FC_091', 'C:\fw\TB375FC_103', (Join-Path $Root 'fw'))) {
    $hits = Find-FileUnder $r 'SPFlashToolV6.exe'
    if ($hits.Count -ge 1) { $spftHits091 = $hits; break }
}
$spftBackup = @()
foreach ($r in @((Join-Path $Root 'tools\SPFT_V6'), (Join-Path $Root 'tools\SPFT_TB373'))) {
    $hits = Find-FileUnder $r 'SPFlashToolV6.exe'
    if ($hits.Count -ge 1) { $spftBackup = $hits; break }
}
if ($null -eq $spftBackup) { $spftBackup = @() }
if ($spftHits091.Count -ge 1) {
    $exe = $spftHits091[0]
    $lenOk = ($exe.Length -eq [long]3424768)
    $note = $exe.FullName
    if (-not $lenOk) { $note += '（大小 ' + $exe.Length + ' B ≠ 文档值 3,424,768 B，版本可能不对，SPFT 打不开先装 MSVC 运行库）' }
    Add-Res 'C工具' 'SPFT 主用（091/103 包内 SPFlashToolV6.exe）' 'PASS' $note ''
} elseif ($spftBackup.Count -ge 1) {
    Add-Res 'C工具' 'SPFT 主用（091/103 包内 SPFlashToolV6.exe）' 'WARN' ('091 包未解压（无包内 SPFT）；备用 V6.2404 在：' + $spftBackup[0].FullName) ('考前解压 091（D1-7）：7z x -oC:\fw\TB375FC_091 C:\tb375fc\firmware\091\<091包>.7z；包内 tool\SPFlashToolV6.exe 才是主用')
} else {
    Add-Res 'C工具' 'SPFT 主用（091/103 包内 SPFlashToolV6.exe）' 'FAIL' '既没解压 091/103，也没有备用 SPFT_V6' ('两条路：①解压 091 包（含 tool\SPFlashToolV6.exe）②解压 rescue/tools/spflashtool/SP_Flash_Tool_V6.2404_Win.zip 到 C:\tb375fc\tools\SPFT_V6\；SPFT 打不开先查 MSVC x86/x64 运行库（op-cards §1.1）')
}
if ($spftBackup.Count -ge 1) {
    Add-Res 'C工具' 'SPFT 备用（SPFT_V6.2404）' 'PASS' $spftBackup[0].FullName ''
} else {
    Add-Res 'C工具' 'SPFT 备用（SPFT_V6.2404）' 'WARN' '未找到（rescue/tools/spflashtool/SP_Flash_Tool_V6.2404_Win.zip 未解压或未拷）' '解压 SP_Flash_Tool_V6.2404_Win.zip 到 C:\tb375fc\tools\SPFT_V6\（op-cards §1.2）'
}

# C2 platform-tools adb/fastboot
$ptDir = Join-Path $Root 'tools\platform-tools'
$adb = Join-Path $ptDir 'adb.exe'
$fb = Join-Path $ptDir 'fastboot.exe'
if ((Test-Path -LiteralPath $adb -PathType Leaf) -and (Test-Path -LiteralPath $fb -PathType Leaf)) {
    Add-Res 'C工具' 'platform-tools adb.exe/fastboot.exe' 'PASS' $ptDir ''
} else {
    $hits = Find-FileUnder (Join-Path $Root 'tools') 'fastboot.exe'
    if ($hits.Count -ge 1) {
        $fb = $hits[0].FullName
        $adb = Join-Path (Split-Path $fb -Parent) 'adb.exe'
        if (Test-Path -LiteralPath $adb -PathType Leaf) {
            Add-Res 'C工具' 'platform-tools adb.exe/fastboot.exe' 'WARN' ('找到但不在约定位置：' + (Split-Path $fb -Parent)) ('建议移到/重解压到 C:\tb375fc\tools\platform-tools\（Day5 命令按该路径写）')
        } else { $fb = $null }
    }
    if ($null -eq $fb -or -not (Test-Path -LiteralPath $fb -PathType Leaf)) {
        Add-Res 'C工具' 'platform-tools adb.exe/fastboot.exe' 'FAIL' '未找到 adb.exe/fastboot.exe' '解压 rescue/tools/platform-tools/platform-tools-latest-windows.zip（8,188,601 B，SHA256 89d10836...）到 C:\tb375fc\tools\platform-tools\（op-cards §1.2；Day3/5/6 刷机默认用它）'
    }
}

# C3 fastboot --version 能跑
if ($fb -and (Test-Path -LiteralPath $fb -PathType Leaf)) {
    $verOk = $false
    $verTxt = ''
    try {
        $vout = & $fb '--version' 2>&1
        $code = $LASTEXITCODE
        $verTxt = ($vout | Out-String).Trim()
        if ($code -eq 0 -and $verTxt -match 'fastboot') { $verOk = $true }
    } catch { $verTxt = $_.Exception.Message }
    if ($verOk) {
        $first = ($verTxt -split "`n" | Select-Object -First 1).Trim()
        Add-Res 'C工具' 'fastboot --version' 'PASS' $first ''
    } else {
        Add-Res 'C工具' 'fastboot --version' 'FAIL' ('无法执行/输出异常：' + $verTxt) '换官方 platform-tools 重解压（不要用改装版 fastboot）；Windows + 官方 platform-tools 是默认刷机路线（op-cards C4 / ready-to-flash §2.2）'
    }
} else {
    Add-Res 'C工具' 'fastboot --version' 'WARN' 'fastboot.exe 不在，跳过' ''
}

# C4 mtkclient zip
$mcli = Join-Path $Root 'tools\mtkclient\mtkclient-main.zip'
$mHits = @(Get-ChildItem -LiteralPath $mcli -File -ErrorAction SilentlyContinue)
if ($mHits.Count -eq 0) { $mHits = @(Find-FileUnder (Join-Path $Root 'tools') 'mtkclient-main.zip') }
if ($mHits.Count -ge 1) {
    $m = $mHits[0]
    $lenOk = ($m.Length -eq [long]32250136)
    if ($lenOk) {
        $h = ''
        if (-not $Quick) {
            Out-Line ('   算 SHA256：' + $m.FullName + '（32,250,136 B）...') 'DarkGray'
            $h = Get-SHA256Of $m.FullName
        }
        if ($Quick -or (Test-HashEq $h '6bacb373b2174c078905e442a6fccefdcc65ac9afd1a18c661acd8a52e133e28')) {
            $note = $m.FullName
            if ($Quick) { $note += '（-Quick 未算 SHA256）' }
            Add-Res 'C工具' 'mtkclient-main.zip' 'PASS' $note ''
        } else {
            Add-Res 'C工具' 'mtkclient-main.zip' 'FAIL' ('SHA256 不符：' + $h) '重新复制 rescue/tools/mtkclient/mtkclient-main.zip'
        }
    } else {
        Add-Res 'C工具' 'mtkclient-main.zip' 'FAIL' ('大小 ' + $m.Length + ' B ≠ 32,250,136 B：' + $m.FullName) '重新复制'
    }
} else {
    Add-Res 'C工具' 'mtkclient-main.zip' 'FAIL' '未找到' '复制 /media/ep/unixnu-build/rescue/tools/mtkclient/mtkclient-main.zip 到 C:\tb375fc\tools\mtkclient\（Linux 兜底刷机/读分区；BROM 写入必须分片，rescue-kit 场景 H）'
}

# C5 UsbDk
$udk = $null
foreach ($n in @('UsbDk_1.0.22_x64.msi', 'UsbDk_1.0.22_x86.msi')) {
    $hits = @(Find-FileUnder (Join-Path $Root 'tools') $n)
    if ($hits.Count -ge 1) { $udk = $hits[0]; break }
}
if ($null -ne $udk) {
    $wantSha = '91f6f695e1e13c656024e6d3b55620bf08d8835ef05ee0496935ba6bb62466a5'
    $wantLen = [long]6348800
    if ($udk.Name -like '*x86*') { $wantSha = '278c58e0d8d33eba7de51f8cbee78b09f9f3c0ee1c7aae601fd77c7ec69e28ef'; $wantLen = [long]4965817 }
    $lenOk = ($udk.Length -eq $wantLen)
    if (-not $lenOk) {
        Add-Res 'C工具' ('UsbDk（' + $udk.Name + '）') 'FAIL' ('大小 ' + $udk.Length + ' B ≠ ' + $wantLen + ' B') '重新复制 rescue/tools/usbdk/'
    } elseif ($Quick) {
        Add-Res 'C工具' ('UsbDk（' + $udk.Name + '）') 'PASS' ($udk.FullName + '（-Quick 未算 SHA256）') ''
    } else {
        $h = Get-SHA256Of $udk.FullName
        if (Test-HashEq $h $wantSha) { Add-Res 'C工具' ('UsbDk（' + $udk.Name + '）') 'PASS' $udk.FullName '' }
        else { Add-Res 'C工具' ('UsbDk（' + $udk.Name + '）') 'FAIL' ('SHA256 不符：' + $h) '重新复制 rescue/tools/usbdk/（Windows 跑 mtkclient 的 USB 驱动前置）' }
    }
} else {
    Add-Res 'C工具' 'UsbDk' 'FAIL' '未找到 UsbDk_1.0.22_x64.msi' '复制 /media/ep/unixnu-build/rescue/tools/usbdk/UsbDk_1.0.22_x64.msi 到 C:\tb375fc\tools\usbdk\ 并安装（Windows 跑 mtkclient 前置，rescue-kit §3）'
}

# C6 MTK VCOM 驱动安装包 + LPMBox（rescue-kit §3；安装状态在 F 段看，缺包只 WARN）
foreach ($z in @(
        @{ N = 'MediaTek-SP-Driver-v5.2307.zip'; D = 'tools\mtk-driver'; Len = [long]9454437; Sha = '6c8c9c07dee3fd76ec22b26be924de47e2eceb4729d82d98ce5e50c13f7bf0be'; Item = 'MTK VCOM 驱动安装包'; Why = '装上才有 MediaTek PreLoader USB VCOM (Android)（op-cards §1.2/§1.4）' },
        @{ N = 'LPMBox-v4.2.0-win-x86-x64.zip'; D = 'tools\lpmbox'; Len = [long]23705695; Sha = 'daf5638e5cf436042284c3ab1bc4b63b633170c6626028020189c94549fdc0a0'; Item = 'LPMBox v4.2.0（可选 GUI）'; Why = '下载/Disable OTA/LK 完整性检查辅助；不用它的 PRC↔ROW（op-cards §1.2）' }
    )) {
    $hits = @(Find-FileUnder (Join-Path $Root $z.D) $z.N)
    if ($hits.Count -eq 0) {
        Add-Res 'C工具' $z.Item 'WARN' ('未找到：' + (Join-Path $Root $z.D) + '\' + $z.N) ('复制 /media/ep/unixnu-build/rescue/tools/ 对应文件到 ' + (Join-Path $Root $z.D) + '\；' + $z.Why)
    } elseif ($hits[0].Length -ne $z.Len) {
        Add-Res 'C工具' $z.Item 'FAIL' ('大小 ' + $hits[0].Length + ' B ≠ ' + $z.Len + ' B：' + $hits[0].FullName) '重新复制'
    } elseif ($Quick) {
        Add-Res 'C工具' $z.Item 'PASS' ($hits[0].FullName + '（-Quick 未算 SHA256）') ''
    } else {
        $h = Get-SHA256Of $hits[0].FullName
        if (Test-HashEq $h $z.Sha) { Add-Res 'C工具' $z.Item 'PASS' $hits[0].FullName '' }
        else { Add-Res 'C工具' $z.Item 'FAIL' ('SHA256 不符：' + $h) '重新复制' }
    }
}

# C7 已解压的 091/103 包内关键镜像哈希（D1-7 解压后才出现；没解压只 INFO）
foreach ($ex in @(@{ K = '091'; P = 'C:\fw\TB375FC_091' }, @{ K = '103'; P = 'C:\fw\TB375FC_103' })) {
    $fwRoot = $ex.P
    if (-not (Test-Path -LiteralPath $fwRoot -PathType Container)) {
        $altRoot = Join-Path $Root ('fw\TB375FC_' + $ex.K)
        if (Test-Path -LiteralPath $altRoot -PathType Container) { $fwRoot = $altRoot }
        elseif ($ex.K -eq '091') {
            # 091 允许解压在任意 fw 子目录：按明文 scatter 反推
            $alt = Find-FileUnder (Join-Path $Root 'fw') 'MT6897_Android_scatter.xml'
            if ($alt.Count -ge 1) { $fwRoot = (Split-Path $alt[0].FullName -Parent) } else { continue }
        } else {
            # 103 不反推：避免拿 091 的目录误判 103 的镜像（lk 大小不同会误报 FAIL）
            Add-Res 'C工具' '已解压 103 包内镜像核验' 'INFO' '103 回厂包还没解压（要用时：7z x -pFC(fv:SknR -oC:\fw\TB375FC_103 C:\tb375fc\firmware\103\<103包>.7z；解压后重跑本脚本再核）' ''
            continue
        }
    }
    if ($ex.K -eq '091') {
        $want = @(
            @{ N = 'lk.img'; S = [long]3360368; H = 'c28fa92c75254a47b3b84bf4b1a45e874d650d0129033cec88f23683d380e965' },
            @{ N = 'boot.img'; S = [long]67108864; H = 'd791c0d87b9e71143c6424f11f209bc856f28bf86ef530129f654aee5dd944f2' },
            @{ N = 'init_boot.img'; S = [long]8388608; H = '476769fbeccc8ac9905ff6e81ec58cbe60764bea476910e6ba8ed18fe1ded7a9' },
            @{ N = 'dtbo.img'; S = [long]194480; H = '1e7468fd1330c54eeef807b77129f178968dfda2869536af6a4dd438d4dae89e' },
            @{ N = 'vendor_boot.img'; S = [long]67108864; H = '672e30872d6005735487a1087a7b39882a5f4baac1fef8c9d3c9725b8022f55f' },
            @{ N = 'preloader_P98300DA2.bin'; S = [long]792460; H = 'b6323a5f0ecab1bc0c61cd8aac7b77b1ae95ea3d35b54f7d2964d8d4d50c6b7e' },
            @{ N = 'da.auth'; S = [long]2272; H = '647ea68a25097729d2354783f63cf121932b289dcd19eca0ec239f5c88d8236d' }
        )
    } else {
        $want = @(
            @{ N = 'lk.img'; S = [long]3372368; H = '6051d385ed8292dc270b2b0a0e1493da2c427bca0454a94c5e32bf1b6e20d428' },
            @{ N = 'boot.img'; S = [long]67108864; H = '' }
        )
    }
    $bad = 0; $good = 0; $skip = 0; $miss = 0
    foreach ($w in $want) {
        if ([string]::IsNullOrEmpty($w.H)) { $skip++; continue }
        $hits = Find-FileUnder $fwRoot $w.N
        if ($hits.Count -eq 0) { $miss++; continue }
        $f = $hits[0]
        if ($f.Length -ne $w.S) { $bad++; Out-Line ('   [大小不符] ' + $f.FullName + ' = ' + $f.Length + ' B，期望 ' + $w.S + ' B') 'Red'; continue }
        if ($Quick) { $skip++; continue }
        $h = Get-SHA256Of $f.FullName
        if (Test-HashEq $h $w.H) { $good++ } else { $bad++; Out-Line ('   [SHA256 不符] ' + $f.FullName + ' 实际 ' + $h + ' 期望 ' + $w.H) 'Red' }
    }
    # scatter/flash.xml 内容核对（确认芯片/项目，不是别的芯片的包）
    $chipOk = $false; $chipNote = ''
    $scat = Find-FileUnder $fwRoot 'MT6897_Android_scatter.xml'
    if ($scat.Count -ge 1) {
        try {
            $c = Get-Content -LiteralPath $scat[0].FullName -Raw -ErrorAction Stop
            if ($c -match '<platform>MT6897</platform>' -and $c -match 'P98300DA2' -and $c -match '<partition_name>lk_a</partition_name>' -and $c -match '<partition_name>boot_a</partition_name>') {
                $chipOk = $true; $chipNote = 'scatter 芯片 MT6897 / 项目 P98300DA2 / 含 lk_a、boot_a 行'
            } elseif ($c -match 'MT6785') {
                $chipNote = 'scatter 含 MT6785 —— 疑似别的芯片的包，别用它刷！（op-cards §1.3）'
            } else {
                $chipNote = 'scatter 关键字段不全（MT6897/P98300DA2/lk_a），人工打开看一眼'
            }
        } catch { $chipNote = 'scatter 读不了：' + $_.Exception.Message }
    } else {
        $chipNote = '未找到 MT6897_Android_scatter.xml（091/103 包应含明文 scatter；Global 029 包只有加密 .x/.t 属正常）'
    }
    if ($bad -gt 0 -or $miss -gt 0) {
        Add-Res 'C工具' ('已解压 ' + $ex.K + ' 包内镜像核验') 'FAIL' ('不符/缺 ' + $bad + '/' + $miss + ' 项，正确 ' + $good + ' 项；' + $chipNote) '按 op-cards §1.3 表重核；不符 → 重新解压（091 无密码 / 103 用密码 FC(fv:SknR）'
    } elseif ($good -gt 0 -or $chipOk) {
        $q = ''
        if ($Quick) { $q = '（-Quick 只查在场与大小）' }
        Add-Res 'C工具' ('已解压 ' + $ex.K + ' 包内镜像核验') 'PASS' ('关键镜像 ' + $good + ' 项哈希一致' + $q + '；' + $chipNote) ''
    } else {
        Add-Res 'C工具' ('已解压 ' + $ex.K + ' 包内镜像核验') 'INFO' ('目录在但没核到镜像：' + $chipNote) ''
    }
}

# ---------- D. LK 物料 ----------

Out-Head 'D. LK 物料（解锁入口 + 区域补丁件）'

$lkWantSha = '0ee3891f68570b82d0d2b1de7d48700c22bf0cd9f258f5b9e782df6fd587a3f7'
$lkWantMd5 = '2c01c2ecf1768555d75abf0e42cf7a78'
$lkWantLen = [long]16777216
$lk = Join-Path $Root 'unlock\lk_a_community.bin'
$lkHits = @(Get-ChildItem -LiteralPath $lk -File -ErrorAction SilentlyContinue)
$lkNote = ''
if ($lkHits.Count -eq 0) {
    $cands = @(Find-FileUnder (Join-Path $Root 'unlock') 'lk_a*')
    foreach ($c in $cands) { if ($c.Length -eq $lkWantLen) { $lkHits = @($c); $lkNote = '（文件名不是约定的 lk_a_community.bin：' + $c.Name + '）'; break } }
}
if ($lkHits.Count -eq 0) {
    Add-Res 'D-LK' '社区解锁 LK（lk_a_community.bin）' 'FAIL' '未找到 16 MiB 的 lk_a' '复制 /media/ep/unixnu-build/rescue/tools/lk/lk_a → C:\tb375fc\unlock\lk_a_community.bin（MD5 2c01c2ec...，XDA 4717695；不能与 stock lk_a.bin 混）'
} else {
    $f = $lkHits[0]
    if ($f.Length -ne $lkWantLen) {
        Add-Res 'D-LK' '社区解锁 LK（lk_a_community.bin）' 'FAIL' ('大小 ' + $f.Length + ' B ≠ 16,777,216 B：' + $f.FullName) '重新复制 rescue/tools/lk/lk_a'
    } else {
        $md5 = Get-MD5Of $f.FullName
        if (Test-HashEq $md5 $lkWantMd5) {
            Add-Res 'D-LK' '社区解锁 LK（lk_a_community.bin）' 'PASS' ('MD5 2c01c2ec... 一致' + $lkNote) ''
        } else {
            $sha = Get-SHA256Of $f.FullName
            if (Test-HashEq $sha $lkWantSha) {
                Add-Res 'D-LK' '社区解锁 LK（lk_a_community.bin）' 'PASS' ('MD5 不符但 SHA256 一致（罕见，记录实际 MD5 ' + $md5 + '）' + $lkNote) ''
            } else {
                Add-Res 'D-LK' '社区解锁 LK（lk_a_community.bin）' 'FAIL' ('MD5 实际 ' + $md5 + '，期望 ' + $lkWantMd5 + '（SHA256 ' + $sha + '，期望 ' + $lkWantSha + '）') '这不是社区解锁 LK —— 绝不能刷进 lk_a！重新复制 rescue/tools/lk/lk_a'
            }
        }
    }
}

$lpmWantMd5 = '9f1076942879fbf9e588e2a516c5b8da'
$lpmWantSha = 'f1e5b7f3a2cc9ead1c4fc2f57821e27a9ba5a49410cd7d91e1e9922087bbfa66'
$lpmWantLen = [long]3372448
$lpmHits = @(Find-FileUnder (Join-Path $Root 'unlock') 'TB375FC.TB373FU_lk_patched.img')
if ($lpmHits.Count -eq 0) { $lpmHits = @(Find-FileUnder (Join-Path $Root 'unlock') '*lk_patched*.img') }
if ($lpmHits.Count -eq 0) {
    Add-Res 'D-LK' 'LPMBOX-LK patched（区域校验跳过版）' 'WARN' '未找到（只在 CN 机跑 Global/Red State 排障场景 E 用；本路线不需要）' '要备的话：复制 /media/ep/unixnu-build/rescue/tools/lk/TB375FC.TB373FU_lk_patched.img 到 C:\tb375fc\unlock\（MD5 9f107694...；不是解锁工具，勿当解锁 LK 用）'
} else {
    $f = $lpmHits[0]
    if ($f.Length -ne $lpmWantLen) {
        Add-Res 'D-LK' 'LPMBOX-LK patched（区域校验跳过版）' 'FAIL' ('大小 ' + $f.Length + ' B ≠ 3,372,448 B：' + $f.FullName) '重新复制 rescue/tools/lk/TB375FC.TB373FU_lk_patched.img'
    } else {
        $md5 = Get-MD5Of $f.FullName
        if (Test-HashEq $md5 $lpmWantMd5) {
            Add-Res 'D-LK' 'LPMBOX-LK patched（区域校验跳过版）' 'PASS' ('MD5 9f107694... 一致：' + $f.FullName) ''
        } else {
            Add-Res 'D-LK' 'LPMBOX-LK patched（区域校验跳过版）' 'FAIL' ('MD5 实际 ' + $md5 + '，期望 ' + $lpmWantMd5) '重新复制；勿与 stock lk/解锁 LK 混用'
        }
    }
}

# ---------- E. 镜像（C:\tb375fc\images\） ----------

Out-Head 'E. 镜像（boot_a 矩阵 + userdata 根盘容器，ready-to-flash-kit.md 矩阵为准）'

function New-Img {
    param([string]$Name, [long]$Size, [string]$Sha, [string]$Tag, [bool]$Core)
    [PSCustomObject]@{ Name = $Name; Size = $Size; Sha = $Sha.ToLowerInvariant(); Tag = $Tag; Core = $Core }
}

$BootLen = [long]67108864
$knownImgs = @(
    (New-Img 'unixnu-boot_a-macos27-eea7872.img' $BootLen 'abda673f4ee5b33f1553fb5ff00c74c0ccf007ddcaeb33302f91dd7773252c62' 'R1 主力（首刷/迭代）' $true),
    (New-Img 'unixnu-boot_a-stage0-eea7872-f0-timeout15s.img' $BootLen 'eeb585c82f1c643b2950e4b517891bf69be70c8bfc20be268852b8e539d7cb34' 'R2-slow 菜单版（考试周首见菜单 5s 太紧时的 R2 替身）' $true),
    (New-Img 'unixnu-boot_a-stage0-eea7872-f0.img' $BootLen '711ea130886e3c19a4e1a67df31cd49d4bfd785edd55a36589ade812e4631af6' 'R2 Stage0 完整菜单' $false),
    (New-Img 'unixnu-boot_a-stage0-eea7872-f1.img' $BootLen '47a8e0dd215c1160be64f67db394c52ae43abe9697244ec3f81568372f9e9e5a' 'R3 灰度 flags=1' $false),
    (New-Img 'unixnu-boot_a-stage0-eea7872-f4.img' $BootLen 'af2ea6d04701d8345d1ef3ce5e85b4ce3f433d98a6b02477016e6dcf45919cf9' 'R4 灰度 flags=4' $false),
    (New-Img 'unixnu-boot_a-gpuaddon-9a6966a.img' $BootLen 'd02639182a36c45ee13294b7fe8edb2ff2beca8914fb706db7a9a52a6cf26b02' 'R5 GPU enablement' $false),
    (New-Img 'unixnu-boot_a-stage0-gpuaddon-9a6966a-f0.img' $BootLen 'd9d4b6a799477d61fdacfc944e8bab3c193dddcca22cab662e5d7e850da4a5d6' 'R5f0 菜单版' $false),
    (New-Img 'unixnu-boot_a-notbroot-8fe648fe.img' $BootLen '1a2029f23352d14ecd14d15139f6c2c17d9c13b3ceffb4d34de64d60331738e8' 'P2 UFS 隔离对照件' $false),
    (New-Img 'unixnu-boot_a-gpuaddonsfw-2d185e7e-mali3.img' $BootLen '48bb1542e9518a834fb592eb7af9ec10117e96632ff7707c90cb857fb67eaefa' 'R6-mali3 首刷验收件' $false),
    (New-Img 'unixnu-boot_a-stage0-gpuaddonsfw-2d185e7e-mali3-f0.img' $BootLen 'febc21721eb6242122ca650f6b666bc9e740187252c76a54db54aa22dae5b7c1' 'R6-mali3f0 菜单版' $false),
    (New-Img 'unixnu-boot_a-gpuaddonsfw-2d185e7e-mali4.img' $BootLen 'd24b5a4f9fde220f82efc070152c1cc453ee7e5d1a899c61a43c506e359501dd' 'R6-mali4 全功能件' $false),
    (New-Img 'unixnu-boot_a-stage0-gpuaddonsfw-2d185e7e-mali4-f0.img' $BootLen '8c378c842874130be45514d0eb84a7a3e5bc74754c6a692940cc2b196b8b0cc6' 'R6-mali4f0 菜单版' $false),
    (New-Img 'unixnu-boot_a-macos27-4ca4836.img' $BootLen '36737a93f8755f277e439f8feddd184bd9b45a67bd464d54256e4896d01b76e1' '旧备选 4ca4836' $false),
    (New-Img 'unixnu-boot_a-macos27-e562554.img' $BootLen '13e5566be40ec733dde95dcd514a8dca679a28345c53274ea34454c0fce8151d' '旧备选 e562554' $false),
    (New-Img 'unixnu-boot_a-macos27-e094980.img' $BootLen '2df76857881d43987911518442bc3e29ed54a54af424e9f25694396a34b09410' '旧备选 e094980' $false),
    (New-Img 'unixnu-boot_a-macos27-091.img' $BootLen '10a2961b5bbd1e159a5f2920f74e56e73aa967ddf188ad1895ea83e1740401c2' '旧备选 b3bc00f（无驱动版）' $false),
    (New-Img 'unixnu-boot_a-stage0-test.img' $BootLen '030a6bd78f9cf91c04e0e916adef43da6ded2946c8b3d54cce19785b6fac9d94' '旧菜单对照件' $false),
    (New-Img 'unixnu-boot_a-stage0-4ca4836.img' $BootLen '00b7e609ab715b84313841a4698b5e830e22916208cb7dfabbc2e97ead14a8d2' '旧菜单对照件 4ca4836' $false),
    (New-Img 'unixnu-userdata-root.img' 17466130432 '221d18c76ccd6bcc0ec9141508ef109a254783d029b04e3401993450440ccc7a' 'macOS 根盘 v1（写 GPT #85 macos，绝不写 Android userdata）' $true),
    (New-Img 'unixnu-userdata-root-v2.img' 17603493888 '35b1c581c7074c626b4b3750af93901a988425e42671f1aaeafd7fd6e13de199' 'macOS 根盘 v2（签名内核才需要）' $false)
)

$imgDir = Join-Path $Root 'images'
if (-not (Test-Path -LiteralPath $imgDir -PathType Container)) {
    Add-Res 'E镜像' 'images 目录' 'WARN' 'C:\tb375fc\images\ 不存在（镜像还没拷）' '建目录后从 /media/ep/新加卷/ 复制（见下面「该拷哪些」）'
} else {
    $files = @(Get-ChildItem -LiteralPath $imgDir -File -ErrorAction SilentlyContinue | Where-Object { $_.Extension -eq '.img' })
    $verified = 0; $bad = 0
    foreach ($f in $files) {
        $hit = $null
        foreach ($k in $knownImgs) { if ($k.Name -eq $f.Name) { $hit = $k; break } }
        if ($null -eq $hit) {
            Add-Res 'E镜像' $f.Name 'INFO' ('表外文件（' + (Format-Bytes $f.Length) + '）：不在 ready-to-flash-kit 矩阵里，来源/哈希自查') ''
            continue
        }
        if ($f.Length -ne $hit.Size) {
            Add-Res 'E镜像' ($hit.Tag + ' / ' + $f.Name) 'FAIL' ('大小 ' + $f.Length + ' B ≠ ' + $hit.Size + ' B（拷贝中断/被改）') '重新复制并重算哈希（复制后必须重新核对大小与 sha256，ready-to-flash §1.1）'
            $bad++
            continue
        }
        if ($Quick) {
            Add-Res 'E镜像' ($hit.Tag + ' / ' + $f.Name) 'PASS' ('在 + 大小一致（-Quick 未算 SHA256）') ''
            $verified++
            continue
        }
        Out-Line ('   算 SHA256：' + $f.Name + '（' + (Format-Bytes $f.Length) + '）...') 'DarkGray'
        $h = Get-SHA256Of $f.FullName
        if (Test-HashEq $h $hit.Sha) {
            Add-Res 'E镜像' ($hit.Tag + ' / ' + $f.Name) 'PASS' ('SHA256 一致（' + $h.Substring(0, 12) + '...）') ''
            $verified++
        } else {
            Add-Res 'E镜像' ($hit.Tag + ' / ' + $f.Name) 'FAIL' ('SHA256 实际 ' + $h + '，期望 ' + $hit.Sha) '重新复制（源在 /media/ep/新加卷/）；哈希不符的镜像绝不能刷'
            $bad++
        }
    }
    # 该拷哪些（推荐最小集）
    $haveNames = @($files | ForEach-Object { $_.Name })
    $missingCore = @()
    foreach ($k in $knownImgs) { if ($k.Core -and ($haveNames -notcontains $k.Name)) { $missingCore += $k } }
    if ($missingCore.Count -ge 1) {
        $hint = @()
        foreach ($m in $missingCore) { $hint += ('  cp /media/ep/新加卷/' + $m.Name + '  →  C:\tb375fc\images\' + $m.Name + '   # ' + $m.Tag) }
        Add-Res 'E镜像' '推荐最小集（R1 主力 + R2-slow 菜单版 + 根盘 v1）' 'WARN' ('还缺 ' + $missingCore.Count + ' 个：' + (($missingCore | ForEach-Object { $_.Name }) -join '、')) (($hint -join "`n") + "`n  （可选：R6-mali3/mali4 GPU 件、v2 根盘 + unixnu-userdata-root-v2.img.json；全部 18 张矩阵见 ready-to-flash-kit.md）")
    } else {
        Add-Res 'E镜像' '推荐最小集（R1 主力 + R2-slow 菜单版 + 根盘 v1）' 'PASS' '已拷齐（哈希见上）' ''
    }
    # v2 报告 json 同行
    if ($haveNames -contains 'unixnu-userdata-root-v2.img') {
        $j = Join-Path $imgDir 'unixnu-userdata-root-v2.img.json'
        if (Test-Path -LiteralPath $j -PathType Leaf) {
            Add-Res 'E镜像' 'v2 旁注报告 .json' 'PASS' $j ''
        } else {
            Add-Res 'E镜像' 'v2 旁注报告 .json' 'WARN' 'unixnu-userdata-root-v2.img 在，但同目录没有 unixnu-userdata-root-v2.img.json' '把 /media/ep/新加卷/unixnu-userdata-root-v2.img.json 一起拷来（两个文件要一起放，write-macos-partition.sh 会校验）'
        }
    }
    if (Test-Path -LiteralPath (Join-Path $imgDir 'SHA256SUMS-images.txt') -PathType Leaf) {
        Add-Res 'E镜像' 'SHA256SUMS-images.txt' 'PASS' '在场' ''
    } else {
        Add-Res 'E镜像' 'SHA256SUMS-images.txt' 'INFO' '没有（建议拷完自己写一份，op-cards §1.2）' '每行格式：<sha256> *<文件名>'
    }
}

# E+ stock 备份（Day1 之后才有；考前检查只是提醒）
$bdir = Join-Path $Root 'backup\stock-091'
$stockBoot = Join-Path $bdir 'boot_a_stock_16020091.bin'
$stockInit = Join-Path $bdir 'init_boot_a_16020091.bin'
if ((Test-Path -LiteralPath $stockBoot -PathType Leaf) -and (Test-Path -LiteralPath $stockInit -PathType Leaf)) {
    $h = Get-SHA256Of $stockBoot
    if (Test-HashEq $h 'd791c0d87b9e71143c6424f11f209bc856f28bf86ef530129f654aee5dd944f2') {
        Add-Res 'E镜像' 'stock-091 备份（boot_a/init_boot_a）' 'PASS' ($bdir + '（boot_a 哈希 d791c0d8... 一致；回退靠它）') ''
    } else {
        Add-Res 'E镜像' 'stock-091 备份（boot_a/init_boot_a）' 'FAIL' ('boot_a_stock_16020091.bin SHA256 ' + $h + ' ≠ d791c0d8...') '备份不可靠 → 重新备份（D1-5a Readback / mtkclient）；没有可靠 stock 备份绝不刷自定义 boot_a'
    }
} else {
    Add-Res 'E镜像' 'stock-091 备份（boot_a/init_boot_a）' 'WARN' ('还没有（Day1 卡 D1-5a/D1-2 做完才有）——正常，考前不碰平板') 'Day1 必做：先只读备份再动手；缺一不刷（ready-to-flash §2.1 门 G2）'
}

# ---------- F. 驱动状态（尽力而为，只 WARN） ----------

Out-Head 'F. 驱动状态（尽力而为：设备没插过时没有记录属正常，不判 FAIL）'

$devOk = $false
$devs = $null
try { $devs = Get-PnpDevice -ErrorAction Stop } catch { $devs = $null }
if ($null -ne $devs) {
    $devOk = $true
    $mtk = @($devs | Where-Object { ($_.FriendlyName -match 'PreLoader|VCOM|MediaTek') -or ($_.InstanceId -match 'VID_0E8D') })
    $abl = @($devs | Where-Object { $_.FriendlyName -match 'Android Bootloader' })
    $ud  = @($devs | Where-Object { $_.FriendlyName -match 'UsbDk' })
    if ($mtk.Count -ge 1) {
        Add-Res 'F驱动' 'MTK VCOM/PreLoader 驱动' 'PASS' ('系统里有记录：' + (($mtk | Select-Object -First 2 | ForEach-Object { $_.FriendlyName }) -join '；') + '（D1-8 还要实测 PreLoader 识别）') ''
    } else {
        Add-Res 'F驱动' 'MTK VCOM/PreLoader 驱动' 'WARN' '没有安装记录（设备没插过属正常）' '考前装好：解压并运行 rescue/tools/mtk-driver/MediaTek-SP-Driver-v5.2307.zip 里的 MediaTek SP Driver Setup.exe；装后设备管理器应显示 MediaTek PreLoader USB VCOM (Android)（op-cards §1.4）'
    }
    if ($abl.Count -ge 1) {
        Add-Res 'F驱动' 'Android Bootloader Interface（fastboot 驱动）' 'PASS' (($abl | Select-Object -First 2 | ForEach-Object { $_.FriendlyName }) -join '；') ''
    } else {
        Add-Res 'F驱动' 'Android Bootloader Interface（fastboot 驱动）' 'WARN' '没有安装记录（设备没插过属正常）' '通常 platform-tools/Windows Update 自动装；D1-8 LK 菜单 FASTBOOT 实测时若识别不到再处理'
    }
    if ($ud.Count -ge 1) {
        Add-Res 'F驱动' 'UsbDk 驱动' 'PASS' '已安装' ''
    } else {
        Add-Res 'F驱动' 'UsbDk 驱动' 'WARN' '没有安装记录' 'Windows 跑 mtkclient 才需要；双击 UsbDk_1.0.22_x64.msi 安装'
    }
}
if (-not $devOk) {
    Add-Res 'F驱动' '驱动查询' 'WARN' 'Get-PnpDevice 不可用（权限/系统差异），跳过驱动检查' '手动看设备管理器：端口 → MediaTek PreLoader USB VCOM (Android)（op-cards §1.4）'
}

# ---------- 总结 ----------

Out-Head '总结'

$fail = @($script:Results | Where-Object { $_.Status -eq 'FAIL' })
$warn = @($script:Results | Where-Object { $_.Status -eq 'WARN' })
$pass = @($script:Results | Where-Object { $_.Status -eq 'PASS' })
$info = @($script:Results | Where-Object { $_.Status -eq 'INFO' })

$colorMap = @{ PASS = 'Green'; FAIL = 'Red'; WARN = 'Yellow'; INFO = 'DarkGray' }
foreach ($r in $script:Results) {
    Out-Line ('[' + $r.Status.PadRight(4) + '] ' + $r.Cat + ' | ' + $r.Item + ' | ' + $r.Detail) $colorMap[$r.Status]
    if ($FixTips -and -not [string]::IsNullOrEmpty($r.Fix)) {
        foreach ($ln in ($r.Fix -split "`n")) { Out-Line ('         ↳ ' + $ln) 'DarkCyan' }
    }
}

Out-Line '' 'Gray'
$exitCode = 0
if ($fail.Count -eq 0) {
    Out-Line ('结论：可以开始 Day1。PASS ' + $pass.Count + ' / WARN ' + $warn.Count + ' / INFO ' + $info.Count + '（WARN 只是提醒，不挡 Day1）。') 'Green'
} else {
    $exitCode = 1
    Out-Line ('结论：还缺 ' + $fail.Count + ' 项，先补齐再上机：') 'Red'
    $i = 0
    foreach ($f in $fail) {
        $i++
        Out-Line ('  ' + $i + '. [' + $f.Cat + '] ' + $f.Item + ' —— ' + $f.Detail) 'Red'
        if (-not [string]::IsNullOrEmpty($f.Fix)) {
            foreach ($ln in ($f.Fix -split "`n")) { Out-Line ('       ↳ ' + $ln) 'DarkCyan' }
        }
    }
    Out-Line ('（另有 WARN ' + $warn.Count + ' 项是提醒不挡 Day1；PASS ' + $pass.Count + ' / INFO ' + $info.Count + '）') 'Yellow'
}
Out-Line ('用时 ' + (Get-Elapsed) + '。日志：见下。') 'DarkGray'

# 日志
$logDir = Join-Path $Root 'logs'
if (-not (Test-Path -LiteralPath $logDir -PathType Container)) { $logDir = $env:TEMP }
$logPath = Join-Path $logDir ('precheck-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '.txt')
try {
    $utf8 = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllLines($logPath, $script:Log, $utf8)
    Out-Line ('日志已写：' + $logPath) 'DarkGray'
} catch {
    Out-Line ('日志写入失败：' + $_.Exception.Message) 'DarkGray'
}

if (-not $NoPause) {
    Write-Host ''
    Read-Host '看完按回车退出'
}
exit $exitCode
