<#
.SYNOPSIS
    Deploys the forked System Informer (x64 Release) binaries and plugins to Program Files.

.DESCRIPTION
    Copies bin\Release64\SystemInformer.exe and bin\Release64\plugins\*.dll to
    C:\Program Files\SystemInformer-Fork (or a custom -Destination).
    - Automatically elevates via UAC when Administrator privileges are required to write to Program Files.
    - Stops only running instances from the target destination path before copying, then relaunches if it was running (or if -Launch is specified).
    - Optionally rebuilds SystemInformer.exe (-Build) or the full stack including thirdparty + SDK + plugins (-BuildAll).

.EXAMPLE
    .\build\deploy_fork.ps1
    Copies already-built binaries to C:\Program Files\SystemInformer-Fork.

.EXAMPLE
    .\build\deploy_fork.ps1 -Build -Launch
    Rebuilds SystemInformer.exe, deploys to Program Files, and launches it.

.EXAMPLE
    .\build\deploy_fork.ps1 -BuildAll
    Rebuilds thirdparty, SystemInformer.exe, SDK headers, and all plugins, then deploys.
#>
[CmdletBinding()]
param(
    [string]$Destination = "C:\Program Files\SystemInformer-Fork",
    [switch]$Build,
    [switch]$BuildAll,
    [switch]$Launch
)

$ErrorActionPreference = "Stop"
$Destination = $Destination.TrimEnd('\', '/')

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$SourceDir = Join-Path $RepoRoot "bin\Release64"

function Find-MsBuild {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $found = & $vswhere -latest -prerelease -products * -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
        if ($found -and (Test-Path $found)) { return $found }
    }
    $fallback = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\MSBuild.exe"
    if (Test-Path $fallback) { return $fallback }
    throw "MSBuild.exe not found. Please install Visual Studio 2022 or Build Tools."
}

