<#
.SYNOPSIS
    CSP 插件仓库的文档一致性检查（只读，不改任何文件）。

.DESCRIPTION
    检查项：
      A 每个插件目录都有 README.md 与 CHANGELOG.md
      B 插件 README 有「## 当前状态」且写明了 x.y.z 版本
      C CHANGELOG 每个条目都是 `## x.y.z — YYYY-MM-DD`
      D CHANGELOG 最新版本 == README「当前状态」版本
      E 三个滤镜的 .rc FILEVERSION 与插件版本一致
      F 四个滤镜 README 的二级标题在模板白名单内，且顺序符合模板
      G 根 README 不写插件版本号
      H 顶层 docs/ 不写具体 RVA
      I 全仓 .md / .cpp 不残留字面 \n、TODO、FIXME
      J 插件 README 提到的 DLL 产物名能在该插件的构建脚本里找到

    退出码：0 = 全绿，1 = 有问题。

.PARAMETER Root
    仓库根目录。默认取本脚本所在目录的上一级。

.EXAMPLE
    pwsh -File tools\check_docs.ps1
#>
[CmdletBinding()]
param(
    [string]$Root
)

$ErrorActionPreference = 'Stop'

if ([string]::IsNullOrEmpty($Root)) {
    $Root = Split-Path -Parent $PSScriptRoot
}
$Root = (Resolve-Path -LiteralPath $Root).Path

$issues = New-Object System.Collections.ArrayList
$notices = New-Object System.Collections.ArrayList

function Add-Issue {
    param([string]$Where, [string]$What)
    [void]$issues.Add(("{0}: {1}" -f $Where, $What))
}

function Add-Notice {
    param([string]$What)
    [void]$notices.Add($What)
}

function Read-Text {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path)) { return $null }
    return [System.IO.File]::ReadAllText($Path, [System.Text.Encoding]::UTF8)
}

# 插件清单。
# 所有插件的 .rc 位号就是插件版本，需要校验一致。
# ColorBridge 的源码与资源在 bridge/plugin/ 下，版本头也放在那里。
$plugins = @(
    [pscustomobject]@{ Name = 'Ben3Cutout';  Rc = 'plugin/ben3_cutout.rc'; VersionHeader = 'plugin/version.h'; VersionFromRc = $true;  UseTemplate = $true  }
    [pscustomobject]@{ Name = 'ColorBridge'; Rc = 'bridge/plugin/csp_color_plugin.rc'; VersionHeader = 'bridge/plugin/version.h'; VersionFromRc = $true;  UseTemplate = $false }
    [pscustomobject]@{ Name = 'LightGrade';  Rc = 'plugin/grade.rc'; VersionHeader = 'plugin/version.h'; VersionFromRc = $true;  UseTemplate = $true  }
    [pscustomobject]@{ Name = 'LutGrade';    Rc = 'plugin/lut.rc'; VersionHeader = 'plugin/version.h'; VersionFromRc = $true;  UseTemplate = $true  }
    [pscustomobject]@{ Name = 'MixGrade';    Rc = 'plugin/mixgrade.rc'; VersionHeader = 'plugin/version.h'; VersionFromRc = $true;  UseTemplate = $true  }
)

# 插件 README 模板的章节顺序（Ben3 允许在「安装」后插「打包版」）。
$templateOrder = @(
    '当前状态'
    '功能 / 参数'
    '构建'
    '安装'
    '打包版'
    '用法'
    '实现要点'
    '已知限制'
    '自测'
    '日志'
    '文档索引'
)

$changelogEntry = '^##\s+\d+\.\d+\.\d+\s+—\s+\d{4}-\d{2}-\d{2}$'

