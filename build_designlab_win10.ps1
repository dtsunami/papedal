[CmdletBinding()]
param(
    [string]$RepoDir = "$PSScriptRoot\DesignLab",
    [string]$OutDir  = "C:\DesignLab",
    [switch]$CheckDriversOnly,
    [switch]$PatchLoaderOnly,
    [switch]$Launch
)

$ErrorActionPreference = "Stop"

function Write-Step([string]$Msg) {
    Write-Host "`n==> $Msg" -ForegroundColor Cyan
}

function Test-PapilioDrivers([string]$InstallDir) {
    Write-Step "Checking Windows USB / FTDI Driver State for Papilio Pro (VID_0403&PID_6010)"
    $devices = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object {
        $_.InstanceId -match 'VID_0403' -or $_.FriendlyName -match 'Papilio|FTDI|USB Serial'
    }

    if (-not $devices) {
        Write-Host "No FTDI / Papilio USB device is currently plugged in (or powered on)." -ForegroundColor Yellow
        Write-Host "  - Make sure you use a data-capable Mini-USB cable (not charge-only)."
        Write-Host "  - On Windows 10/11 x64, DO NOT install DesignLab's old 2011-2015 drivers\ftdibus.inf (unsigned)."
        Write-Host "  - Instead, let Windows Update install the WHQL-signed FTDI driver, or install FTDI CDM v2.12.36.4+ from ftdichip.com."
        return
    }

    $devices | Format-Table Status, Class, FriendlyName, Service, InstanceId -AutoSize | Out-String | Write-Host

    $winUsb = $devices | Where-Object { $_.Service -match 'WinUSB|libusb' }
    if ($winUsb) {
        Write-Host "WARNING: WinUSB/libusb is bound to an FTDI interface!" -ForegroundColor Red
        Write-Host "  DesignLab's papilio-prog.exe uses FTDI D2XX (FTDIBUS), NOT WinUSB."
        Write-Host "  In Device Manager -> Update Driver -> Browse -> Let me pick -> select 'USB Serial Converter A/B' (FTDI)."
    }

    $comPorts = $devices | Where-Object { $_.Class -eq 'Ports' }
    if ($comPorts) {
        Write-Host "Detected Serial COM Port(s):" -ForegroundColor Green
        foreach ($p in $comPorts) {
            Write-Host "  * $($p.FriendlyName)  [$($p.InstanceId)]" -ForegroundColor Green
        }
        if ($comPorts.Count -gt 1) {
            Write-Host "  TIP: Papilio Pro Channel A is JTAG and Channel B is ZPUino Serial." -ForegroundColor Yellow
            Write-Host "       Select the HIGHER-numbered COM port (Channel B) in DesignLab -> Tools -> Serial Port." -ForegroundColor Yellow
            Write-Host "       (Optional: uncheck 'Load VCP' on 'USB Serial Converter A' in Device Manager -> Properties -> Advanced.)"
        }
    } else {
        Write-Host "WARNING: FTDI USB device found, but no COM port (VCP) is active on Channel B." -ForegroundColor Yellow
        Write-Host "  In Device Manager -> Universal Serial Bus controllers -> USB Serial Converter B -> Properties -> Advanced -> check 'Load VCP'."
    }

    # Query the FTDI EEPROM bus-reported product string so we can target Channel A explicitly (-d "<desc> A")
    # when Windows enumerates USB Serial Converter B ahead of Converter A at FT_Open(0).
    $busDesc = (Get-PnpDeviceProperty -InstanceId "USB\VID_0403&PID_6010*" `
        -KeyName "DEVPKEY_Device_BusReportedDeviceDesc" -ErrorAction SilentlyContinue |
        Where-Object { $_.Data } | Select-Object -First 1).Data
    if ($busDesc) {
        Write-Host "FTDI Bus-Reported Description: '$busDesc'" -ForegroundColor Cyan
    }

    $progExe = Join-Path $InstallDir "hardware\tools\papilio\papilio_loader\bin\papilio-prog.exe"
    if (Test-Path $progExe) {
        Write-Step "Testing JTAG FPGA Detection via papilio-prog.exe"
        Push-Location (Split-Path $progExe -Parent)
        try {
            $candidates = @()
            if ($busDesc) {
                $candidates += @("$busDesc A", $busDesc)
            }
            $candidates += @("Dual RS232 A", "Papilio FPGA A", "Dual RS232-HS A", "")
            $candidates = $candidates | Select-Object -Unique

            $detected = $false
            foreach ($desc in $candidates) {
                $label = if ($desc) { "-d `"$desc`" -j" } else { "-j (default index 0)" }
                Write-Host "  Trying: papilio-prog.exe $label" -ForegroundColor Gray
                $prevEap = $ErrorActionPreference
                $ErrorActionPreference = "Continue"
                try {
                    $out = if ($desc) { & $progExe -d $desc -j 2>&1 } else { & $progExe -j 2>&1 }
                    $outText = ($out | ForEach-Object { "$_" }) -join "`n"
                    $outText = $outText.Trim()
                    if ($outText) {
                        foreach ($line in ($outText -split "`r?`n")) {
                            Write-Host "    $line"
                        }
                    }
                    if ($outText -match 'XC6SLX9|XC3S') {
                        Write-Host "  SUCCESS: FPGA detected over JTAG using $label" -ForegroundColor Green
                        if ($desc) {
                            [System.IO.File]::WriteAllText((Join-Path $InstallDir "hardware\tools\papilio\papilio_loader\jtag_desc.txt"), $desc, [System.Text.Encoding]::ASCII)
                        }
                        $detected = $true
                        break
                    }
                } finally {
                    $ErrorActionPreference = $prevEap
                }
            }

            if (-not $detected) {
                Write-Host "`nJTAG returned 'Timeout readusb' on all FTDI channels. Check these 3 hardware/driver items:" -ForegroundColor Yellow
                Write-Host "  1. POWER JUMPER / LED: Check that the Papilio Pro green Power LED is ON and the power jumper" -ForegroundColor Yellow
                Write-Host "     (between barrel jack and Mini-USB) is bridging the USB side (FT2232 enumerates on 5V VBUS even when FPGA 3.3V is OFF!)." -ForegroundColor Yellow
                Write-Host "  2. CHANNEL A VCP LOCK: In Device Manager -> Universal Serial Bus controllers -> USB Serial Converter A" -ForegroundColor Yellow
                Write-Host "     -> Properties -> Advanced -> UNCHECK 'Load VCP', click OK, then unplug and replug the USB cable." -ForegroundColor Yellow
                Write-Host "  3. MEGASEAT SHORT: If RetroCade MegaWing is misaligned by 1 pin, it can hold 3.3V or JTAG pins low; test bare Papilio Pro once." -ForegroundColor Yellow
            }
        } finally {
            Pop-Location
        }
    }
}

