[CmdletBinding()]
param()

$ErrorActionPreference = "Continue"

Write-Host "==> Papilio Pro FT2232D Low-Level MPSSE & JTAG Hardware Diagnostic" -ForegroundColor Cyan
Write-Host "    (Note: On Papilio Pro, the Power LED IS RED -- solid red means power input is ON.)`n" -ForegroundColor Gray

# Show current PnP devices for VID_0403
Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object {
    $_.InstanceId -match 'VID_0403'
} | Format-Table Status, Class, FriendlyName, Service, InstanceId -AutoSize | Out-String | Write-Host

$cs = @'
using System;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

public class FtdiDiag {
    [DllImport("ftd2xx.dll")] public static extern uint FT_CreateDeviceInfoList(out uint numDevs);
    [DllImport("ftd2xx.dll")] public static extern uint FT_GetDeviceInfoDetail(
        uint index, out uint flags, out uint type, out uint id, out uint locId,
        StringBuilder serialNumber, StringBuilder description, out IntPtr ftHandle);
    [DllImport("ftd2xx.dll")] public static extern uint FT_Open(int deviceNumber, out IntPtr pHandle);
    [DllImport("ftd2xx.dll")] public static extern uint FT_Close(IntPtr ftHandle);
    [DllImport("ftd2xx.dll")] public static extern uint FT_ResetDevice(IntPtr ftHandle);
    [DllImport("ftd2xx.dll")] public static extern uint FT_ResetPort(IntPtr ftHandle);
    [DllImport("ftd2xx.dll")] public static extern uint FT_Purge(IntPtr ftHandle, uint dwMask);
    [DllImport("ftd2xx.dll")] public static extern uint FT_SetUSBParameters(IntPtr ftHandle, uint inSize, uint outSize);
    [DllImport("ftd2xx.dll")] public static extern uint FT_SetChars(IntPtr ftHandle, byte evCh, byte evEn, byte errCh, byte errEn);
    [DllImport("ftd2xx.dll")] public static extern uint FT_SetTimeouts(IntPtr ftHandle, uint rdTimeout, uint wrTimeout);
    [DllImport("ftd2xx.dll")] public static extern uint FT_SetLatencyTimer(IntPtr ftHandle, byte timer);
    [DllImport("ftd2xx.dll")] public static extern uint FT_SetFlowControl(IntPtr ftHandle, ushort flow, byte xon, byte xoff);
    [DllImport("ftd2xx.dll")] public static extern uint FT_SetBitMode(IntPtr ftHandle, byte mask, byte mode);
    [DllImport("ftd2xx.dll")] public static extern uint FT_GetQueueStatus(IntPtr ftHandle, out uint rxBytes);
    [DllImport("ftd2xx.dll")] public static extern uint FT_Write(IntPtr ftHandle, byte[] buf, uint len, out uint written);
    [DllImport("ftd2xx.dll")] public static extern uint FT_Read(IntPtr ftHandle, byte[] buf, uint len, out uint read);

    static byte[] DrainRx(IntPtr h, int waitMs) {
        Thread.Sleep(waitMs);
        uint rx = 0;
        FT_GetQueueStatus(h, out rx);
        if (rx == 0) {
            Thread.Sleep(50);
            FT_GetQueueStatus(h, out rx);
        }
        if (rx == 0) return new byte[0];
        byte[] buf = new byte[rx];
        uint got = 0;
        FT_Read(h, buf, rx, out got);
        if (got != rx) Array.Resize(ref buf, (int)got);
        return buf;
    }