foreach ($p in $plugins) {
    $dir = Join-Path $Root $p.Name
    if (-not (Test-Path -LiteralPath $dir)) {
        Add-Issue $p.Name '目录不存在'
        continue
    }

    $readmePath = Join-Path $dir 'README.md'
    $changelogPath = Join-Path $dir 'CHANGELOG.md'
    $readme = Read-Text $readmePath
    $changelog = Read-Text $changelogPath

    # A
    if ($null -eq $readme) { Add-Issue "$($p.Name)/README.md" '文件缺失'; continue }
    if ($null -eq $changelog) { Add-Issue "$($p.Name)/CHANGELOG.md" '文件缺失'; continue }

    $readmeLines = $readme -split "`r?`n"
    $clLines = $changelog -split "`r?`n"

    # B + 取版本
    $readmeVersion = $null
    $statusIdx = -1
    for ($i = 0; $i -lt $readmeLines.Count; $i++) {
        if ($readmeLines[$i] -match '^##\s+当前状态\s*$') { $statusIdx = $i; break }
    }
    if ($statusIdx -lt 0) {
        Add-Issue "$($p.Name)/README.md" '缺少「## 当前状态」章节'
    } else {
        for ($i = $statusIdx + 1; $i -lt $readmeLines.Count; $i++) {
            if ($readmeLines[$i] -match '^##\s') { break }
            $m = [regex]::Match($readmeLines[$i], '\*\*(\d+\.\d+\.\d+)\*\*')
            if ($m.Success) { $readmeVersion = $m.Groups[1].Value; break }
        }
        if ($null -eq $readmeVersion) {
            Add-Issue "$($p.Name)/README.md" '「当前状态」里没有 `**x.y.z**` 形式的版本'
        }
    }

    # C + 取最新版本
    $clVersion = $null
    foreach ($line in $clLines) {
        if ($line -match '^##\s') {
            if ($line -notmatch $changelogEntry) {
                Add-Issue "$($p.Name)/CHANGELOG.md" ("条目格式不是 `## x.y.z — YYYY-MM-DD`：" + $line.Trim())
            } elseif ($null -eq $clVersion) {
                $clVersion = ([regex]::Match($line, '\d+\.\d+\.\d+')).Value
            }
        }
    }
    if ($null -eq $clVersion) {
        Add-Issue "$($p.Name)/CHANGELOG.md" '没有任何版本条目'
    }

    # D
    if ($null -ne $readmeVersion -and $null -ne $clVersion -and $readmeVersion -ne $clVersion) {
        Add-Issue "$($p.Name)" ("README 版本 {0} 与 CHANGELOG 最新版本 {1} 不一致" -f $readmeVersion, $clVersion)
    }

    # E
    # .rc 现在用 version.h 的宏（LILITH_VERSION_COMMA），先解析宏再比对，
    # 并额外校验 version.h 本身与 README 一致 —— 否则「唯一来源」只是空话。
    $rcPath = Join-Path $dir $p.Rc
    $rc = Read-Text $rcPath
    if ($null -eq $rc) {
        Add-Issue "$($p.Name)/$($p.Rc)" '版本资源文件缺失'
    } else {
        $verHPath = Join-Path $dir $p.VersionHeader
        $verH = Read-Text $verHPath

        $rcVer = $null
        $rcMatch = [regex]::Match($rc, 'FILEVERSION\s+(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)')
        if ($rcMatch.Success) {
            $rcVer = '{0}.{1}.{2}' -f $rcMatch.Groups[1].Value, $rcMatch.Groups[2].Value, $rcMatch.Groups[3].Value
        } elseif ($rc -match 'FILEVERSION\s+LILITH_VERSION_COMMA') {
            if ($null -eq $verH) {
                Add-Issue "$($p.Name)/$($p.VersionHeader)" '.rc 引用 LILITH_VERSION_COMMA，但版本头不存在'
            } else {
                $comma = [regex]::Match($verH, 'LILITH_VERSION_COMMA\s+(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)')
                if ($comma.Success) {
                    $rcVer = '{0}.{1}.{2}' -f $comma.Groups[1].Value, $comma.Groups[2].Value, $comma.Groups[3].Value
                } else {
                    Add-Issue "$($p.Name)/$($p.VersionHeader)" '没有可解析的 LILITH_VERSION_COMMA'
                }
                # version.h 内部三段式与四段式必须自洽
                $short = [regex]::Match($verH, 'LILITH_VERSION_STRING\s+"(\d+\.\d+\.\d+)"')
                $long = [regex]::Match($verH, 'LILITH_VERSION_STRING4\s+"(\d+\.\d+\.\d+\.\d+)"')
                if (-not $short.Success -or -not $long.Success) {
                    Add-Issue "$($p.Name)/$($p.VersionHeader)" '缺少 LILITH_VERSION_STRING 或 LILITH_VERSION_STRING4'
                } elseif ($null -ne $rcVer) {
                    if ($short.Groups[1].Value -ne $rcVer) {
                        Add-Issue "$($p.Name)/$($p.VersionHeader)" ("LILITH_VERSION_STRING {0} 与 FILEVERSION {1} 不一致" -f $short.Groups[1].Value, $rcVer)
                    }
                    if ($long.Groups[1].Value -ne ($rcVer + '.0')) {
                        Add-Issue "$($p.Name)/$($p.VersionHeader)" ("LILITH_VERSION_STRING4 {0} 与 FILEVERSION {1}.0 不一致" -f $long.Groups[1].Value, $rcVer)
                    }
                }
            }
        } else {
            Add-Issue "$($p.Name)/$($p.Rc)" '没有 FILEVERSION（CSP 会拒绝加载）'
        }

        if ($null -ne $rcVer -and $null -ne $readmeVersion) {
            if ($p.VersionFromRc) {
                if ($rcVer -ne $readmeVersion) {
                    Add-Issue "$($p.Name)" (".rc FILEVERSION {0} 与 README 版本 {1} 不一致" -f $rcVer, $readmeVersion)
                }
            } else {
                Add-Notice ("{0}: .rc 仍是兼容资源 {1}，插件版本为 {2}（阶段 4 统一）" -f $p.Name, $rcVer, $readmeVersion)
            }
        }
    }

    # F
    if ($p.UseTemplate) {
        $headings = @()
        foreach ($line in $readmeLines) {
            $hm = [regex]::Match($line, '^##\s+(.+?)\s*$')
            if ($hm.Success) { $headings += $hm.Groups[1].Value }
        }
        $lastOrder = -1
        foreach ($h in $headings) {
            if ($h -eq '当前状态') { continue }   # 首节，允许在模板之外单独排在最前
            $idx = [array]::IndexOf($templateOrder, $h)
            if ($idx -lt 0) {
                Add-Issue "$($p.Name)/README.md" ("章节名不在模板白名单内：「{0}」" -f $h)
                continue
            }
            if ($idx -lt $lastOrder) {
                Add-Issue "$($p.Name)/README.md" ("章节顺序不符合模板：「{0}」" -f $h)
            }
            $lastOrder = $idx
        }
        foreach ($required in @('当前状态', '构建', '安装', '已知限制', '自测', '日志')) {
            if ($headings -notcontains $required) {
                Add-Issue "$($p.Name)/README.md" ("缺少必需章节：「{0}」" -f $required)
            }
        }
    }

    # J
    $buildDir = Join-Path $dir 'build'
    if (Test-Path -LiteralPath $buildDir) {
        $bats = @(Get-ChildItem -LiteralPath $buildDir -Filter '*.bat' -File -ErrorAction SilentlyContinue)
        $batText = ''
        foreach ($b in $bats) { $batText += (Read-Text $b.FullName) }
        $dlls = [regex]::Matches($readme, '([A-Za-z0-9_\-]+)\.dll')
        foreach ($m in $dlls) {
            $base = $m.Groups[1].Value
            $dllName = $base + '.dll'
            # 构建脚本可以用全名（Fe: 直接写 X.dll），也可以只写 BP_NAME=X 由共享驱动拼出来。
            $found = ($batText -match [regex]::Escape($dllName)) -or
                     ($batText -match ('BP_NAME=' + [regex]::Escape($base) + '("|\s|$)'))
            if (-not $found) {
                Add-Issue "$($p.Name)/README.md" ("提到的产物 {0} 在该插件的 build\*.bat 里找不到" -f $dllName)
            }
        }
    }
}