function Install-ModernPapilioLoader([string]$InstallDir) {
    $loaderDir = Join-Path $InstallDir "hardware\tools\papilio\papilio_loader"
    if (-not (Test-Path $loaderDir)) {
        throw "papilio_loader folder not found at: $loaderDir"
    }

    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)

    # Pure PowerShell + ftd2xx.dll AN_135 pre-reset wrapper:
    # 1) Finds the exact FT2232 Channel A description (e.g. 'Dual RS232 A' at D2XX index 1 when Windows enumerates B at index 0)
    # 2) Clears FT_SetFlowControl(FT_FLOW_NONE) + FT_SetBitMode(0,0) before papilio-prog runs (fixes 'Timeout readusb' on Win10/11)
    # 3) Programs SPI flash via papilio-prog.exe with -d "<Channel A Desc>"
    $psLoader = @'
param(
    [Parameter(Mandatory = $true)][string]$BitFile
)

$ErrorActionPreference = "Continue"
$LoaderDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$BinDir    = Join-Path $LoaderDir "bin"
$ProgExe   = Join-Path $BinDir "papilio-prog.exe"

if (-not (Test-Path $BitFile)) {
    Write-Host "ERROR: Bitfile not found: $BitFile" -ForegroundColor Red
    exit 1
}
if (-not (Test-Path $ProgExe)) {
    Write-Host "ERROR: papilio-prog.exe not found: $ProgExe" -ForegroundColor Red
    exit 1
}

$ftResetCs = @"
using System;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

public static class FtdiMpssePrep {
    [DllImport("ftd2xx.dll")] static extern uint FT_CreateDeviceInfoList(out uint numDevs);
    [DllImport("ftd2xx.dll")] static extern uint FT_GetDeviceInfoDetail(
        uint index, out uint flags, out uint type, out uint id, out uint locId,
        StringBuilder serialNumber, StringBuilder description, out IntPtr ftHandle);
    [DllImport("ftd2xx.dll")] static extern uint FT_Open(int deviceNumber, out IntPtr pHandle);
    [DllImport("ftd2xx.dll")] static extern uint FT_Close(IntPtr ftHandle);
    [DllImport("ftd2xx.dll")] static extern uint FT_ResetDevice(IntPtr ftHandle);
    [DllImport("ftd2xx.dll")] static extern uint FT_Purge(IntPtr ftHandle, uint dwMask);
    [DllImport("ftd2xx.dll")] static extern uint FT_SetUSBParameters(IntPtr ftHandle, uint inSize, uint outSize);
    [DllImport("ftd2xx.dll")] static extern uint FT_SetChars(IntPtr ftHandle, byte evCh, byte evEn, byte errCh, byte errEn);
    [DllImport("ftd2xx.dll")] static extern uint FT_SetTimeouts(IntPtr ftHandle, uint rdTimeout, uint wrTimeout);
    [DllImport("ftd2xx.dll")] static extern uint FT_SetLatencyTimer(IntPtr ftHandle, byte timer);
    [DllImport("ftd2xx.dll")] static extern uint FT_SetFlowControl(IntPtr ftHandle, ushort flow, byte xon, byte xoff);
    [DllImport("ftd2xx.dll")] static extern uint FT_SetBitMode(IntPtr ftHandle, byte mask, byte mode);
    [DllImport("ftd2xx.dll")] static extern uint FT_GetQueueStatus(IntPtr ftHandle, out uint rxBytes);
    [DllImport("ftd2xx.dll")] static extern uint FT_Write(IntPtr ftHandle, byte[] buf, uint len, out uint written);
    [DllImport("ftd2xx.dll")] static extern uint FT_Read(IntPtr ftHandle, byte[] buf, uint len, out uint read);