function Build-PluginSdk {
    param([string]$Root)

    $sdkInc = Join-Path $Root "sdk\include\Release64"
    $sdkLib = Join-Path $Root "sdk\lib\Release64"
    New-Item -ItemType Directory -Force -Path $sdkInc, $sdkLib | Out-Null

    Copy-Item (Join-Path $Root "phlib\include\*.h") $sdkInc -Force
    Copy-Item (Join-Path $Root "kphlib\include\*.h") $sdkInc -Force
    $sistatus = Join-Path $Root "kphlib\bin\Release64\sistatus.h"
    if (Test-Path $sistatus) { Copy-Item $sistatus $sdkInc -Force }
    Copy-Item (Join-Path $Root "SystemInformer\include\phappres.h") $sdkInc -Force
    Copy-Item (Join-Path $Root "SystemInformer\sdk\phdk.h") $sdkInc -Force

    Copy-Item (Join-Path $Root "bin\Release64\SystemInformer.lib") $sdkLib -Force
    $pdb = Join-Path $Root "bin\Release64\SystemInformer.pdb"
    if (Test-Path $pdb) { Copy-Item $pdb $sdkLib -Force }

    $resContent = [System.IO.File]::ReadAllText((Join-Path $Root "SystemInformer\resource.h"))
    $resContent = [System.Text.RegularExpressions.Regex]::Replace(
        $resContent,
        '#define ID',
        '#define PHAPP_ID',
        [System.Text.RegularExpressions.RegexOptions]::IgnoreCase
    )
    [System.IO.File]::WriteAllText((Join-Path $sdkInc "phappresource.h"), $resContent, (New-Object System.Text.UTF8Encoding($false)))

    $files = @(
        "phapp.h","appsup.h","phfwddef.h","phsettings.h","procprv.h","srvprv.h","netprv.h","modprv.h",
        "thrdprv.h","hndlprv.h","memprv.h","devprv.h","phuisup.h","colmgr.h","proctree.h","srvlist.h",
        "netlist.h","thrdlist.h","modlist.h","hndllist.h","memlist.h","extmgr.h","mainwnd.h","notifico.h",
        "phplug.h","actions.h","procprp.h","procprpp.h","phsvccl.h","sysinfo.h","procgrp.h","miniinfo.h","hndlmenu.h"
    )
    $map = @{}
    foreach ($f in $files) {
        $lines = [System.IO.File]::ReadAllLines((Join-Path $Root "SystemInformer\include\$f"))
        $map[$f.ToLowerInvariant()] = [PSCustomObject]@{
            Name  = $f
            Lines = $lines
            Deps  = [System.Collections.Generic.List[object]]::new()
        }
    }
    foreach ($f in $files) {
        $h = $map[$f.ToLowerInvariant()]
        $filtered = [System.Collections.Generic.List[string]]::new()
        $seenDeps = [System.Collections.Generic.HashSet[string]]::new()
        foreach ($line in $h.Lines) {
            $t = $line.Trim()
            if ($t.StartsWith("#include <", [StringComparison]::OrdinalIgnoreCase) -and $t.EndsWith(">")) {
                $depName = $t.Substring(10, $t.Length - 11).ToLowerInvariant()
                if ($map.ContainsKey($depName)) {
                    if ($seenDeps.Add($depName)) { $h.Deps.Add($map[$depName]) }
                    continue
                }
            }
            $filtered.Add($line)
        }
        $h.Lines = $filtered
    }

    $ordered = [System.Collections.Generic.List[object]]::new()
    $done = [System.Collections.Generic.HashSet[string]]::new()
    function Visit-Header($node) {
        $k = $node.Name.ToLowerInvariant()
        if (-not $done.Add($k)) { return }
        foreach ($d in $node.Deps) { Visit-Header $d }
        $ordered.Add($node)
    }
    foreach ($f in $files) { Visit-Header $map[$f.ToLowerInvariant()] }

    $sb = [System.Text.StringBuilder]::new(262144)
    [void]$sb.Append("/*`r`n * Copyright (c) Winsider Seminars & Solutions, Inc.  All rights reserved.`r`n *`r`n * This file is part of System Informer.`r`n *`r`n */`r`n`r`n")
    [void]$sb.Append("#ifndef _PH_PHAPPPUB_H`r`n#define _PH_PHAPPPUB_H`r`n`r`n// This file was automatically generated. Do not edit.`r`n`r`n#ifdef __cplusplus`r`nextern `"C`" {`r`n#endif`r`n")

    foreach ($h in $ordered) {
        $outLines = [System.Collections.Generic.List[string]]::new()
        $active = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
        $blank = $false
        foreach ($line in $h.Lines) {
            $t = $line.Trim()
            if ($t.Length -eq 0) { $blank = $true; continue }
            if ($t.StartsWith("// begin_", [StringComparison]::OrdinalIgnoreCase)) {
                [void]$active.Add($t.Substring(9))
            } elseif ($t.StartsWith("// end_", [StringComparison]::OrdinalIgnoreCase)) {
                [void]$active.Remove($t.Substring(7))
            } else {
                $inBlock = $active.Contains("phapppub")
                $inLine = $false
                if (-not $inBlock) {
                    $idx = $t.LastIndexOf("// phapppub", [StringComparison]::OrdinalIgnoreCase)
                    if ($idx -ge 0) {
                        $part = $t.Substring($idx).Trim()
                        if ($part -match '^[A-Za-z0-9 /]+$') { $inLine = $true }
                    }
                }
                if ($inBlock -or $inLine) {
                    if ($blank -and $outLines.Count -gt 0) { $outLines.Add("") }
                    $outLines.Add($line)
                    $blank = $false
                }
            }
        }
        $stem = [System.IO.Path]::GetFileNameWithoutExtension($h.Name)
        [void]$sb.Append("`r`n//`r`n// $stem`r`n//`r`n`r`n")
        foreach ($ol in $outLines) { [void]$sb.AppendLine($ol) }
    }
    [void]$sb.Append("`r`n#ifdef __cplusplus`r`n}`r`n#endif`r`n`r`n#endif`r`n")
    [System.IO.File]::WriteAllText((Join-Path $sdkInc "phapppub.h"), $sb.ToString(), (New-Object System.Text.UTF8Encoding($false)))
}

# Step 1: Optional build (runs before elevation so build artifacts keep normal user ownership)
if ($Build -or $BuildAll) {
    $msbuild = Find-MsBuild
    Push-Location $RepoRoot
    try {
        if ($BuildAll -or -not (Test-Path (Join-Path $RepoRoot "tools\thirdparty\bin\Release64\thirdparty.lib"))) {
            Write-Host "[1/3] Building thirdparty.sln (Release|x64)..." -ForegroundColor Cyan
            & $msbuild "tools\thirdparty\thirdparty.sln" /p:Configuration=Release /p:Platform=x64 /p:SpectreMitigation=false /m /v:minimal
            if ($LASTEXITCODE -ne 0) { throw "thirdparty.sln build failed (exit $LASTEXITCODE)." }
        }

        Write-Host "[2/3] Building SystemInformer.sln (Release|x64)..." -ForegroundColor Cyan
        & $msbuild "SystemInformer.sln" /t:SystemInformer /p:Configuration=Release /p:Platform=x64 /p:SpectreMitigation=false /p:PreBuildEventUseInBuild=false /p:PostBuildEventUseInBuild=false /m /v:minimal
        if ($LASTEXITCODE -ne 0) { throw "SystemInformer.sln build failed (exit $LASTEXITCODE)." }

        if ($BuildAll) {
            Write-Host "[3/3] Generating SDK headers and building Plugins.sln (Release|x64)..." -ForegroundColor Cyan
            Build-PluginSdk -Root $RepoRoot
            & $msbuild "plugins\Plugins.sln" /p:Configuration=Release /p:Platform=x64 /p:SpectreMitigation=false /p:PreBuildEventUseInBuild=false /p:PostBuildEventUseInBuild=false /m /v:minimal
            if ($LASTEXITCODE -ne 0) { throw "Plugins.sln build failed (exit $LASTEXITCODE)." }
        }
    } finally {
        Pop-Location
    }
}

$sourceExe = Join-Path $SourceDir "SystemInformer.exe"
if (-not (Test-Path $sourceExe)) {
    throw "Built binary not found: $sourceExe. Run with -BuildAll first."
}

# Step 2: Elevate if needed to write to Destination (e.g. C:\Program Files\...)
$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    Write-Host "Administrator privileges are required to copy to '$Destination'. Elevating via UAC..." -ForegroundColor Yellow
    $argList = @(
        "-NoProfile",
        "-ExecutionPolicy", "Bypass",
        "-File", "`"$PSCommandPath`"",
        "-Destination", "`"$Destination`""
    )
    if ($Launch) { $argList += "-Launch" }
    $proc = Start-Process -FilePath "powershell.exe" -ArgumentList $argList -Verb RunAs -Wait -PassThru
    exit $proc.ExitCode
}

# Step 3: Stop any running instance from the exact Destination path only
$targetExe = Join-Path $Destination "SystemInformer.exe"
$wasRunning = $false
$running = Get-Process -Name "SystemInformer" -ErrorAction SilentlyContinue | Where-Object {
    $_.Path -and ($_.Path -ieq $targetExe)
}
if ($running) {
    $wasRunning = $true
    foreach ($p in $running) {
        Write-Host "Stopping running instance from destination (PID=$($p.Id))..." -ForegroundColor Yellow
        Stop-Process -Id $p.Id -Force
        Wait-Process -Id $p.Id -Timeout 5 -ErrorAction SilentlyContinue
    }
    Start-Sleep -Milliseconds 200
}

# Step 4: Copy binaries and plugins
$destPlugins = Join-Path $Destination "plugins"
New-Item -ItemType Directory -Force -Path $Destination, $destPlugins | Out-Null

Copy-Item $sourceExe $Destination -Force
$sourcePlugins = Join-Path $SourceDir "plugins"
$pluginCount = 0
if (Test-Path $sourcePlugins) {
    $dlls = Get-ChildItem -Path $sourcePlugins -Filter "*.dll" | Where-Object {
        $_.Name -ine "OnlineChecks.dll" -and $_.Name -ine "Updater.dll"
    }
    foreach ($dll in $dlls) {
        Copy-Item $dll.FullName $destPlugins -Force
        $pluginCount++
    }
}

# Ensure removed telemetry plugins do not linger at the destination
foreach ($blocked in @("OnlineChecks.dll", "Updater.dll")) {
    $blockedPath = Join-Path $destPlugins $blocked
    if (Test-Path $blockedPath) {
        Remove-Item $blockedPath -Force
    }
}

Write-Host "Deployed SystemInformer.exe and $pluginCount plugin(s) to '$Destination'." -ForegroundColor Green

if ($Launch -or $wasRunning) {
    Write-Host "Launching '$targetExe'..." -ForegroundColor Cyan
    Start-Process -FilePath $targetExe
}
