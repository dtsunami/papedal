[CmdletBinding()]
param(
    [Parameter(Position = 0)]
    [ValidateSet("status", "unlock", "flash-circuit", "build", "upload", "monitor")]
    [string]$Action = "status",

    [Parameter(Position = 1)]
    [string]$Sketch = "$PSScriptRoot\sketches\hello_retrocade",

    [string]$Port = "",
    [int]$Baud = 115200,
    [string]$Circuit = "retrocade",
    [string]$ToolchainRoot = "C:\DesignLab",
    [switch]$ToFlash,
    [switch]$Clean
)

$ErrorActionPreference = "Stop"

function Write-Info([string]$Msg) { Write-Host "==> $Msg" -ForegroundColor Cyan }
function Write-Ok([string]$Msg)   { Write-Host "  [OK] $Msg" -ForegroundColor Green }
function Write-Warn([string]$Msg) { Write-Host "  [!] $Msg" -ForegroundColor Yellow }

function Stop-HungProcesses {
    Write-Info "Stopping any hung DesignLab Java / papilio-prog / zpuinoprogrammer processes"
    foreach ($p in @("javaw", "java", "papilio-prog", "zpuinoprogrammer")) {
        $running = Get-Process -Name $p -ErrorAction SilentlyContinue
        if ($running) {
            $running | Stop-Process -Force -ErrorAction SilentlyContinue
            Write-Ok "Terminated hung process: $p"
        }
    }
}

function Get-PapilioComPort([string]$Requested) {
    if ($Requested) { return $Requested }
    $ftdiPorts = Get-PnpDevice -PresentOnly -Class Ports -ErrorAction SilentlyContinue | Where-Object {
        $_.InstanceId -match 'VID_0403'
    }
    if ($ftdiPorts) {
        # Pick highest COM number (Channel B on dual FT2232)
        $nums = @()
        foreach ($fp in $ftdiPorts) {
            if ($fp.FriendlyName -match '\((COM\d+)\)') {
                $nums += [PSCustomObject]@{
                    Port = $Matches[1]
                    Num  = [int]($Matches[1].Substring(3))
                }
            }
        }
        if ($nums.Count -gt 0) {
            return ($nums | Sort-Object Num | Select-Object -Last 1).Port
        }
    }
    return "COM5"
}

function Invoke-FtdiChannelAPrep {
    $cs = @'
using System;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

public static class PapilioD2xxPrep {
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

    public static string ResetAndFindChannelA() {
        uint count = 0;
        if (FT_CreateDeviceInfoList(out count) != 0 || count == 0) return "";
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
            bool isA = d.EndsWith(" A", StringComparison.OrdinalIgnoreCase) || s.Equals("A", StringComparison.OrdinalIgnoreCase);
            if (isA && string.IsNullOrEmpty(fallbackA)) fallbackA = d;
            if (id != 0x04036010u && id != 0x04037BC0u) continue;
            if (!isA && count > 1) continue;

            IntPtr h;
            if (FT_Open((int)i, out h) != 0) continue;
            bool alive = false;
            try {
                FT_ResetDevice(h);
                FT_SetUSBParameters(h, 65536, 65536);
                FT_SetChars(h, 0, 0, 0, 0);
                FT_SetTimeouts(h, 1000, 1000);
                FT_SetLatencyTimer(h, 2);
                FT_SetFlowControl(h, 0x0000, 0, 0);
                FT_SetBitMode(h, 0x00, 0x00);
                Thread.Sleep(40);
                FT_SetBitMode(h, 0x0B, 0x02);
                Thread.Sleep(40);
                FT_Purge(h, 3);

                uint wr = 0;
                FT_Write(h, new byte[] { 0xAA, 0x87 }, 2, out wr);
                Thread.Sleep(25);
                uint rx = 0;
                FT_GetQueueStatus(h, out rx);
                if (rx > 0) {
                    byte[] buf = new byte[rx];
                    uint got = 0;
                    FT_Read(h, buf, rx, out got);
                    FT_Purge(h, 3);
                    for (int k = 0; k + 1 < got; k++) {
                        if (buf[k] == 0xFA && buf[k + 1] == 0xAA) { alive = true; break; }
                    }
                }
            } finally {
                FT_Close(h);
            }
            Thread.Sleep(250);
            if (alive) return d;
        }
        return fallbackA;
    }
}
'@
    try { Add-Type -TypeDefinition $cs -Language CSharp -ErrorAction SilentlyContinue } catch {}
    $d = ""
    try { $d = [PapilioD2xxPrep]::ResetAndFindChannelA() } catch {}
    if (-not $d) { $d = "Dual RS232 A" }
    return $d
}