    public static string PrepareAndFindChannelA() {
        uint count = 0;
        uint st = FT_CreateDeviceInfoList(out count);
        Console.WriteLine("D2XX status=" + st + ", FTDI channels visible=" + count);
        if (st != 0 || count == 0) {
            Console.WriteLine("WARNING: D2XX sees 0 FTDI channels (check USB cable & MegaWing pin alignment!).");
            return "";
        }

        string fallbackA = "";
        for (uint i = 0; i < count; i++) {
            uint flags, type, id, locId;
            IntPtr dummy;
            StringBuilder sn = new StringBuilder(64);
            StringBuilder desc = new StringBuilder(64);
            if (FT_GetDeviceInfoDetail(i, out flags, out type, out id, out locId, sn, desc, out dummy) != 0)
                continue;

            string d = desc.ToString();
            string s = sn.ToString();
            Console.WriteLine(string.Format("  D2XX[{0}]: Desc='{1}' Serial='{2}' ID=0x{3:X8} Flags=0x{4:X}", i, d, s, id, flags));

            bool looksLikeA = d.EndsWith(" A", StringComparison.OrdinalIgnoreCase) ||
                              s.Equals("A", StringComparison.OrdinalIgnoreCase);
            if (looksLikeA && string.IsNullOrEmpty(fallbackA)) fallbackA = d;

            if (id != 0x04036010u && id != 0x04037BC0u) continue;
            if (!looksLikeA && count > 1) continue;

            if ((flags & 0x1) != 0) {
                Console.WriteLine("  WARNING: Channel '" + d + "' is currently held open by another process!");
            }

            IntPtr h;
            uint openSt = FT_Open((int)i, out h);
            if (openSt != 0) {
                Console.WriteLine("  FT_Open(" + i + ") returned status=" + openSt);
                continue;
            }
            bool matched = false;
            try {
                FT_ResetDevice(h);
                FT_SetUSBParameters(h, 65536, 65536);
                FT_SetChars(h, 0, 0, 0, 0);
                FT_SetTimeouts(h, 1000, 1000);
                FT_SetLatencyTimer(h, 2);
                FT_SetFlowControl(h, 0x0000, 0, 0); // clear RTS/CTS flow stall
                FT_SetBitMode(h, 0x00, 0x00);
                Thread.Sleep(50);
                FT_SetBitMode(h, 0x0B, 0x02);       // leave MPSSE mode active (do NOT reset back to 0x00 UART!)
                Thread.Sleep(50);
                FT_Purge(h, 3);

                uint wr = 0;
                FT_Write(h, new byte[] { 0xAA, 0x87 }, 2, out wr);
                Thread.Sleep(30);
                uint rx = 0;
                FT_GetQueueStatus(h, out rx);
                if (rx > 0) {
                    byte[] buf = new byte[rx];
                    uint got = 0;
                    FT_Read(h, buf, rx, out got);
                    FT_Purge(h, 3);
                    for (int k = 0; k + 1 < got; k++) {
                        if (buf[k] == 0xFA && buf[k + 1] == 0xAA) {
                            matched = true;
                            break;
                        }
                    }
                }
            } finally {
                FT_Close(h);
            }
            // Give FTDIBUS.SYS time to release the exclusive D2XX kernel handle before papilio-prog.exe opens it
            Thread.Sleep(250);
            if (matched) return d;
        }
        return fallbackA;
    }
}
"@

try {
    Add-Type -TypeDefinition $ftResetCs -Language CSharp -ErrorAction Stop
} catch {
    Write-Host "Note: D2XX helper compile warning: $($_.Exception.Message)"
}

function Prep-ChannelA {
    $d = ""
    try { $d = [FtdiMpssePrep]::PrepareAndFindChannelA() } catch { }
    if (-not $d) {
        $descFile = Join-Path $LoaderDir "jtag_desc.txt"
        if (Test-Path $descFile) { $d = (Get-Content $descFile -Raw).Trim() }
    }
    if (-not $d) { $d = "Dual RS232 A" }
    return $d
}

$chanADesc = Prep-ChannelA
Write-Host "Using FTDI JTAG Channel A: '$chanADesc'"

$origWinCwd = [System.IO.Directory]::GetCurrentDirectory()
[System.IO.Directory]::SetCurrentDirectory($BinDir)
try {
    $bscan = ""
    for ($attempt = 1; $attempt -le 3; $attempt++) {
        $jtagOut = & $ProgExe -d $chanADesc -j 2>&1
        $jtagText = ($jtagOut | ForEach-Object { "$_" }) -join "`n"
        Write-Host $jtagText

        if ($jtagText -match 'XC6SLX9')      { $bscan = (Join-Path $BinDir "bscan_spi_lx9.bit"); break }
        elseif ($jtagText -match 'XC3S500E') { $bscan = (Join-Path $BinDir "bscan_spi_xc3s500e.bit"); break }
        elseif ($jtagText -match 'XC3S250E') { $bscan = (Join-Path $BinDir "bscan_spi_xc3s250e.bit"); break }
        elseif ($jtagText -match 'XC3S100E') { $bscan = (Join-Path $BinDir "bscan_spi_xc3s100e.bit"); break }

        if ($attempt -lt 3) {
            Write-Host "Retrying JTAG detection after D2XX settle (attempt $($attempt + 1)/3)..."
            Start-Sleep -Milliseconds 350
            $chanADesc = Prep-ChannelA
        }
    }

    if (-not $bscan) {
        Write-Host "ERROR: Could not identify Papilio FPGA over JTAG on '$chanADesc'."
        exit 1
    }

    Start-Sleep -Milliseconds 250
    [void](Prep-ChannelA)
    Write-Host "Programming SPI Flash with $BitFile (bridge: $bscan)..."
    & $ProgExe -d $chanADesc -v -f $BitFile -b $bscan -sa -r
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    Start-Sleep -Milliseconds 250
    [void](Prep-ChannelA)
    Write-Host "Restarting FPGA from SPI Flash..."
    & $ProgExe -d $chanADesc -c
    exit $LASTEXITCODE
} finally {
    [System.IO.Directory]::SetCurrentDirectory($origWinCwd)
}
'@
    [System.IO.File]::WriteAllText((Join-Path $loaderDir "Papilio_Programmer.ps1"), $psLoader, $utf8NoBom)

    $batWrapper = @'