# G 根 README 不写插件版本号
$rootReadme = Read-Text (Join-Path $Root 'README.md')
if ($null -eq $rootReadme) {
    Add-Issue 'README.md' '文件缺失'
} else {
    $vm = [regex]::Matches($rootReadme, '\b0\.\d+\.\d+\b')
    if ($vm.Count -gt 0) {
        Add-Issue 'README.md' ('不应出现插件版本号，发现：' + (($vm | ForEach-Object { $_.Value }) -join ', '))
    }
}

# H 顶层 docs 不写具体 RVA
# 只抓 6 位以上十六进制；排除 NTSTATUS（0xC0000xxx / 0x8007xxxx）这类错误码。
$docsDir = Join-Path $Root 'docs'
if (Test-Path -LiteralPath $docsDir) {
    $topDocs = @(Get-ChildItem -LiteralPath $docsDir -Filter '*.md' -File -ErrorAction SilentlyContinue)
    foreach ($d in $topDocs) {
        $text = Read-Text $d.FullName
        $rva = [regex]::Matches($text, '0x[0-9A-Fa-f]{6,}') |
            Where-Object { $_.Value -notmatch '^0x(C0000|8007)' }
        $rva = @($rva)
        if ($rva.Count -gt 0) {
            Add-Issue ("docs/" + $d.Name) ('顶层 docs 不应出现具体 RVA，发现：' + (($rva | ForEach-Object { $_.Value }) -join ', '))
        }
    }
}