function Build-ZpuinoSketch([string]$SketchTarget) {
    $ZpuBin = Join-Path $ToolchainRoot "hardware\tools\zpu\bin"
    if (-not (Test-Path "$ZpuBin\zpu-elf-g++.exe")) {
        $altZpu = Join-Path $PSScriptRoot "DesignLab\build\windows\zpu-tools32\zpu\bin"
        if (Test-Path "$altZpu\zpu-elf-g++.exe") { $ZpuBin = $altZpu }
    }
    if (-not (Test-Path "$ZpuBin\zpu-elf-g++.exe")) {
        throw "ZPUino compiler not found at $ZpuBin."
    }

    # Ensure zpu-elf\bin sub-tools use the Smart-App-Control-allowed binaries from zpu\bin
    $ZpuSubBin = Join-Path (Split-Path $ZpuBin -Parent) "zpu-elf\bin"
    if (Test-Path $ZpuSubBin) {
        foreach ($pair in @(
            @("zpu-elf-as.exe", "as.exe"),
            @("zpu-elf-ar.exe", "ar.exe"),
            @("zpu-elf-ld.exe", "ld.exe"),
            @("zpu-elf-nm.exe", "nm.exe"),
            @("zpu-elf-ranlib.exe", "ranlib.exe"),
            @("zpu-elf-strip.exe", "strip.exe"),
            @("zpu-elf-gcc.exe", "gcc.exe"),
            @("zpu-elf-g++.exe", "g++.exe"),
            @("zpu-elf-c++.exe", "c++.exe")
        )) {
            $srcExe = Join-Path $ZpuBin $pair[0]
            $dstExe = Join-Path $ZpuSubBin $pair[1]
            if ((Test-Path $srcExe) -and (Test-Path $dstExe)) {
                if ((Get-Item $srcExe).Length -ne (Get-Item $dstExe).Length -or
                    (Get-FileHash $srcExe).Hash -ne (Get-FileHash $dstExe).Hash) {
                    Copy-Item $srcExe $dstExe -Force
                }
            }
        }
    }

    $CoreDir = Join-Path $ToolchainRoot "hardware\zpuino\zpu20\cores\zpuino"
    if (-not (Test-Path "$CoreDir\Arduino.h")) {
        $CoreDir = Join-Path $PSScriptRoot "DesignLab-DesignLab_1.0.8\hardware\zpuino\zpu20\cores\zpuino"
    }

    if (Test-Path $SketchTarget -PathType Leaf) {
        $SketchDir = Split-Path (Resolve-Path $SketchTarget).Path -Parent
    } elseif (Test-Path $SketchTarget -PathType Container) {
        $SketchDir = (Resolve-Path $SketchTarget).Path
    } else {
        throw "Sketch path not found: $SketchTarget"
    }

    $SketchName = Split-Path $SketchDir -Leaf
    $BuildRoot  = Join-Path $PSScriptRoot ".build"
    $CoreCache  = Join-Path $BuildRoot "core_papilio_pro"
    $SketchOut  = Join-Path $BuildRoot $SketchName

    if ($Clean) {
        if (Test-Path $BuildRoot) { Remove-Item $BuildRoot -Recurse -Force }
    }
    foreach ($d in @($BuildRoot, $CoreCache, $SketchOut)) {
        if (-not (Test-Path $d)) { New-Item -ItemType Directory -Path $d -Force | Out-Null }
    }

    $Gcc     = "$ZpuBin\zpu-elf-gcc.exe"
    $Gpp     = "$ZpuBin\zpu-elf-g++.exe"
    $Ar      = "$ZpuBin\zpu-elf-ar.exe"
    $ObjCopy = "$ZpuBin\zpu-elf-objcopy.exe"
    $SizeExe = "$ZpuBin\zpu-elf-size.exe"
    $MkSfs   = "$ZpuBin\mksmallfs.exe"

    $BoardFlags = @("-D__ZPUINO_PAPILIO_PRO__", "-DBOARD_ID=0xB4041700", "-DBOARD_MEMORYSIZE=0x800000", "-DF_CPU=96000000L", "-DARDUINO=158")
    $BaseFlags  = @(
        "-c", "-DZPU", "-DZPUINO_ACCEL", "-Wall", "-O2",
        "-fno-reorder-blocks", "-fno-reorder-blocks-and-partition",
        "-fno-prefetch-loop-arrays", "-fno-gcse",
        "-ffunction-sections", "-fdata-sections", "-nostartfiles",
        "-mmult", "-mdiv", "-mno-callpcrel", "-mno-pushspadd", "-mno-poppcrel"
    ) + $BoardFlags

    # 1. Build & cache ZPUino core.a once (instant subsequent builds!)
    $CoreArchive = Join-Path $CoreCache "core.a"
    if (-not (Test-Path $CoreArchive)) {
        Write-Info "Compiling ZPUino Papilio Pro core (cached once in .build\core_papilio_pro)"
        $coreFiles = Get-ChildItem $CoreDir -File | Where-Object { $_.Extension -in @(".S", ".s", ".c", ".cpp") }
        foreach ($cf in $coreFiles) {
            $obj = Join-Path $CoreCache ($cf.Name + ".o")
            if ($cf.Extension -ieq ".cpp") {
                & $Gpp @BaseFlags -fno-exceptions -fno-rtti "-I$CoreDir" $cf.FullName -o $obj
            } elseif ($cf.Extension -in @(".S", ".s")) {
                & $Gcc -DASSEMBLY @BaseFlags "-I$CoreDir" $cf.FullName -o $obj
            } else {
                & $Gcc @BaseFlags "-I$CoreDir" $cf.FullName -o $obj
            }
            if ($LASTEXITCODE -ne 0) { throw "Core compile failed on $($cf.Name)" }
            & $Ar rcs $CoreArchive $obj
            if ($LASTEXITCODE -ne 0) { throw "Core archive failed on $($cf.Name)" }
        }
    }

    # 2. Prepare sketch sources (.ino -> generated .cpp if needed, plus any .cpp/.c in sketch folder)
    $inoFiles = @(Get-ChildItem $SketchDir -Filter *.ino -File | Sort-Object Name)
    $sketchCppFiles = @(Get-ChildItem $SketchDir -File | Where-Object { $_.Extension -in @(".cpp", ".c") })

    $scanText = ""
    foreach ($f in ($inoFiles + $sketchCppFiles + @(Get-ChildItem $SketchDir -Filter *.h -File))) {
        $scanText += "`n" + [System.IO.File]::ReadAllText($f.FullName)
    }

    $generatedInoCpp = $null
    if ($inoFiles.Count -gt 0) {
        $generatedInoCpp = Join-Path $SketchOut ($SketchName + "_ino.cpp")
        $rawIno = ""
        foreach ($ino in $inoFiles) {
            $rawIno += [System.IO.File]::ReadAllText($ino.FullName) + "`n"
        }

        # Auto-generate forward prototypes for top-level functions in .ino files (standard Arduino behavior)
        $stripped = [regex]::Replace($rawIno, '(?s)/\*.*?\*/', '')
        $stripped = [regex]::Replace($stripped, '(?m)//.*$', '')
        $fnMatches = [regex]::Matches($stripped, '(?m)^([A-Za-z_][\w\s\*&]+?)\s+([A-Za-z_]\w*)\s*\(([^;\)]*)\)\s*\{')
        $protos = @()
        foreach ($m in $fnMatches) {
            $ret  = $m.Groups[1].Value.Trim()
            $name = $m.Groups[2].Value.Trim()
            $args = $m.Groups[3].Value.Trim()
            if ($name -notin @("setup", "loop", "if", "for", "while", "switch", "catch") -and $ret -notmatch '\b(class|struct|enum|namespace)\b') {
                $protos += "$ret $name($args);"
            }
        }
        $protoBlock = if ($protos.Count -gt 0) { ($protos | Select-Object -Unique) -join "`n" } else { "" }

        # Insert prototypes right after the last #include so custom typedefs (like byte) are in scope
        $incAll = [regex]::Matches($rawIno, '(?m)^\s*#include\s*[<"][^>"]+[>"].*$')
        if ($incAll.Count -gt 0 -and $protoBlock) {
            $lastInc = $incAll[$incAll.Count - 1]
            $splitPos = $lastInc.Index + $lastInc.Length
            $combined = "#include <Arduino.h>`n" + $rawIno.Substring(0, $splitPos) + "`n" + $protoBlock + "`n" + $rawIno.Substring($splitPos)
        } else {
            $combined = "#include <Arduino.h>`n$protoBlock`n$rawIno"
        }

        $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
        [System.IO.File]::WriteAllText($generatedInoCpp, $combined, $utf8NoBom)
    }

    # 3. Auto-discover included libraries (ZPUino architecture-specific libraries override generic AVR libraries!)
    $libRoots = @(
        (Join-Path $ToolchainRoot "hardware\zpuino\zpu20\libraries"),
        (Join-Path $ToolchainRoot "hardware\zpuino\libraries"),
        (Join-Path $PSScriptRoot "DesignLab-DesignLab_1.0.8\hardware\zpuino\zpu20\libraries"),
        (Join-Path $PSScriptRoot "DesignLab-DesignLab_1.0.8\hardware\zpuino\libraries"),
        (Join-Path $ToolchainRoot "libraries"),
        (Join-Path $PSScriptRoot "DesignLab\DesignLab_Examples\libraries")
    ) | Where-Object { Test-Path $_ }

    $incMatches = [regex]::Matches($scanText, '(?m)^\s*#include\s*[<"]([^>"]+\.h)[>"]')
    $wantedHeaders = @($incMatches | ForEach-Object { Split-Path $_.Groups[1].Value -Leaf } | Select-Object -Unique)

    $selectedLibs = [ordered]@{}
    $queue = New-Object System.Collections.Queue
    foreach ($h in $wantedHeaders) { $queue.Enqueue($h) }

    while ($queue.Count -gt 0) {
        $hdr = $queue.Dequeue()
        if (Test-Path (Join-Path $CoreDir $hdr)) { continue }
        if (Test-Path (Join-Path $SketchDir $hdr)) { continue }

        foreach ($lr in $libRoots) {
            $foundDir = $null
            foreach ($cand in (Get-ChildItem $lr -Directory)) {
                if (Test-Path (Join-Path $cand.FullName $hdr)) {
                    $foundDir = $cand.FullName; break
                }
                if (Test-Path (Join-Path $cand.FullName "src\$hdr")) {
                    $foundDir = Join-Path $cand.FullName "src"; break
                }
            }
            if ($foundDir) {
                if (-not $selectedLibs.Contains($foundDir)) {
                    $selectedLibs[$foundDir] = $true
                    # Scan newly added library for transitive #includes (e.g. YMPlayer -> YM2149, SD -> SPI)
                    foreach ($lf in (Get-ChildItem $foundDir -File | Where-Object { $_.Extension -in @(".h", ".cpp", ".c") })) {
                        $lt = [System.IO.File]::ReadAllText($lf.FullName)
                        foreach ($m in [regex]::Matches($lt, '(?m)^\s*#include\s*[<"]([^>"]+\.h)[>"]')) {
                            $queue.Enqueue((Split-Path $m.Groups[1].Value -Leaf))
                        }
                    }
                }
                break
            }
        }
    }

    $includeArgs = @("-I$CoreDir", "-I$SketchDir")
    foreach ($ld in $selectedLibs.Keys) {
        $includeArgs += "-I$ld"
        if (Test-Path (Join-Path $ld "utility")) {
            $includeArgs += "-I$(Join-Path $ld 'utility')"
        }
    }

    # 4. Compile libraries & sketch
    Write-Info "Building sketch '$SketchName'"
    $allObjects = @()

    foreach ($ld in $selectedLibs.Keys) {
        $libName = Split-Path $ld -Leaf
        $libOut = Join-Path $SketchOut "lib_$libName"
        if (-not (Test-Path $libOut)) { New-Item -ItemType Directory -Path $libOut -Force | Out-Null }
        $libSrcs = @(Get-ChildItem $ld -File | Where-Object { $_.Extension -in @(".c", ".cpp", ".S") })
        if (Test-Path (Join-Path $ld "utility")) {
            $libSrcs += @(Get-ChildItem (Join-Path $ld "utility") -File | Where-Object { $_.Extension -in @(".c", ".cpp", ".S") })
        }
        foreach ($ls in $libSrcs) {
            $obj = Join-Path $libOut ($ls.Name + ".o")
            if ((-not (Test-Path $obj)) -or ($ls.LastWriteTimeUtc -gt (Get-Item $obj).LastWriteTimeUtc)) {
                if ($ls.Extension -ieq ".cpp") {
                    & $Gpp @BaseFlags -fno-exceptions -fno-rtti @includeArgs $ls.FullName -o $obj
                } elseif ($ls.Extension -ieq ".S") {
                    & $Gcc -DASSEMBLY @BaseFlags @includeArgs $ls.FullName -o $obj
                } else {
                    & $Gcc @BaseFlags @includeArgs $ls.FullName -o $obj
                }
                if ($LASTEXITCODE -ne 0) { throw "Failed compiling library file: $($ls.FullName)" }
            }
            $allObjects += $obj
        }
    }

    $toCompile = @()
    if ($generatedInoCpp) { $toCompile += (Get-Item $generatedInoCpp) }
    $toCompile += $sketchCppFiles

    if ($toCompile.Count -eq 0) {
        throw "No .cpp, .c, or .ino files found in $SketchDir"
    }

    foreach ($sf in $toCompile) {
        $obj = Join-Path $SketchOut ($sf.Name + ".o")
        if ($sf.Extension -ieq ".c") {
            & $Gcc @BaseFlags @includeArgs $sf.FullName -o $obj
        } else {
            & $Gpp @BaseFlags -fno-exceptions -fno-rtti @includeArgs $sf.FullName -o $obj
        }
        if ($LASTEXITCODE -ne 0) { throw "Failed compiling sketch file: $($sf.FullName)" }
        $allObjects += $obj
    }

    # 5. Link ELF & convert to .bin
    $ElfPath = Join-Path $SketchOut "$SketchName.elf"
    $BinPath = Join-Path $SketchOut "$SketchName.bin"
    $MapPath = Join-Path $SketchOut "$SketchName.map"

    $linkArgs = @(
        "-O2", "-nostartfiles",
        "-Wl,-T", "-Wl,$CoreDir/zpuino.lds",
        "-Wl,--relax", "-Wl,--gc-sections",
        "-Wl,-Map,$MapPath", "--cref",
        "-o", $ElfPath,
        "-L$SketchOut", "-lm",
        "-Wl,--warn-common", "-Wl,--warn-section-align",
        "-Wl,--whole-archive"
    ) + $allObjects + @($CoreArchive, "-Wl,--no-whole-archive")

    & $Gpp @linkArgs
    if ($LASTEXITCODE -ne 0) { throw "Linking failed for $SketchName" }

    # Convert ELF32 to raw binary (falls back to native ELF32 PT_LOAD/SHF_ALLOC extractor if Smart App Control blocks zpu-elf-objcopy.exe)
    $objcopyOk = $false
    try {
        & $ObjCopy -O binary $ElfPath $BinPath 2>$null
        if ($LASTEXITCODE -eq 0 -and (Test-Path $BinPath)) { $objcopyOk = $true }
    } catch {
        $objcopyOk = $false
    }

    if (-not $objcopyOk) {
        $elfBytes = [System.IO.File]::ReadAllBytes($ElfPath)
        if ($elfBytes.Length -lt 52 -or $elfBytes[0] -ne 0x7F -or $elfBytes[1] -ne 0x45 -or $elfBytes[2] -ne 0x4C -or $elfBytes[3] -ne 0x46) {
            throw "Invalid ELF header in $ElfPath"
        }
        $isBE = ($elfBytes[5] -eq 2)
        $u16 = { param([int]$o) if ($isBE) { ([int]$elfBytes[$o] -shl 8) -bor $elfBytes[$o+1] } else { [int]$elfBytes[$o] -bor ([int]$elfBytes[$o+1] -shl 8) } }
        $u32 = { param([int]$o) if ($isBE) { ([uint32]$elfBytes[$o] -shl 24) -bor ([uint32]$elfBytes[$o+1] -shl 16) -bor ([uint32]$elfBytes[$o+2] -shl 8) -bor [uint32]$elfBytes[$o+3] } else { [System.BitConverter]::ToUInt32($elfBytes, $o) } }

        $e_phoff     = [int](& $u32 28)
        $e_shoff     = [int](& $u32 32)
        $e_phentsize = [int](& $u16 42)
        $e_phnum     = [int](& $u16 44)
        $e_shentsize = [int](& $u16 46)
        $e_shnum     = [int](& $u16 48)

        # Gather PT_LOAD segments for VMA->LMA translation (matches GNU BFD objcopy -O binary)
        $ptLoads = @()
        for ($i = 0; $i -lt $e_phnum; $i++) {
            $po = $e_phoff + ($i * $e_phentsize)
            $p_type = & $u32 $po
            if ($p_type -eq 1) {
                $ptLoads += [PSCustomObject]@{
                    Offset = & $u32 ($po + 4)
                    VAddr  = & $u32 ($po + 8)
                    PAddr  = & $u32 ($po + 12)
                    FileSz = & $u32 ($po + 16)
                }
            }
        }

        # Collect SHF_ALLOC (0x2), non-SHT_NOBITS (8), non-empty sections
        $outSecs = @()
        for ($i = 0; $i -lt $e_shnum; $i++) {
            $so = $e_shoff + ($i * $e_shentsize)
            $sh_type   = & $u32 ($so + 4)
            $sh_flags  = & $u32 ($so + 8)
            $sh_addr   = & $u32 ($so + 12)
            $sh_offset = & $u32 ($so + 16)
            $sh_size   = & $u32 ($so + 20)

            if ((($sh_flags -band 0x2) -ne 0) -and ($sh_type -ne 8) -and ($sh_size -gt 0)) {
                $lma = $sh_addr
                foreach ($seg in $ptLoads) {
                    if ($sh_offset -ge $seg.Offset -and ($sh_offset + $sh_size) -le ($seg.Offset + $seg.FileSz)) {
                        $lma = $seg.PAddr + ($sh_offset - $seg.Offset)
                        break
                    }
                }
                $outSecs += [PSCustomObject]@{
                    Lma    = [uint32]$lma
                    Offset = [int]$sh_offset
                    Size   = [int]$sh_size
                }
            }
        }

        if ($outSecs.Count -eq 0) { throw "No loadable SHF_ALLOC sections found in $ElfPath" }
        $minLma = ($outSecs | Measure-Object -Property Lma -Minimum).Minimum
        $maxEnd = ($outSecs | ForEach-Object { $_.Lma + $_.Size } | Measure-Object -Maximum).Maximum
        $totalLen = [int]($maxEnd - $minLma)

        $rawBin = New-Object byte[] $totalLen
        foreach ($sec in $outSecs) {
            $dstOff = [int]($sec.Lma - $minLma)
            [System.Array]::Copy($elfBytes, $sec.Offset, $rawBin, $dstOff, $sec.Size)
        }
        [System.IO.File]::WriteAllBytes($BinPath, $rawBin)
    }

    $SfsPath = $null
    if ((Test-Path (Join-Path $SketchDir "smallfs")) -and (Test-Path $MkSfs)) {
        $SfsPath = Join-Path $SketchOut "smallfs.dat"
        & $MkSfs $SfsPath (Join-Path $SketchDir "smallfs") | Out-Null
    }

    $sizeOut = & $SizeExe $ElfPath
    Write-Ok "Compiled -> $BinPath ($((Get-Item $BinPath).Length) bytes)"
    $sizeOut | ForEach-Object { Write-Host "       $_" -ForegroundColor Gray }

    return [PSCustomObject]@{
        BinPath = $BinPath
        SfsPath = $SfsPath
        Name    = $SketchName
    }
}