@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Papilio_Programmer.ps1" -BitFile "%~1"
exit /b %ERRORLEVEL%
'@
    $origBat = Join-Path $loaderDir "Papilio_Programmer.bat"
    if ((Test-Path $origBat) -and -not (Test-Path "$origBat.cygwin.bak")) {
        Copy-Item $origBat "$origBat.cygwin.bak" -Force
    }
    [System.IO.File]::WriteAllText($origBat, $batWrapper, [System.Text.Encoding]::ASCII)
    [System.IO.File]::WriteAllText((Join-Path $loaderDir "jtag_desc.txt"), "Dual RS232 A", [System.Text.Encoding]::ASCII)

    # Also update platform.txt erase.pattern so bootloader/erase passes -d "Dual RS232 A"
    foreach ($platRel in @("hardware\zpuino\zpu20\platform.txt", "hardware\arduino\avr\platform.txt")) {
        $platPath = Join-Path $InstallDir $platRel
        if (Test-Path $platPath) {
            $pt = [System.IO.File]::ReadAllText($platPath)
            $ptFixed = $pt -replace 'papilio-prog\.exe" -c', 'papilio-prog.exe" -d "Dual RS232 A" -c'
            if ($ptFixed -ne $pt) {
                [System.IO.File]::WriteAllText($platPath, $ptFixed, $utf8NoBom)
            }
        }
    }
    Write-Host "Installed FTDI AN_135 auto-reset Papilio_Programmer.ps1 + Papilio_Programmer.bat in $loaderDir" -ForegroundColor Green
}

if ($PatchLoaderOnly) {
    Write-Step "Patching C:\DesignLab Papilio Loader with automatic FT2232D AN_135 MPSSE reset + Channel A targeting"
    Install-ModernPapilioLoader -InstallDir $OutDir
    Test-PapilioDrivers -InstallDir $OutDir
    return
}

if ($CheckDriversOnly) {
    Test-PapilioDrivers -InstallDir $OutDir
    return
}

# 1. Validate cloned repository & submodule
$RepoDir = (Resolve-Path $RepoDir).Path
if (-not (Test-Path "$RepoDir\app\src\processing\app\Base.java")) {
    throw "DesignLab repository not found at: $RepoDir"
}

if (-not (Test-Path "$RepoDir\DesignLab_Examples\Audio_RetroCade_Synth")) {
    Write-Step "Initializing DesignLab_Examples submodule (RetroCade sketches & libraries)"
    Push-Location $RepoDir
    try {
        git submodule update --init --recursive
    } finally {
        Pop-Location
    }
}

# 2. Locate JDK 8 (needed for javac -source 1.6 -target 1.6 and lib\tools.jar, NO Apache Ant required)
Write-Step "Locating JDK 8 (Temurin / Java 1.8)"
$jdkCandidates = @()
if ($env:JAVA_HOME) { $jdkCandidates += $env:JAVA_HOME }
$jdkCandidates += Get-ChildItem "C:\Program Files\Eclipse Adoptium\jdk-8*" -Directory -ErrorAction SilentlyContinue | Select-Object -ExpandProperty FullName
$jdkCandidates += Get-ChildItem "C:\Program Files\Java\jdk1.8*" -Directory -ErrorAction SilentlyContinue | Select-Object -ExpandProperty FullName
$jdkCandidates += Get-ChildItem "C:\Program Files (x86)\Eclipse Adoptium\jdk-8*" -Directory -ErrorAction SilentlyContinue | Select-Object -ExpandProperty FullName
$jdkCandidates += Get-ChildItem "C:\Program Files (x86)\Java\jdk1.8*" -Directory -ErrorAction SilentlyContinue | Select-Object -ExpandProperty FullName

$JdkDir = $jdkCandidates | Where-Object {
    $_ -and (Test-Path (Join-Path $_ "bin\javac.exe")) -and (Test-Path (Join-Path $_ "lib\tools.jar"))
} | Select-Object -First 1

if (-not $JdkDir) {
    throw "JDK 8 (with bin\javac.exe and lib\tools.jar) not found. Install via: winget install EclipseAdoptium.Temurin.8.JDK"
}
$JavacExe = Join-Path $JdkDir "bin\javac.exe"
$JarExe   = Join-Path $JdkDir "bin\jar.exe"
$ToolsJar = Join-Path $JdkDir "lib\tools.jar"
Write-Host "Using JDK 8: $JdkDir" -ForegroundColor Green