    static string Hex(byte[] b) {
        if (b == null || b.Length == 0) return "<0 bytes>";
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < b.Length; i++) {
            if (i > 0) sb.Append(' ');
            sb.Append(b[i].ToString("X2"));
        }
        return sb.ToString();
    }

    public static void Run() {
        uint count = 0;
        uint st = FT_CreateDeviceInfoList(out count);
        Console.WriteLine("FT_CreateDeviceInfoList status=" + st + ", D2XX channels found=" + count);
        if (count == 0) {
            Console.WriteLine("ERROR: D2XX sees 0 FTDI channels. ftd2xx.dll cannot see the board.");
            return;
        }

        for (uint i = 0; i < count; i++) {
            uint flags, type, id, locId;
            IntPtr dummy;
            StringBuilder sn = new StringBuilder(64);
            StringBuilder desc = new StringBuilder(64);
            st = FT_GetDeviceInfoDetail(i, out flags, out type, out id, out locId, sn, desc, out dummy);
            Console.WriteLine(string.Format(
                "\n--- D2XX Index [{0}]: Desc='{1}' Serial='{2}' ID=0x{3:X8} Loc=0x{4:X} Flags=0x{5:X} Type={6} ---",
                i, desc, sn, id, locId, flags, type));

            if ((flags & 0x1) != 0) {
                Console.WriteLine("  WARNING: Flag bit 0 is set -> ANOTHER PROCESS CURRENTLY HAS THIS CHANNEL OPEN!");
            }

            IntPtr h;
            st = FT_Open((int)i, out h);
            if (st != 0) {
                Console.WriteLine("  FT_Open failed with FT_STATUS=" + st + " (port locked by COM/VCP or another app).");
                continue;
            }

            try {
                // Full AN_135 clean MPSSE initialization sequence (papilio-prog skips BitMode 0x00 & FlowControl!)
                FT_ResetDevice(h);
                FT_SetUSBParameters(h, 65536, 65536);
                FT_SetChars(h, 0, 0, 0, 0);
                FT_SetTimeouts(h, 1000, 1000);
                FT_SetLatencyTimer(h, 2);
                FT_SetFlowControl(h, 0x0000, 0, 0); // FT_FLOW_NONE (critical if VCP previously touched RTS/CTS!)
                FT_SetBitMode(h, 0x00, 0x00);       // Reset bitmode first
                Thread.Sleep(50);
                st = FT_SetBitMode(h, 0x0B, 0x02);  // Enable MPSSE (0x02)
                Thread.Sleep(50);
                FT_Purge(h, 3);
                DrainRx(h, 10);

                // Test 1: FT2232D internal MPSSE loopback/bad-command sync (0xAA -> must reply FA AA)
                uint wr = 0;
                byte[] syncCmd = new byte[] { 0xAA, 0x87 };
                FT_Write(h, syncCmd, (uint)syncCmd.Length, out wr);
                byte[] syncResp = DrainRx(h, 30);
                Console.WriteLine("  [1] FT2232 MPSSE Sync (0xAA -> expect 'FA AA'): " + Hex(syncResp));

                bool mpsseAlive = false;
                for (int k = 0; k + 1 < syncResp.Length; k++) {
                    if (syncResp[k] == 0xFA && syncResp[k + 1] == 0xAA) mpsseAlive = true;
                }

                if (!mpsseAlive) {
                    Console.WriteLine("      -> No MPSSE response on index " + i + " (normal for Channel B; abnormal for Channel A).");
                    FT_SetBitMode(h, 0x00, 0x00);
                    continue;
                }

                Console.WriteLine("      -> FT2232D MPSSE Engine is ALIVE on Index " + i + " ('" + desc + "')!");

                // Test 2: Configure JTAG pins at 1 MHz and read live ADBUS pin levels (TCK=bit0, TDI=bit1, TDO=bit2, TMS=bit3)
                byte[] pinCmd = new byte[] {
                    0x80, 0x08, 0x0B, // SET_BITS_LOW: TMS=1, TDI=0, TCK=0; outputs=TMS,TDI,TCK; input=TDO(bit2)
                    0x86, 0x05, 0x00, // TCK_DIVISOR = 5 (1 MHz JTAG clock)
                    0x81,             // GET_BITS_LOW
                    0x82,             // GET_BITS_HIGH
                    0x87              // SEND_IMMEDIATE
                };
                FT_Write(h, pinCmd, (uint)pinCmd.Length, out wr);
                byte[] pinResp = DrainRx(h, 20);
                Console.WriteLine("  [2] Live JTAG Pin Levels (ADBUS / ACBUS): " + Hex(pinResp));
                if (pinResp.Length >= 1) {
                    int tdo = (pinResp[0] >> 2) & 1;
                    Console.WriteLine("      -> Idle TDO pin voltage level = " + tdo + " (ADBUS=0x" + pinResp[0].ToString("X2") + ")");
                }

                // Test 3: Clock JTAG TAP to TEST-LOGIC-RESET -> SHIFT-DR and read 32-bit FPGA IDCODE
                byte[] idCmd = new byte[] {
                    0x4B, 0x05, 0x3F,                   // 6x TMS=1 -> TEST-LOGIC-RESET
                    0x4B, 0x03, 0x02,                   // TMS: 0, 1, 0, 0 -> SHIFT-DR
                    0x39, 0x03, 0x00, 0, 0, 0, 0,       // Shift 4 bytes (32 bits) in/out LSB-first
                    0x4B, 0x05, 0x3F,                   // Return to TEST-LOGIC-RESET
                    0x87                                // SEND_IMMEDIATE
                };
                FT_Write(h, idCmd, (uint)idCmd.Length, out wr);
                byte[] idResp = DrainRx(h, 30);
                Console.WriteLine("  [3] JTAG 32-bit DR (IDCODE) Raw Bytes: " + Hex(idResp));

                if (idResp.Length >= 4) {
                    uint idcode = (uint)(idResp[0] | (idResp[1] << 8) | (idResp[2] << 16) | (idResp[3] << 24));
                    uint masked = idcode & 0x0FFFFFFFu;
                    Console.WriteLine(string.Format("      -> Decoded JTAG IDCODE = 0x{0:X8} (masked 0x{1:X8})", idcode, masked));
                    if (masked == 0x04001093u) {
                        Console.WriteLine("      *** SUCCESS: Xilinx Spartan-6 LX9 (XC6SLX9) RESPONDED OVER JTAG! ***");
                    } else if (idcode == 0x00000000u) {
                        Console.WriteLine("      *** WARNING: TDO is stuck LOW (0x00000000). Spartan-6 3.3V/1.2V rail is unpowered or in reset! ***");
                    } else if (idcode == 0xFFFFFFFFu) {
                        Console.WriteLine("      *** WARNING: TDO is stuck HIGH (0xFFFFFFFF). Spartan-6 JTAG TAP is not responding (check 1.2V core rail / PROG_B). ***");
                    }
                }
            } finally {
                FT_Close(h);
            }
        }
    }
}
'@

Add-Type -TypeDefinition $cs -Language CSharp
[FtdiDiag]::Run()

# Re-test papilio-prog.exe immediately after clean MPSSE reset/flow-control clear
$prog = "C:\DesignLab\hardware\tools\papilio\papilio_loader\bin\papilio-prog.exe"
if (Test-Path $prog) {
    Write-Host "`n==> Re-testing papilio-prog.exe -d `"Dual RS232 A`" -j right after clean D2XX reset:" -ForegroundColor Cyan
    Push-Location (Split-Path $prog -Parent)
    & $prog -d "Dual RS232 A" -j
    Pop-Location
}