switch ($Action) {
    "unlock" {
        Stop-HungProcesses
        $chanA = Invoke-FtdiChannelAPrep
        Write-Ok "FT2232D Channel A ('$chanA') reset and ready."
    }

    "status" {
        Write-Info "Papilio Pro LX9 Hardware & Toolchain Status"
        Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object {
            $_.InstanceId -match 'VID_0403'
        } | Format-Table Status, Class, FriendlyName, Service, InstanceId -AutoSize | Out-String | Write-Host

        $com = Get-PapilioComPort $Port
        Write-Ok "ZPUino Serial Port: $com"

        $chanA = Invoke-FtdiChannelAPrep
        $progExe = Join-Path $ToolchainRoot "hardware\tools\papilio\papilio_loader\bin\papilio-prog.exe"
        if (Test-Path $progExe) {
            $progDir = Split-Path $progExe -Parent
            $origCwd = [System.IO.Directory]::GetCurrentDirectory()
            [System.IO.Directory]::SetCurrentDirectory($progDir)
            try {
                $prev = $ErrorActionPreference; $ErrorActionPreference = "Continue"
                $jout = & $progExe -d $chanA -j 2>&1
                $ErrorActionPreference = $prev
                ($jout | ForEach-Object { "  $_" }) -join "`n" | Write-Host
            } finally {
                [System.IO.Directory]::SetCurrentDirectory($origCwd)
            }
        }
    }

    "flash-circuit" {
        Stop-HungProcesses
        $bitCandidates = @{
            # ZPUino 2.0 (0xB4041700) RetroCade circuit (340 KB -> flashes ~10x faster & matches ZPUino 2.0 compiler!)
            "retrocade" = @(
                (Join-Path $ToolchainRoot "examples\Audio_RetroCade_Synth\circuit\LX9\papilio_pro.bit"),
                (Join-Path $PSScriptRoot "DesignLab\DesignLab_Examples\Audio_RetroCade_Synth\circuit\LX9\papilio_pro.bit")
            )
            # Legacy ZPUino 1.0 (0xA4041700) standalone 3 MB factory demo with pre-merged synth & SmallFS tracks
            "retrocade-demo" = @(
                (Join-Path $ToolchainRoot "examples\Audio_RetroCade_Synth\circuit\RetroCade-1.1-zpuino-1.0-PapilioPro-S6LX9-RetroCade-1.1.bit"),
                (Join-Path $PSScriptRoot "DesignLab\DesignLab_Examples\Audio_RetroCade_Synth\circuit\RetroCade-1.1-zpuino-1.0-PapilioPro-S6LX9-RetroCade-1.1.bit")
            )
            "vanilla" = @(
                (Join-Path $ToolchainRoot "libraries\ZPUino_2\circuit\LX9\papilio_pro.bit"),
                (Join-Path $ToolchainRoot "hardware\zpuino\zpu20\bootloaders\lx9\zpuino-1.0-PapilioPro-S6LX9-Vanilla-1.0.bit"),
                (Join-Path $PSScriptRoot "DesignLab-DesignLab_1.0.8\hardware\zpuino\zpu20\bootloaders\lx9\zpuino-1.0-PapilioPro-S6LX9-Vanilla-1.0.bit")
            )
        }
        $key = $Circuit.ToLower()
        if ($bitCandidates.ContainsKey($key)) {
            $bitPath = $bitCandidates[$key] | Where-Object { Test-Path $_ } | Select-Object -First 1
        } else {
            $bitPath = (Resolve-Path $Circuit).Path
        }
        if (-not (Test-Path $bitPath)) {
            throw "Bitfile not found: $bitPath (use -Circuit retrocade | retrocade-raw | vanilla | <path.bit>)"
        }

        $progExe   = Join-Path $ToolchainRoot "hardware\tools\papilio\papilio_loader\bin\papilio-prog.exe"
        $progDir   = Split-Path $progExe -Parent
        $bscanPath = Join-Path $progDir "bscan_spi_lx9.bit"

        # Auto-heal bscan_spi_lx9.bit & devlist.txt if a previous interrupted clean deleted files alphabetically before papilio-prog.exe
        $backupBin = Join-Path $PSScriptRoot "DesignLab-DesignLab_1.0.8\hardware\tools\papilio\papilio_loader\bin"
        foreach ($asset in @("bscan_spi_lx9.bit", "devlist.txt")) {
            $dstAsset = Join-Path $progDir $asset
            $srcAsset = Join-Path $backupBin $asset
            if ((-not (Test-Path $dstAsset)) -and (Test-Path $srcAsset)) {
                Copy-Item $srcAsset $dstAsset -Force
                Write-Ok "Restored missing $asset into $progDir"
            }
        }

        if (-not (Test-Path $bscanPath)) {
            throw "SPI bridge bitfile not found: $bscanPath"
        }

        $chanA = Invoke-FtdiChannelAPrep
        Write-Info "Flashing FPGA Circuit to SPI Flash via '$chanA':`n    $bitPath"

        # Note: PowerShell Push-Location does not change Win32 process CWD for native .exe calls; set Win32 CWD + pass full bscan path
        $origCwd = [System.IO.Directory]::GetCurrentDirectory()
        [System.IO.Directory]::SetCurrentDirectory($progDir)
        try {
            & $progExe -d $chanA -v -f $bitPath -b $bscanPath -sa -r
            if ($LASTEXITCODE -ne 0) { throw "papilio-prog SPI flash failed ($LASTEXITCODE)" }
            Start-Sleep -Milliseconds 250
            [void](Invoke-FtdiChannelAPrep)
            & $progExe -d $chanA -c
            Write-Ok "FPGA circuit permanently flashed to SPI Flash and booted!"
        } finally {
            [System.IO.Directory]::SetCurrentDirectory($origCwd)
        }
    }

    "build" {
        [void](Build-ZpuinoSketch -SketchTarget $Sketch)
    }

    "upload" {
        $built = Build-ZpuinoSketch -SketchTarget $Sketch
        $com   = Get-PapilioComPort $Port
        $zpuProg = Join-Path $ToolchainRoot "hardware\tools\zpu\bin\zpuinoprogrammer.exe"

        $modeArgs = @("-s", "1000000", "-R", "-d", $com, "-b", $built.BinPath)
        if (-not $ToFlash) {
            # Default: upload straight into 8MB SDRAM (-U) -- super fast and preserves RetroCade SmallFS audio samples in SPI Flash!
            $modeArgs = @("-s", "1000000", "-R", "-U", "-d", $com, "-b", $built.BinPath)
            Write-Info "Uploading '$($built.Name)' to 8MB SDRAM over $com @ 1,000,000 baud (preserves SPI Flash)"
        } else {
            if ($built.SfsPath) { $modeArgs += @("-e", $built.SfsPath) }
            Write-Info "Uploading '$($built.Name)' permanently to SPI Flash over $com @ 1,000,000 baud"
        }

        & $zpuProg @modeArgs
        if ($LASTEXITCODE -ne 0) {
            throw "zpuinoprogrammer upload failed on $com (make sure RetroCade/ZPUino circuit is flashed once via 'flash-circuit')"
        }
        Write-Ok "Sketch '$($built.Name)' uploaded and running on Papilio Pro!"
    }

    "monitor" {
        $com = Get-PapilioComPort $Port
        Write-Info "Opening Serial Monitor on $com @ $Baud baud (Press Ctrl+C or Q to exit cleanly)"
        $sp = New-Object System.IO.Ports.SerialPort($com, $Baud, [System.IO.Ports.Parity]::None, 8, [System.IO.Ports.StopBits]::One)
        $sp.ReadTimeout = 100
        $sp.Open()
        try {
            while ($true) {
                try {
                    $chunk = $sp.ReadExisting()
                    if ($chunk) { Write-Host -NoNewline $chunk }
                } catch [TimeoutException] {}

                if ([Console]::KeyAvailable) {
                    $key = [Console]::ReadKey($true)
                    if (($key.Modifiers -band [ConsoleModifiers]::Control -and $key.Key -eq 'C') -or $key.Key -eq 'Q') {
                        break
                    }
                    $sp.Write($key.KeyChar.ToString())
                }
                Start-Sleep -Milliseconds 15
            }
        } finally {
            if ($sp.IsOpen) { $sp.Close() }
            $sp.Dispose()
            Write-Host "`n==> Serial port $com closed cleanly." -ForegroundColor Cyan
        }
    }
}