# 3. Compile core.jar and pde.jar directly (bypasses legacy Apache Ant + unzip.exe issues)
$StageDir = Join-Path $env:TEMP "designlab_build_stage"
if (Test-Path $StageDir) { Remove-Item $StageDir -Recurse -Force }
$CoreBin = New-Item -ItemType Directory -Path "$StageDir\core_bin" -Force
$AppBin  = New-Item -ItemType Directory -Path "$StageDir\app_bin" -Force

Write-Step "Compiling Processing Core (core.jar)"
$coreSources = Get-ChildItem "$RepoDir\core\src" -Recurse -File |
    Where-Object { $_.Extension -ieq '.java' } |
    ForEach-Object { '"' + ($_.FullName -replace '\\', '/') + '"' }
$coreArgFile = "$StageDir\core_sources.txt"
[System.IO.File]::WriteAllLines($coreArgFile, $coreSources, [System.Text.Encoding]::ASCII)

& $JavacExe -source 1.6 -target 1.6 -encoding UTF-8 -nowarn -d $CoreBin.FullName "@$coreArgFile"
if ($LASTEXITCODE -ne 0) { throw "javac failed while compiling core" }

$CoreJar = "$StageDir\core.jar"
& $JarExe cf $CoreJar -C $CoreBin.FullName .
if ($LASTEXITCODE -ne 0) { throw "jar failed while packaging core.jar" }

Write-Step "Compiling DesignLab IDE (pde.jar)"
$appJars = Get-ChildItem "$RepoDir\app\lib" -Filter *.jar -File | Select-Object -ExpandProperty FullName
$cpEntries = @($CoreJar, $ToolsJar) + $appJars
$classPath = $cpEntries -join ';'

$utf8NoBom = New-Object System.Text.UTF8Encoding($false)