# I 残留标记
$scanExt = @('.md', '.cpp', '.h')
$skipDirs = @('.git', 'obj', 'dist', 'sdk', '__pycache__', '_design_tmp')
$allFiles = @(Get-ChildItem -LiteralPath $Root -Recurse -File -ErrorAction SilentlyContinue |
    Where-Object {
        if ($scanExt -notcontains $_.Extension.ToLowerInvariant()) { return $false }
        $rel = $_.FullName.Substring($Root.Length).TrimStart('\', '/')
        foreach ($part in ($rel -split '[\\/]')) {
            if ($skipDirs -contains $part) { return $false }
        }
        return $true
    })
foreach ($f in $allFiles) {
    $text = Read-Text $f.FullName
    if ($null -eq $text) { continue }
    $rel = $f.FullName.Substring($Root.Length).TrimStart('\', '/')
    if ($text -match 'TODO|FIXME') { Add-Issue $rel '残留 TODO / FIXME' }
    if ($f.Extension -eq '.md') {
        # 去掉行内代码（`...`）再查：规则本身会用 `\n` 举例，那是合法的。
        $stripped = [regex]::Replace($text, '`[^`]*`', '')
        if ($stripped -match '\\n') { Add-Issue $rel '正文里残留字面 \n' }
    }
}

# 输出
Write-Host ''
Write-Host ('检查根目录：' + $Root)

if ($notices.Count -gt 0) {
    Write-Host ''
    Write-Host '提示：' -ForegroundColor Yellow
    foreach ($n in $notices) { Write-Host ('  - ' + $n) -ForegroundColor Yellow }
}

if ($issues.Count -eq 0) {
    Write-Host ''
    Write-Host '全部通过。' -ForegroundColor Green
    exit 0
}

Write-Host ''
Write-Host ('发现 {0} 个问题：' -f $issues.Count) -ForegroundColor Red
foreach ($i in $issues) { Write-Host ('  - ' + $i) -ForegroundColor Red }
exit 1