# Patch 1: Windows Platform.java (eliminates 32-bit JNA Advapi32/msvcrt calls that fail on 64-bit JDK / WDAC)
$PatchedWinPlatformDir = New-Item -ItemType Directory -Path "$StageDir\patched_src\processing\app\windows" -Force
$origWinPlatform = [System.IO.File]::ReadAllText("$RepoDir\app\src\processing\app\windows\Platform.java")
$safeWinPlatform = $origWinPlatform `
    -replace 'checkAssociations\(\);', '// checkAssociations(); // skipped for Win10/11 x64 & WDAC safety' `
    -replace 'checkQuickTime\(\);', '// checkQuickTime(); // skipped for Win10/11 x64 safety' `
    -replace 'static WinLibC clib = \(WinLibC\) Native\.loadLibrary\("msvcrt", WinLibC\.class\);', 'static WinLibC clib = null; // skipped 32-bit JNA load on 64-bit JDK' `
    -replace 'return clib\._putenv\(variable \+ "="\);', 'return 0;' `
    -replace '(?<!//)clib\._putenv\(', 'if (clib != null) clib._putenv(' `
    -replace 'String appDataPath =\s*Registry\.getStringValue\(REGISTRY_ROOT_KEY\.CURRENT_USER, keyPath, "AppData"\);', 'String appDataPath = System.getenv("APPDATA"); if (appDataPath == null) appDataPath = System.getProperty("user.home");' `
    -replace 'String personalPath =\s*Registry\.getStringValue\(REGISTRY_ROOT_KEY\.CURRENT_USER, keyPath, "Personal"\);', 'String personalPath = new File(System.getProperty("user.home"), "Documents").getAbsolutePath();'
$patchedPlatformPath = Join-Path $PatchedWinPlatformDir.FullName "Platform.java"
[System.IO.File]::WriteAllText($patchedPlatformPath, $safeWinPlatform, $utf8NoBom)

# Patch 2: AStyleInterface.java + Editor.java
# Upstream AStyleInterface calls System.load("lib/astylej.dll") during Editor menu creation and calls System.exit(1) when missing!
# Switch Editor Auto Format to DesignLab's built-in pure-Java AutoFormat tool and neutralize System.exit(1) in AStyleInterface.
$PatchedFormatterDir = New-Item -ItemType Directory -Path "$StageDir\patched_src\cc\arduino\packages\formatter" -Force
$origAStyle = [System.IO.File]::ReadAllText("$RepoDir\app\src\cc\arduino\packages\formatter\AStyleInterface.java")
$safeAStyle = $origAStyle -replace 'System\.exit\(1\);', '// System.exit(1); // neutralized missing astylej.dll exit'
$patchedAStylePath = Join-Path $PatchedFormatterDir.FullName "AStyleInterface.java"
[System.IO.File]::WriteAllText($patchedAStylePath, $safeAStyle, $utf8NoBom)

$PatchedAppDir = New-Item -ItemType Directory -Path "$StageDir\patched_src\processing\app" -Force
$origEditor = [System.IO.File]::ReadAllText("$RepoDir\app\src\processing\app\Editor.java")
$safeEditor = $origEditor -replace 'cc\.arduino\.packages\.formatter\.AStyle', 'processing.app.tools.AutoFormat'
$patchedEditorPath = Join-Path $PatchedAppDir.FullName "Editor.java"
[System.IO.File]::WriteAllText($patchedEditorPath, $safeEditor, $utf8NoBom)

# Patch 3: SerialPortList.java (fallback to Windows HARDWARE\DEVICEMAP\SERIALCOMM if WDAC/Smart App Control blocks unsigned .jssc temp DLL)
$safeSerialPortList = @'
package processing.app;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.util.Comparator;
import java.util.TreeSet;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import jssc.SerialNativeInterface;

public class SerialPortList {
    private static SerialNativeInterface serialInterface = null;
    private static boolean jsscFailed = false;

    static {
        try {
            serialInterface = new SerialNativeInterface();
        } catch (Throwable t) {
            jsscFailed = true;
            System.err.println("Note: jSSC native DLL unavailable (" + t.getMessage() + "); using Windows Registry COM port discovery.");
        }
    }

    private static final Comparator<String> PORT_CMP = new Comparator<String>() {
        public int compare(String a, String b) {
            if (a.startsWith("COM") && b.startsWith("COM")) {
                try {
                    return Integer.parseInt(a.substring(3)) - Integer.parseInt(b.substring(3));
                } catch (Exception e) { }
            }
            return a.compareToIgnoreCase(b);
        }
    };

    public static String[] getPortNames() {
        TreeSet<String> ports = new TreeSet<String>(PORT_CMP);
        if (!jsscFailed && serialInterface != null) {
            try {
                String[] names = serialInterface.getSerialPortNames();
                if (names != null) {
                    for (String n : names) {
                        if (n != null && n.length() > 0) ports.add(n);
                    }
                    return ports.toArray(new String[ports.size()]);
                }
            } catch (Throwable t) {
                jsscFailed = true;
            }
        }

        // Pure Windows inbox fallback via reg.exe (signed Microsoft binary, never blocked by WDAC/Smart App Control)
        try {
            Process p = Runtime.getRuntime().exec(new String[] {
                "reg.exe", "query", "HKLM\\HARDWARE\\DEVICEMAP\\SERIALCOMM"
            });
            BufferedReader br = new BufferedReader(new InputStreamReader(p.getInputStream()));
            Pattern pat = Pattern.compile("(COM\\d+)");
            String line;
            while ((line = br.readLine()) != null) {
                Matcher m = pat.matcher(line);
                while (m.find()) {
                    ports.add(m.group(1));
                }
            }
            br.close();
            p.waitFor();
        } catch (Exception e) {
            // ignore
        }
        return ports.toArray(new String[ports.size()]);
    }
}
'@
$patchedSerialListPath = Join-Path $PatchedAppDir.FullName "SerialPortList.java"
[System.IO.File]::WriteAllText($patchedSerialListPath, $safeSerialPortList, $utf8NoBom)

$appSources = Get-ChildItem "$RepoDir\app\src" -Recurse -File |
    Where-Object {
        $_.Extension -ieq '.java' -and
        $_.FullName -notlike '*\processing\app\windows\Platform.java' -and
        $_.FullName -notlike '*\cc\arduino\packages\formatter\AStyleInterface.java' -and
        $_.FullName -notlike '*\processing\app\Editor.java' -and
        $_.FullName -notlike '*\processing\app\SerialPortList.java'
    } |
    ForEach-Object { '"' + ($_.FullName -replace '\\', '/') + '"' }
$appSources += @(
    ('"' + ($patchedPlatformPath -replace '\\', '/') + '"'),
    ('"' + ($patchedAStylePath -replace '\\', '/') + '"'),
    ('"' + ($patchedEditorPath -replace '\\', '/') + '"'),
    ('"' + ($patchedSerialListPath -replace '\\', '/') + '"')
)
$appArgFile = "$StageDir\app_sources.txt"
[System.IO.File]::WriteAllLines($appArgFile, $appSources, [System.Text.Encoding]::ASCII)

& $JavacExe -source 1.6 -target 1.6 -encoding UTF-8 -nowarn -cp $classPath -d $AppBin.FullName "@$appArgFile"
if ($LASTEXITCODE -ne 0) { throw "javac failed while compiling app" }

# Copy i18n .properties resources into app_bin preserving package hierarchy
$appSrcRoot = (Resolve-Path "$RepoDir\app\src").Path.TrimEnd('\')
Get-ChildItem $appSrcRoot -Recurse -File | Where-Object { $_.Extension -ieq '.properties' } | ForEach-Object {
    $rel = $_.FullName.Substring($appSrcRoot.Length + 1)
    $dst = Join-Path $AppBin.FullName $rel
    $dstParent = Split-Path $dst -Parent
    if (-not (Test-Path $dstParent)) { New-Item -ItemType Directory -Path $dstParent -Force | Out-Null }
    Copy-Item $_.FullName $dst -Force
}

$PdeJar = "$StageDir\pde.jar"
& $JarExe cf $PdeJar -C $AppBin.FullName .
if ($LASTEXITCODE -ne 0) { throw "jar failed while packaging pde.jar" }

# 4. Assemble Windows distribution into $OutDir
Write-Step "Assembling DesignLab 1.0.8 into $OutDir"
Add-Type -AssemblyName System.IO.Compression.FileSystem

if (Test-Path $OutDir) {
    Write-Host "Stopping any running DesignLab / papilio-prog processes holding locks on $OutDir..."
    Stop-Process -Name "javaw", "java", "papilio-prog", "zpuinoprogrammer" -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 300
    Write-Host "Cleaning existing output folder: $OutDir"
    Remove-Item $OutDir -Recurse -Force
}
New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
foreach ($sub in @("lib", "hardware", "tools", "libraries", "examples", "portable\sketchbook")) {
    New-Item -ItemType Directory -Path (Join-Path $OutDir $sub) -Force | Out-Null
}

# Shared & Windows lib assets (theme, icons, preferences.txt, keywords.txt)
if (Test-Path "$RepoDir\build\shared\lib") {
    Copy-Item "$RepoDir\build\shared\lib\*" "$OutDir\lib" -Recurse -Force
}
if (Test-Path "$RepoDir\build\windows\dist\lib") {
    Copy-Item "$RepoDir\build\windows\dist\lib\*" "$OutDir\lib" -Recurse -Force
}
if (Test-Path "$RepoDir\build\shared\revisions.txt") {
    Copy-Item "$RepoDir\build\shared\revisions.txt" "$OutDir\revisions.txt" -Force
}

# Runtime JARs
Copy-Item $CoreJar "$OutDir\lib\core.jar" -Force
Copy-Item $PdeJar  "$OutDir\lib\pde.jar"  -Force
Copy-Item "$RepoDir\app\lib\*.jar" "$OutDir\lib" -Force
[System.IO.File]::WriteAllText("$OutDir\lib\version.txt", "1.0.8", [System.Text.Encoding]::ASCII)

# Unpack bundled 32-bit JRE (required for 32-bit JNA Win32 Registry handles & JSSC serial DLL)
$jreZip = "$RepoDir\build\windows\jre.zip"
if (Test-Path $jreZip) {
    Write-Step "Extracting bundled 32-bit Java runtime (jre.zip)"
    $jreTmp = "$StageDir\jre_extract"
    [System.IO.Compression.ZipFile]::ExtractToDirectory($jreZip, $jreTmp)
    $javawHit = Get-ChildItem $jreTmp -Recurse -Filter "javaw.exe" | Select-Object -First 1
    if ($javawHit) {
        $jreHome = Split-Path (Split-Path $javawHit.FullName -Parent) -Parent
        Copy-Item $jreHome "$OutDir\java" -Recurse -Force
    }
}

# Reference docs (if present)
if (Test-Path "$RepoDir\build\shared\reference.zip") {
    Write-Host "Extracting reference documentation..."
    [System.IO.Compression.ZipFile]::ExtractToDirectory("$RepoDir\build\shared\reference.zip", $OutDir)
}

# Hardware cores & bitstreams
Write-Step "Copying Papilio / ZPUino hardware definitions, FPGA bitstreams, and toolchains"
Copy-Item "$RepoDir\hardware\*" "$OutDir\hardware" -Recurse -Force

# Windows serial port enumerator & bossac
foreach ($winTool in @("listComPorts.exe", "bossac.exe")) {
    $srcTool = Join-Path "$RepoDir\build\windows" $winTool
    if (Test-Path $srcTool) {
        Copy-Item $srcTool "$OutDir\hardware\tools\$winTool" -Force
    }
}

# ZPUino GCC toolchain + zpuinoprogrammer.exe
$zpuDest = "$OutDir\hardware\tools\zpu"
if (-not (Test-Path $zpuDest)) { New-Item -ItemType Directory -Path $zpuDest -Force | Out-Null }

$zpuZip = "$RepoDir\build\windows\zpu_tools.zip"
if (Test-Path $zpuZip) {
    Write-Host "Extracting zpu_tools.zip..."
    $zpuTmp = "$StageDir\zpu_extract"
    [System.IO.Compression.ZipFile]::ExtractToDirectory($zpuZip, $zpuTmp)
    $gccHit = Get-ChildItem $zpuTmp -Recurse -Filter "zpu-elf-gcc.exe" | Select-Object -First 1
    if ($gccHit) {
        $zpuRoot = Split-Path (Split-Path $gccHit.FullName -Parent) -Parent
        Copy-Item "$zpuRoot\*" $zpuDest -Recurse -Force
    }
}
if (Test-Path "$RepoDir\build\windows\zpu-tools32\zpu") {
    Write-Host "Overlaying zpu-tools32\zpu binaries..."
    Copy-Item "$RepoDir\build\windows\zpu-tools32\zpu\*" $zpuDest -Recurse -Force
}

# Shared tools & native win32 papilio-prog.exe
if (Test-Path "$RepoDir\build\shared\tools") {
    Copy-Item "$RepoDir\build\shared\tools\*" "$OutDir\tools" -Recurse -Force
}
$papWin32 = "$RepoDir\build\shared\tools\Papilio_Loader\programmer\win32"
$papLoaderBin = "$OutDir\hardware\tools\papilio\papilio_loader\bin"
if (Test-Path $papWin32) {
    Copy-Item "$papWin32\*" $papLoaderBin -Recurse -Force
}

# 5. Patch Papilio_Programmer.bat with FTDI AN_135 MPSSE pre-reset + explicit Channel A targeting (bypasses 2011 Cygwin & Win11 flow-control stall)
Write-Step "Installing Windows 10/11 FTDI AN_135 Papilio_Programmer wrapper"
Install-ModernPapilioLoader -InstallDir $OutDir

# 6. Libraries & RetroCade Examples
Write-Step "Copying DesignLab & RetroCade libraries and examples"
if (Test-Path "$RepoDir\libraries") {
    Copy-Item "$RepoDir\libraries\*" "$OutDir\libraries" -Recurse -Force
}
if (Test-Path "$RepoDir\DesignLab_Examples\libraries") {
    Copy-Item "$RepoDir\DesignLab_Examples\libraries\*" "$OutDir\libraries" -Recurse -Force
}
Get-ChildItem "$RepoDir\DesignLab_Examples" -Force | Where-Object {
    $_.Name -notin @("libraries", ".git", ".gitignore", ".gitattributes")
} | ForEach-Object {
    Copy-Item $_.FullName (Join-Path "$OutDir\examples" $_.Name) -Recurse -Force
}

# Fix clickable sketchdir:// link in Audio_RetroCade_Synth
$rcBitSrc = "$OutDir\examples\Audio_RetroCade_Synth\circuit\RetroCade-1.1-zpuino-1.0-PapilioPro-S6LX9-RetroCade-1.1.bit"
$rcBitDst = "$OutDir\examples\Audio_RetroCade_Synth\RetroCade-1.1-zpuino-1.0-PapilioPro-S6LX9-RetroCade-1.1.bit"
if ((Test-Path $rcBitSrc) -and -not (Test-Path $rcBitDst)) {
    Copy-Item $rcBitSrc $rcBitDst -Force
}

# 7. Create Smart-App-Control-safe launchers (uses signed Temurin JDK 8 javaw.exe instead of unsigned local .exe)
Write-Step "Creating Smart App Control / WDAC-compliant launchers (signed Temurin JDK 8)"
$SignedJavaw = Join-Path $JdkDir "bin\javaw.exe"
$SignedJava  = Join-Path $JdkDir "bin\java.exe"

$launchCmd = @"
@echo off
cd /d "%~dp0"
set "JAVA_EXE=$SignedJavaw"
if not exist "%JAVA_EXE%" set "JAVA_EXE=%~dp0java\bin\javaw.exe"
start "" "%JAVA_EXE%" -Xms128m -Xmx512m "-Djava.library.path=lib;." -cp "lib\*" processing.app.Base %*
"@
[System.IO.File]::WriteAllText("$OutDir\Launch_DesignLab.cmd", $launchCmd, [System.Text.Encoding]::ASCII)

$debugCmd = @"
@echo off
cd /d "%~dp0"
set "JAVA_EXE=$SignedJava"
if not exist "%JAVA_EXE%" set "JAVA_EXE=%~dp0java\bin\java.exe"
"%JAVA_EXE%" -Xms128m -Xmx512m "-Djava.library.path=lib;." -cp "lib\*" processing.app.Base %*
"@
[System.IO.File]::WriteAllText("$OutDir\DesignLab_Debug.cmd", $debugCmd, [System.Text.Encoding]::ASCII)

# Create a Windows Shortcut (.lnk) pointing directly to signed Temurin javaw.exe
$icoPath = "$OutDir\hardware\tools\papilio\papilio_loader\bin\papilio.ico"
$wsh = New-Object -ComObject WScript.Shell
$lnk = $wsh.CreateShortcut("$OutDir\DesignLab.lnk")
$lnk.TargetPath = $SignedJavaw
$lnk.Arguments = "-Xms128m -Xmx512m `"-Djava.library.path=lib;.`" -cp `"lib\*`" processing.app.Base"
$lnk.WorkingDirectory = $OutDir
if (Test-Path $icoPath) {
    $lnk.IconLocation = "$icoPath,0"
}
$lnk.Save()

# Clean temporary staging directory
Remove-Item $StageDir -Recurse -Force -ErrorAction SilentlyContinue

# 8. Final verification summary
Write-Step "Verifying assembled DesignLab 1.0.8 installation at $OutDir"
$mustExist = @(
    "$OutDir\DesignLab.lnk",
    "$OutDir\Launch_DesignLab.cmd",
    "$OutDir\DesignLab_Debug.cmd",
    "$OutDir\lib\core.jar",
    "$OutDir\lib\pde.jar",
    "$OutDir\hardware\tools\listComPorts.exe",
    "$OutDir\hardware\tools\zpu\bin\zpu-elf-gcc.exe",
    "$OutDir\hardware\tools\zpu\bin\zpuinoprogrammer.exe",
    "$OutDir\hardware\tools\papilio\papilio_loader\bin\papilio-prog.exe",
    "$OutDir\hardware\tools\papilio\papilio_loader\Papilio_Programmer.bat",
    "$OutDir\examples\Audio_RetroCade_Synth\Audio_RetroCade_Synth.ino"
)
foreach ($f in $mustExist) {
    if (Test-Path $f) {
        Write-Host "  [OK] $f" -ForegroundColor Green
    } else {
        Write-Host "  [MISSING] $f" -ForegroundColor Red
    }
}

Test-PapilioDrivers -InstallDir $OutDir

if ($Launch) {
    Write-Step "Launching DesignLab via signed Temurin JDK ($SignedJavaw)"
    $jvmArgs = "-Xms128m -Xmx512m `"-Djava.library.path=lib;.`" -cp `"lib\*`" processing.app.Base"
    Start-Process -FilePath $SignedJavaw -ArgumentList $jvmArgs -WorkingDirectory $OutDir
}