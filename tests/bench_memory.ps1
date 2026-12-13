<#
.SYNOPSIS
    Pellic Phase 4B Live E2E, Idle RAM Benchmark, and PrintWindow UI Screenshot Verification Script.
    Supports both Interactive and Locked/Disconnected Windows Sessions.
    Compatible with Windows PowerShell 5.1.
#>

[CmdletBinding()]
param(
    [string]$ExePath = "",
    [double]$MaxAvgIdlePrivateWsMb = 10.0,
    [double]$MaxAvgIdleTotalWsMb = 10.0
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot = Split-Path -Parent $scriptDir
if ([string]::IsNullOrWhiteSpace($ExePath)) {
    $ExePath = Join-Path $repoRoot "build\Pellic.exe"
}
if (-not (Test-Path -LiteralPath $ExePath)) {
    throw "Pellic.exe not found at: $ExePath"
}

$storageDir = Join-Path $repoRoot "build\e2e_tmp"
$screenshotDir = Join-Path $repoRoot "build\e2e_screenshots"

if (-not (Test-Path -LiteralPath $storageDir)) {
    New-Item -ItemType Directory -Path $storageDir -Force | Out-Null
} else {
    # Clean existing test JPEGs without recursive deletion.
    Get-ChildItem -LiteralPath $storageDir -File | Where-Object {
        $_.Extension -in @(".jpg", ".jpeg", ".png")
    } | ForEach-Object {
        Remove-Item -LiteralPath $_.FullName -Force
    }
}

if (-not (Test-Path -LiteralPath $screenshotDir)) {
    New-Item -ItemType Directory -Path $screenshotDir -Force | Out-Null
}

Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms

$csharpCode = @"
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.Drawing.Text;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

public static class PellicBenchHelper
{
    public const int SM_CXSCREEN = 0;
    public const int SM_CYSCREEN = 1;
    public const int SM_XVIRTUALSCREEN = 76;
    public const int SM_YVIRTUALSCREEN = 77;
    public const int SM_CXVIRTUALSCREEN = 78;
    public const int SM_CYVIRTUALSCREEN = 79;

    public const uint SMTO_ABORTIFHUNG = 0x0002;
    public const uint CF_DIB = 8;
    public const uint PW_RENDERFULLCONTENT = 0x00000002;

    private const uint MEM_COMMIT = 0x1000;
    private const uint PAGE_NOACCESS = 0x01;
    private const uint PAGE_GUARD = 0x100;

    [StructLayout(LayoutKind.Sequential)]
    public struct RECT
    {
        public int Left;
        public int Top;
        public int Right;
        public int Bottom;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct PROCESS_MEMORY_COUNTERS_EX
    {
        public uint cb;
        public uint PageFaultCount;
        public UIntPtr PeakWorkingSetSize;
        public UIntPtr WorkingSetSize;
        public UIntPtr QuotaPeakPagedPoolUsage;
        public UIntPtr QuotaPagedPoolUsage;
        public UIntPtr QuotaPeakNonPagedPoolUsage;
        public UIntPtr QuotaNonPagedPoolUsage;
        public UIntPtr PagefileUsage;
        public UIntPtr PeakPagefileUsage;
        public UIntPtr PrivateUsage;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct PROCESS_MEMORY_COUNTERS_EX2
    {
        public uint cb;
        public uint PageFaultCount;
        public UIntPtr PeakWorkingSetSize;
        public UIntPtr WorkingSetSize;
        public UIntPtr QuotaPeakPagedPoolUsage;
        public UIntPtr QuotaPagedPoolUsage;
        public UIntPtr QuotaPeakNonPagedPoolUsage;
        public UIntPtr QuotaNonPagedPoolUsage;
        public UIntPtr PagefileUsage;
        public UIntPtr PeakPagefileUsage;
        public UIntPtr PrivateUsage;
        public UIntPtr PrivateWorkingSetSize;
        public ulong SharedCommitUsage;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct MEMORY_BASIC_INFORMATION
    {
        public IntPtr BaseAddress;
        public IntPtr AllocationBase;
        public uint AllocationProtect;
        public ushort PartitionId;
        public UIntPtr RegionSize;
        public uint State;
        public uint Protect;
        public uint Type;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct PSAPI_WORKING_SET_EX_INFORMATION
    {
        public IntPtr VirtualAddress;
        public UIntPtr Flags;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct SYSTEM_INFO
    {
        public ushort wProcessorArchitecture;
        public ushort wReserved;
        public uint dwPageSize;
        public IntPtr lpMinimumApplicationAddress;
        public IntPtr lpMaximumApplicationAddress;
        public UIntPtr dwActiveProcessorMask;
        public uint dwNumberOfProcessors;
        public uint dwProcessorType;
        public uint dwAllocationGranularity;
        public ushort wProcessorLevel;
        public ushort wRevision;
    }

    public struct MemorySample
    {
        public double TotalWorkingSetMb;
        public double PrivateWorkingSetMb;
        public double PrivateCommitMb;
    }

    private delegate bool EnumWindowsProc(IntPtr hwnd, IntPtr lParam);

    [DllImport("user32.dll")]
    private static extern bool SetProcessDpiAwarenessContext(IntPtr value);

    [DllImport("user32.dll")]
    private static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);

    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetClassNameW(IntPtr hWnd, StringBuilder lpClassName, int nMaxCount);

    [DllImport("user32.dll")]
    public static extern bool IsWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);

    [DllImport("user32.dll")]
    public static extern bool UpdateWindow(IntPtr hWnd);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool PrintWindow(IntPtr hwnd, IntPtr hdcBlt, uint nFlags);

    [DllImport("user32.dll")]
    public static extern int GetSystemMetrics(int nIndex);

    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr SendMessageTimeoutW(
        IntPtr hWnd,
        uint Msg,
        IntPtr wParam,
        IntPtr lParam,
        uint fuFlags,
        uint uTimeout,
        out IntPtr lpdwResult);

    [DllImport("user32.dll")]
    public static extern bool IsClipboardFormatAvailable(uint format);

    [DllImport("user32.dll")]
    public static extern uint GetClipboardSequenceNumber();

    [DllImport("user32.dll", SetLastError = true)]
    private static extern IntPtr OpenInputDesktop(uint dwFlags, bool fInherit, uint dwDesiredAccess);

    [DllImport("user32.dll")]
    private static extern bool CloseDesktop(IntPtr hDesktop);

    public static bool IsInputDesktopAccessible(out int win32Error)
    {
        IntPtr hDesk = OpenInputDesktop(0, false, 0x0001);
        if (hDesk != IntPtr.Zero)
        {
            CloseDesktop(hDesk);
            win32Error = 0;
            return true;
        }
        win32Error = Marshal.GetLastWin32Error();
        return false;
    }

    [DllImport("psapi.dll", SetLastError = true)]
    private static extern bool GetProcessMemoryInfo(
        IntPtr Process,
        out PROCESS_MEMORY_COUNTERS_EX2 ppsmemCounters,
        uint cb);

    [DllImport("psapi.dll", SetLastError = true)]
    private static extern bool GetProcessMemoryInfo(
        IntPtr Process,
        out PROCESS_MEMORY_COUNTERS_EX ppsmemCounters,
        uint cb);

    [DllImport("psapi.dll", SetLastError = true)]
    private static extern bool QueryWorkingSetEx(
        IntPtr hProcess,
        [In, Out] PSAPI_WORKING_SET_EX_INFORMATION[] pv,
        uint cb);

    [DllImport("kernel32.dll")]
    private static extern void GetSystemInfo(out SYSTEM_INFO lpSystemInfo);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern UIntPtr VirtualQueryEx(
        IntPtr hProcess,
        IntPtr lpAddress,
        out MEMORY_BASIC_INFORMATION lpBuffer,
        UIntPtr dwLength);

    public static void EnsureDpiAware()
    {
        try
        {
            // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = -4
            SetProcessDpiAwarenessContext(new IntPtr(-4));
        }
        catch
        {
            // Ignore if already set by host.
        }
    }

    public static IntPtr FindWindowByPidAndClass(int pid, string className)
    {
        IntPtr found = IntPtr.Zero;
        StringBuilder sb = new StringBuilder(256);
        EnumWindows((hwnd, lParam) =>
        {
            uint winPid = 0;
            GetWindowThreadProcessId(hwnd, out winPid);
            if ((int)winPid != pid)
            {
                return true;
            }
            sb.Clear();
            int len = GetClassNameW(hwnd, sb, sb.Capacity);
            if (len > 0 && string.Equals(sb.ToString(), className, StringComparison.Ordinal))
            {
                found = hwnd;
                return false;
            }
            return true;
        }, IntPtr.Zero);
        return found;
    }

    public static bool SendMsgTimeout(IntPtr hwnd, uint msg, IntPtr wParam, IntPtr lParam, uint timeoutMs, out long result)
    {
        IntPtr resPtr;
        IntPtr ret = SendMessageTimeoutW(hwnd, msg, wParam, lParam, SMTO_ABORTIFHUNG, timeoutMs, out resPtr);
        result = resPtr.ToInt64();
        return ret != IntPtr.Zero;
    }

    private static ulong CalculatePrivateWorkingSetViaQueryWorkingSetEx(IntPtr hProcess)
    {
        SYSTEM_INFO sysInfo;
        GetSystemInfo(out sysInfo);
        ulong pageSize = sysInfo.dwPageSize > 0 ? (ulong)sysInfo.dwPageSize : 4096UL;

        ulong totalPrivateBytes = 0;
        ulong addr = 0;
        ulong maxAddr = (ulong)sysInfo.lpMaximumApplicationAddress.ToInt64();
        List<IntPtr> pageBatch = new List<IntPtr>(4096);

        while (addr < maxAddr)
        {
            MEMORY_BASIC_INFORMATION mbi;
            UIntPtr queried = VirtualQueryEx(
                hProcess,
                new IntPtr((long)addr),
                out mbi,
                new UIntPtr((uint)Marshal.SizeOf(typeof(MEMORY_BASIC_INFORMATION))));
            if (queried == UIntPtr.Zero)
            {
                break;
            }

            ulong regionBase = (ulong)mbi.BaseAddress.ToInt64();
            ulong regionSize = mbi.RegionSize.ToUInt64();
            if (regionSize == 0)
            {
                break;
            }

            if (mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0)
            {
                for (ulong offset = 0; offset < regionSize; offset += pageSize)
                {
                    pageBatch.Add(new IntPtr((long)(regionBase + offset)));
                    if (pageBatch.Count >= 4096)
                    {
                        totalPrivateBytes += FlushWorkingSetBatch(hProcess, pageBatch, pageSize);
                    }
                }
            }

            ulong nextAddr = regionBase + regionSize;
            if (nextAddr <= addr)
            {
                break;
            }
            addr = nextAddr;
        }

        if (pageBatch.Count > 0)
        {
            totalPrivateBytes += FlushWorkingSetBatch(hProcess, pageBatch, pageSize);
        }

        return totalPrivateBytes;
    }

    private static ulong FlushWorkingSetBatch(IntPtr hProcess, List<IntPtr> batch, ulong pageSize)
    {
        PSAPI_WORKING_SET_EX_INFORMATION[] info = new PSAPI_WORKING_SET_EX_INFORMATION[batch.Count];
        for (int i = 0; i < batch.Count; i++)
        {
            info[i].VirtualAddress = batch[i];
            info[i].Flags = UIntPtr.Zero;
        }
        batch.Clear();

        uint cb = (uint)(info.Length * Marshal.SizeOf(typeof(PSAPI_WORKING_SET_EX_INFORMATION)));
        if (!QueryWorkingSetEx(hProcess, info, cb))
        {
            return 0;
        }

        ulong privateBytes = 0;
        for (int i = 0; i < info.Length; i++)
        {
            ulong flags = info[i].Flags.ToUInt64();
            bool valid = (flags & 1UL) != 0;
            bool shared = ((flags >> 15) & 1UL) != 0;
            if (valid && !shared)
            {
                bool largePage = ((flags >> 23) & 1UL) != 0;
                privateBytes += largePage ? (2UL * 1024UL * 1024UL) : pageSize;
            }
        }
        return privateBytes;
    }

    public static MemorySample GetMemorySample(IntPtr hProcess)
    {
        const double bytesPerMb = 1024.0 * 1024.0;
        MemorySample sample = new MemorySample();

        PROCESS_MEMORY_COUNTERS_EX2 ex2 = new PROCESS_MEMORY_COUNTERS_EX2();
        ex2.cb = (uint)Marshal.SizeOf(typeof(PROCESS_MEMORY_COUNTERS_EX2));
        if (GetProcessMemoryInfo(hProcess, out ex2, ex2.cb))
        {
            sample.TotalWorkingSetMb = ex2.WorkingSetSize.ToUInt64() / bytesPerMb;
            sample.PrivateWorkingSetMb = ex2.PrivateWorkingSetSize.ToUInt64() / bytesPerMb;
            sample.PrivateCommitMb = ex2.PrivateUsage.ToUInt64() / bytesPerMb;
            return sample;
        }

        PROCESS_MEMORY_COUNTERS_EX ex1 = new PROCESS_MEMORY_COUNTERS_EX();
        ex1.cb = (uint)Marshal.SizeOf(typeof(PROCESS_MEMORY_COUNTERS_EX));
        if (GetProcessMemoryInfo(hProcess, out ex1, ex1.cb))
        {
            ulong pws = CalculatePrivateWorkingSetViaQueryWorkingSetEx(hProcess);
            sample.TotalWorkingSetMb = ex1.WorkingSetSize.ToUInt64() / bytesPerMb;
            sample.PrivateWorkingSetMb = pws / bytesPerMb;
            sample.PrivateCommitMb = ex1.PrivateUsage.ToUInt64() / bytesPerMb;
            return sample;
        }

        throw new InvalidOperationException("GetProcessMemoryInfo failed with Win32 error " + Marshal.GetLastWin32Error());
    }

    private static bool VerifyNonBlankAndForceOpaque(Bitmap bmp)
    {
        Rectangle rect = new Rectangle(0, 0, bmp.Width, bmp.Height);
        BitmapData data = bmp.LockBits(rect, ImageLockMode.ReadWrite, PixelFormat.Format32bppArgb);
        try
        {
            int stride = Math.Abs(data.Stride);
            byte[] bytes = new byte[stride * bmp.Height];
            Marshal.Copy(data.Scan0, bytes, 0, bytes.Length);

            bool hasNonZero = false;
            bool hasVariation = false;
            int firstRgb = 0;
            bool firstSet = false;

            for (int y = 0; y < bmp.Height; y++)
            {
                int rowOff = y * stride;
                for (int x = 0; x < bmp.Width; x++)
                {
                    int idx = rowOff + x * 4;
                    int rgb = bytes[idx] | (bytes[idx + 1] << 8) | (bytes[idx + 2] << 16);
                    if (rgb != 0)
                    {
                        hasNonZero = true;
                    }
                    if (!firstSet)
                    {
                        firstRgb = rgb;
                        firstSet = true;
                    }
                    else if (rgb != firstRgb)
                    {
                        hasVariation = true;
                    }
                    bytes[idx + 3] = 255;
                }
            }

            Marshal.Copy(bytes, 0, data.Scan0, bytes.Length);
            return hasNonZero && hasVariation;
        }
        finally
        {
            bmp.UnlockBits(data);
        }
    }

    public static bool CaptureWindowViaPrintWindowToPng(IntPtr hwnd, string outPath)
    {
        if (hwnd == IntPtr.Zero || !IsWindow(hwnd))
        {
            return false;
        }

        UpdateWindow(hwnd);

        RECT rc;
        if (!GetWindowRect(hwnd, out rc))
        {
            return false;
        }

        int w = Math.Max(1, rc.Right - rc.Left);
        int h = Math.Max(1, rc.Bottom - rc.Top);

        uint[] flagAttempts = new uint[] { PW_RENDERFULLCONTENT, 0 };
        foreach (uint flags in flagAttempts)
        {
            using (Bitmap bmp = new Bitmap(w, h, PixelFormat.Format32bppArgb))
            {
                using (Graphics g = Graphics.FromImage(bmp))
                {
                    g.Clear(Color.Black);
                    IntPtr hdc = g.GetHdc();
                    bool ok = false;
                    try
                    {
                        ok = PrintWindow(hwnd, hdc, flags);
                    }
                    finally
                    {
                        g.ReleaseHdc(hdc);
                    }

                    if (!ok)
                    {
                        continue;
                    }
                }

                if (VerifyNonBlankAndForceOpaque(bmp))
                {
                    string dir = Path.GetDirectoryName(outPath);
                    if (!string.IsNullOrEmpty(dir))
                    {
                        Directory.CreateDirectory(dir);
                    }
                    bmp.Save(outPath, ImageFormat.Png);
                    return true;
                }
            }
        }

        return false;
    }

    public static void SeedSampleJpegs(string storageDir)
    {
        Directory.CreateDirectory(storageDir);
        var specs = new[]
        {
            new { Name = "Pellic_20260401_120001.jpg", W = 640, H = 400, Title = "Analytics Overview", C1 = Color.FromArgb(20, 30, 52), C2 = Color.FromArgb(36, 62, 110), Accent = Color.FromArgb(59, 130, 246), AgeSec = 120 },
            new { Name = "Pellic_20260401_120002.jpg", W = 520, H = 340, Title = "Build Pipeline", C1 = Color.FromArgb(18, 38, 42), C2 = Color.FromArgb(24, 82, 76), Accent = Color.FromArgb(16, 185, 129), AgeSec = 60 },
            new { Name = "Pellic_20260401_120003.jpg", W = 480, H = 360, Title = "Memory Telemetry", C1 = Color.FromArgb(40, 22, 54), C2 = Color.FromArgb(80, 38, 102), Accent = Color.FromArgb(245, 158, 11), AgeSec = 0 }
        };

        ImageCodecInfo jpgCodec = null;
        foreach (ImageCodecInfo codec in ImageCodecInfo.GetImageEncoders())
        {
            if (string.Equals(codec.MimeType, "image/jpeg", StringComparison.OrdinalIgnoreCase))
            {
                jpgCodec = codec;
                break;
            }
        }

        EncoderParameters encParams = new EncoderParameters(1);
        encParams.Param[0] = new EncoderParameter(System.Drawing.Imaging.Encoder.Quality, 92L);

        DateTime baseUtc = DateTime.UtcNow;
        foreach (var sp in specs)
        {
            string fullPath = Path.Combine(storageDir, sp.Name);
            using (Bitmap bmp = new Bitmap(sp.W, sp.H, PixelFormat.Format32bppArgb))
            using (Graphics g = Graphics.FromImage(bmp))
            {
                g.SmoothingMode = SmoothingMode.HighQuality;
                g.TextRenderingHint = TextRenderingHint.ClearTypeGridFit;

                using (LinearGradientBrush bg = new LinearGradientBrush(new Rectangle(0, 0, sp.W, sp.H), sp.C1, sp.C2, 35f))
                {
                    g.FillRectangle(bg, 0, 0, sp.W, sp.H);
                }

                Rectangle card = new Rectangle(24, 24, sp.W - 48, sp.H - 48);
                using (SolidBrush cardBg = new SolidBrush(Color.FromArgb(235, 20, 24, 32)))
                using (Pen cardBorder = new Pen(Color.FromArgb(200, 65, 76, 98), 1.5f))
                {
                    g.FillRectangle(cardBg, card);
                    g.DrawRectangle(cardBorder, card);
                }

                using (SolidBrush headerBg = new SolidBrush(Color.FromArgb(255, 29, 34, 44)))
                {
                    g.FillRectangle(headerBg, card.X + 1, card.Y + 1, card.Width - 2, 34);
                }

                using (Font font = new Font("Segoe UI", 12f, FontStyle.Bold, GraphicsUnit.Pixel))
                using (SolidBrush textBrush = new SolidBrush(Color.FromArgb(255, 226, 232, 240)))
                {
                    g.DrawString(sp.Title, font, textBrush, card.X + 16, card.Y + 9);
                }

                using (SolidBrush accentBrush = new SolidBrush(sp.Accent))
                using (SolidBrush barBrush = new SolidBrush(Color.FromArgb(200, 100, 116, 139)))
                {
                    for (int row = 0; row < 6; row++)
                    {
                        int y = card.Y + 52 + row * 34;
                        if (y + 18 >= card.Bottom - 16)
                        {
                            break;
                        }
                        int barW = ((row * 73 + 90) % Math.Max(80, card.Width - 120)) + 50;
                        g.FillRectangle(row % 2 == 0 ? accentBrush : barBrush, card.X + 20, y, Math.Min(barW, card.Width - 40), 16);
                    }
                }

                if (jpgCodec != null)
                {
                    bmp.Save(fullPath, jpgCodec, encParams);
                }
                else
                {
                    bmp.Save(fullPath, ImageFormat.Jpeg);
                }
            }

            File.SetLastWriteTimeUtc(fullPath, baseUtc.AddSeconds(-sp.AgeSec));
        }
        encParams.Dispose();
    }

    public static void CaptureRectToPng(int x, int y, int width, int height, string outPath)
    {
        int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
        int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);

        int x1 = Math.Max(vx, x);
        int y1 = Math.Max(vy, y);
        int x2 = Math.Min(vx + vw, x + width);
        int y2 = Math.Min(vy + vh, y + height);

        int cw = Math.Max(1, x2 - x1);
        int ch = Math.Max(1, y2 - y1);

        using (Bitmap bmp = new Bitmap(cw, ch, PixelFormat.Format32bppArgb))
        using (Graphics g = Graphics.FromImage(bmp))
        {
            g.CopyFromScreen(x1, y1, 0, 0, new Size(cw, ch), CopyPixelOperation.SourceCopy);
            bmp.Save(outPath, ImageFormat.Png);
        }
    }

    public static void CapturePrimaryMonitorToPng(string outPath)
    {
        int w = GetSystemMetrics(SM_CXSCREEN);
        int h = GetSystemMetrics(SM_CYSCREEN);
        CaptureRectToPng(0, 0, w, h, outPath);
    }
}
"@

Add-Type -TypeDefinition $csharpCode -ReferencedAssemblies @("System.Drawing.dll", "System.Windows.Forms.dll")
[PellicBenchHelper]::EnsureDpiAware()

$WM_APP = 0x8000
$kMsgStartCapture      = [uint32]($WM_APP + 1)
$kMsgShowGallery       = [uint32]($WM_APP + 2)
$kMsgHideGallery       = [uint32]($WM_APP + 3)
$kMsgTestCapture       = [uint32]($WM_APP + 4)
$kMsgExit              = [uint32]($WM_APP + 5)
$kMsgTestOpenEditor    = [uint32]($WM_APP + 6)
$kMsgTestCloseEditor   = [uint32]($WM_APP + 7)
$kMsgTestCancelCapture = [uint32]($WM_APP + 8)

function Wait-ForWindow {
    param(
        [int]$ProcessId,
        [string]$ClassName,
        [int]$TimeoutMs = 5000,
        [switch]$RequireVisible
    )
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    while ($sw.ElapsedMilliseconds -lt $TimeoutMs) {
        $hwnd = [PellicBenchHelper]::FindWindowByPidAndClass($ProcessId, $ClassName)
        if ($hwnd -ne [IntPtr]::Zero) {
            if (-not $RequireVisible -or [PellicBenchHelper]::IsWindowVisible($hwnd)) {
                return $hwnd
            }
        }
        Start-Sleep -Milliseconds 50
    }
    return [IntPtr]::Zero
}

function Wait-ForWindowGone {
    param(
        [int]$ProcessId,
        [string]$ClassName,
        [int]$TimeoutMs = 5000
    )
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    while ($sw.ElapsedMilliseconds -lt $TimeoutMs) {
        $hwnd = [PellicBenchHelper]::FindWindowByPidAndClass($ProcessId, $ClassName)
        if ($hwnd -eq [IntPtr]::Zero -or -not [PellicBenchHelper]::IsWindowVisible($hwnd)) {
            return $true
        }
        Start-Sleep -Milliseconds 100
    }
    return $false
}

function Sample-IdleMemory {
    param(
        [System.Diagnostics.Process]$Process,
        [string]$PhaseName,
        [int]$Seconds
    )
    $samples = New-Object System.Collections.Generic.List[object]
    Write-Host ("`n--- {0} ({1}s, 1Hz) ---" -f $PhaseName, $Seconds)
    for ($i = 1; $i -le $Seconds; $i++) {
        if ($Process.HasExited) {
            throw "Pellic.exe exited unexpectedly during $PhaseName (exit code: $($Process.ExitCode))."
        }
        $s = [PellicBenchHelper]::GetMemorySample($Process.Handle)
        $samples.Add($s)
        Write-Host ("  [{0,2}/{1,2}] PrivateWS={2:F2} MB | TotalWS={3:F2} MB | PrivateCommit={4:F2} MB" -f `
            $i, $Seconds, $s.PrivateWorkingSetMb, $s.TotalWorkingSetMb, $s.PrivateCommitMb)
        if ($i -lt $Seconds) {
            Start-Sleep -Seconds 1
        }
    }

    $pwsStats = $samples | Measure-Object -Property PrivateWorkingSetMb -Minimum -Average -Maximum
    $twsStats = $samples | Measure-Object -Property TotalWorkingSetMb -Minimum -Average -Maximum
    $pcStats  = $samples | Measure-Object -Property PrivateCommitMb -Minimum -Average -Maximum

    return [PSCustomObject]@{
        Phase        = $PhaseName
        Samples      = $samples
        Count        = $samples.Count
        PrivateWsMin = [double]$pwsStats.Minimum
        PrivateWsAvg = [double]$pwsStats.Average
        PrivateWsMax = [double]$pwsStats.Maximum
        TotalWsMin   = [double]$twsStats.Minimum
        TotalWsAvg   = [double]$twsStats.Average
        TotalWsMax   = [double]$twsStats.Maximum
        CommitAvg    = [double]$pcStats.Average
    }
}

function Assert-Condition {
    param(
        [bool]$Condition,
        [string]$Message
    )
    if ($Condition) {
        Write-Host ("[PASS] {0}" -f $Message) -ForegroundColor Green
        return $true
    } else {
        Write-Host ("[FAIL] {0}" -f $Message) -ForegroundColor Red
        return $false
    }
}

$argList = @(
    "--storage-dir=`"$storageDir`"",
    "--allow-multi-instance",
    "--enable-test-ipc",
    "--auto-hide-ms=2500"
)

Write-Host "Launching: $ExePath $($argList -join ' ')"
[int]$desktopErr = 0
$desktopOk = [PellicBenchHelper]::IsInputDesktopAccessible([ref]$desktopErr)
if (-not $desktopOk) {
    Write-Host ("[INFO] Input desktop is locked/disconnected (OpenInputDesktop Win32 error=$desktopErr). Raw desktop BitBlt tests will be SKIPPED (locked session); Gallery & Editor GDI+ E2E + PrintWindow + Idle RAM checks WILL still execute.") -ForegroundColor Yellow
}

$proc = Start-Process -FilePath $ExePath -ArgumentList $argList -PassThru

$allChecksPassed = $true
$phaseResults = New-Object System.Collections.Generic.List[object]
$moduleAuditPassed = $false
$loadedModuleNames = @()

try {
    $coordHwnd = Wait-ForWindow -ProcessId $proc.Id -ClassName "Pellic_Coordinator_Wnd" -TimeoutMs 8000
    if (-not (Assert-Condition ($coordHwnd -ne [IntPtr]::Zero) "Coordinator HWND found (PID $($proc.Id))")) {
        throw "Could not find Pellic_Coordinator_Wnd for PID $($proc.Id)."
    }

    # Wait 2.5s for startup + 1.5s follow-up idle trim.
    Start-Sleep -Milliseconds 2500

    # 1. Idle Phase 1 (Startup Idle)
    $phaseResults.Add((Sample-IdleMemory -Process $proc -PhaseName "Startup Idle" -Seconds 10))

    # 2. Capture E2E / Locked-Session Seed & Show Gallery
    $captureSizes = @(
        @{ W = 480; H = 300 },
        @{ W = 320; H = 240 },
        @{ W = 400; H = 260 }
    )

    if ($desktopOk) {
        Write-Host "`n--- Capture E2E (#1, #2, #3) ---"
        $clipSeqBefore = [PellicBenchHelper]::GetClipboardSequenceNumber()
        for ($idx = 0; $idx -lt $captureSizes.Count; $idx++) {
            $sz = $captureSizes[$idx]
            $lParamVal = (($sz.H -band 0xFFFF) -shl 16) -bor ($sz.W -band 0xFFFF)
            [long]$msgResult = 0
            $sent = [PellicBenchHelper]::SendMsgTimeout(
                $coordHwnd,
                $kMsgTestCapture,
                [IntPtr]1,
                [IntPtr]$lParamVal,
                10000,
                [ref]$msgResult)
            $ok = $sent -and ($msgResult -eq 1)
            $allChecksPassed = (Assert-Condition $ok ("Capture #$($idx + 1) ($($sz.W)x$($sz.H)) SendMessageTimeout returned 1")) -and $allChecksPassed
            if ($idx -lt ($captureSizes.Count - 1)) {
                Start-Sleep -Milliseconds 1100
            }
        }

        $jpgFiles = @(Get-ChildItem -LiteralPath $storageDir -Filter "*.jpg" -File | Sort-Object LastWriteTimeUtc -Descending)
        $allChecksPassed = (Assert-Condition ($jpgFiles.Count -eq 3) ("3 JPEG files created in e2e_tmp (found $($jpgFiles.Count))")) -and $allChecksPassed

        $validJpgs = ($jpgFiles.Count -eq 3)
        foreach ($f in $jpgFiles) {
            if ($f.Length -le 1000) {
                $validJpgs = $false
                Write-Host ("  Invalid size for {0}: {1} bytes" -f $f.Name, $f.Length) -ForegroundColor Red
            }
            $bytes = [System.IO.File]::ReadAllBytes($f.FullName)
            if ($bytes.Length -lt 2 -or $bytes[0] -ne 0xFF -or $bytes[1] -ne 0xD8) {
                $validJpgs = $false
                Write-Host ("  Invalid JPEG header for {0}" -f $f.Name) -ForegroundColor Red
            }
        }
        $allChecksPassed = (Assert-Condition $validJpgs "All 3 JPEG files have valid FF D8 header and size > 1000 bytes") -and $allChecksPassed

        $hasCfDib = [PellicBenchHelper]::IsClipboardFormatAvailable([PellicBenchHelper]::CF_DIB)
        $clipSeqAfter = [PellicBenchHelper]::GetClipboardSequenceNumber()
        $clipUpdated = ($clipSeqAfter -ne $clipSeqBefore)
        $allChecksPassed = (Assert-Condition ($hasCfDib -and $clipUpdated) ("Clipboard updated with CF_DIB (format=8, seq $clipSeqBefore -> $clipSeqAfter)")) -and $allChecksPassed
    } else {
        Write-Host "`n--- Capture E2E (Locked/Disconnected Desktop) ---"
        [long]$probeRes = 0
        $probeSent = [PellicBenchHelper]::SendMsgTimeout(
            $coordHwnd,
            $kMsgTestCapture,
            [IntPtr]1,
            [IntPtr](((300 -band 0xFFFF) -shl 16) -bor (480 -band 0xFFFF)),
            10000,
            [ref]$probeRes)
        if ($probeSent -and $probeRes -eq 0) {
            Write-Host "[SKIP] Raw desktop BitBlt (WM_APP+4) returned 0: SKIPPED (locked session)" -ForegroundColor Yellow
        } else {
            Write-Host "[SKIP] Raw desktop BitBlt (WM_APP+4): SKIPPED (locked session, err=$desktopErr)" -ForegroundColor Yellow
        }
        Write-Host "[SKIP] Clipboard CF_DIB live BitBlt check: SKIPPED (locked session)" -ForegroundColor Yellow

        [PellicBenchHelper]::SeedSampleJpegs($storageDir)
        $jpgFiles = @(Get-ChildItem -LiteralPath $storageDir -Filter "*.jpg" -File)
        $allChecksPassed = (Assert-Condition ($jpgFiles.Count -eq 3) ("Seeded 3 sample JPEGs in e2e_tmp for real Gallery/Editor E2E (found $($jpgFiles.Count))")) -and $allChecksPassed

        [long]$showGalleryRes = 0
        $sentShowGallery = [PellicBenchHelper]::SendMsgTimeout($coordHwnd, $kMsgShowGallery, [IntPtr]1, [IntPtr]::Zero, 10000, [ref]$showGalleryRes)
        $allChecksPassed = (Assert-Condition $sentShowGallery "WM_APP+2 (wParam=1, autoHide=2500ms) sent to Coordinator") -and $allChecksPassed
    }

    $galleryHwnd = Wait-ForWindow -ProcessId $proc.Id -ClassName "Pellic_Gallery_Wnd" -TimeoutMs 3000 -RequireVisible
    $allChecksPassed = (Assert-Condition ($galleryHwnd -ne [IntPtr]::Zero) "GalleryWindow HWND is visible and rendering thumbnails") -and $allChecksPassed

    if ($galleryHwnd -ne [IntPtr]::Zero) {
        Start-Sleep -Milliseconds 450
        $galleryPng = Join-Path $screenshotDir "gallery_live.png"
        $capGalleryOk = [PellicBenchHelper]::CaptureWindowViaPrintWindowToPng($galleryHwnd, $galleryPng)
        $galleryExists = $capGalleryOk -and (Test-Path -LiteralPath $galleryPng) -and ((Get-Item -LiteralPath $galleryPng).Length -gt 1000)
        $allChecksPassed = (Assert-Condition $galleryExists "Captured non-blank gallery_live.png via PrintWindow -> $galleryPng") -and $allChecksPassed
    }

    # 3. Auto-Hide Verification (auto-hide configured to 2500ms; wait 4.0s)
    Write-Host "`n--- Auto-Hide Verification ---"
    Start-Sleep -Milliseconds 4000
    $galleryGone = Wait-ForWindowGone -ProcessId $proc.Id -ClassName "Pellic_Gallery_Wnd" -TimeoutMs 1500
    $allChecksPassed = (Assert-Condition $galleryGone "GalleryWindow auto-hid and destroyed HWND within 4.0s") -and $allChecksPassed

    # 4. Idle Phase 2 (Post-Gallery Idle)
    Start-Sleep -Milliseconds 2000
    $phaseResults.Add((Sample-IdleMemory -Process $proc -PhaseName "Post-Gallery Idle" -Seconds 15))

    # 5. Editor E2E
    Write-Host "`n--- EditorWindow E2E ---"
    [long]$openEditorRes = 0
    $sentOpenEditor = [PellicBenchHelper]::SendMsgTimeout($coordHwnd, $kMsgTestOpenEditor, [IntPtr]::Zero, [IntPtr]::Zero, 10000, [ref]$openEditorRes)
    $allChecksPassed = (Assert-Condition ($sentOpenEditor -and $openEditorRes -eq 1) "WM_APP+6 Open Editor returned 1") -and $allChecksPassed

    $editorHwnd = Wait-ForWindow -ProcessId $proc.Id -ClassName "Pellic_Editor_Wnd" -TimeoutMs 3000 -RequireVisible
    $allChecksPassed = (Assert-Condition ($editorHwnd -ne [IntPtr]::Zero) "EditorWindow HWND is visible") -and $allChecksPassed

    if ($editorHwnd -ne [IntPtr]::Zero) {
        Start-Sleep -Milliseconds 600
        $editorPng = Join-Path $screenshotDir "editor_live.png"
        $capEditorOk = [PellicBenchHelper]::CaptureWindowViaPrintWindowToPng($editorHwnd, $editorPng)
        $editorExists = $capEditorOk -and (Test-Path -LiteralPath $editorPng) -and ((Get-Item -LiteralPath $editorPng).Length -gt 1000)
        $allChecksPassed = (Assert-Condition $editorExists "Captured non-blank editor_live.png via PrintWindow -> $editorPng") -and $allChecksPassed
    }

    [long]$closeEditorRes = 0
    $sentCloseEditor = [PellicBenchHelper]::SendMsgTimeout($coordHwnd, $kMsgTestCloseEditor, [IntPtr]::Zero, [IntPtr]::Zero, 10000, [ref]$closeEditorRes)
    $editorGone = Wait-ForWindowGone -ProcessId $proc.Id -ClassName "Pellic_Editor_Wnd" -TimeoutMs 3000
    $allChecksPassed = (Assert-Condition ($sentCloseEditor -and $closeEditorRes -eq 1 -and $editorGone) "WM_APP+7 Close Editor destroyed EditorWindow HWND") -and $allChecksPassed

    # 6. Idle Phase 3 (Post-Editor Idle)
    Start-Sleep -Milliseconds 2500
    $phaseResults.Add((Sample-IdleMemory -Process $proc -PhaseName "Post-Editor Idle" -Seconds 15))

    # 7. CaptureOverlay E2E (only when desktop is unlocked; otherwise SKIPPED)
    Write-Host "`n--- CaptureOverlay E2E ---"
    if ($desktopOk) {
        [long]$startCapRes = 0
        $sentStartCap = [PellicBenchHelper]::SendMsgTimeout($coordHwnd, $kMsgStartCapture, [IntPtr]::Zero, [IntPtr]::Zero, 10000, [ref]$startCapRes)
        $allChecksPassed = (Assert-Condition $sentStartCap "WM_APP+1 Start Capture succeeded") -and $allChecksPassed

        Start-Sleep -Milliseconds 500
        $overlayHwnd = Wait-ForWindow -ProcessId $proc.Id -ClassName "Pellic_CaptureOverlay_Wnd" -TimeoutMs 3000 -RequireVisible
        $allChecksPassed = (Assert-Condition ($overlayHwnd -ne [IntPtr]::Zero) "CaptureOverlay HWND is visible") -and $allChecksPassed

        if ($overlayHwnd -ne [IntPtr]::Zero) {
            $overlayPng = Join-Path $screenshotDir "overlay_live.png"
            $capOverlayOk = [PellicBenchHelper]::CaptureWindowViaPrintWindowToPng($overlayHwnd, $overlayPng)
            $overlayExists = $capOverlayOk -and (Test-Path -LiteralPath $overlayPng) -and ((Get-Item -LiteralPath $overlayPng).Length -gt 1000)
            $allChecksPassed = (Assert-Condition $overlayExists "Captured overlay_live.png via PrintWindow -> $overlayPng") -and $allChecksPassed
        }

        [long]$cancelCapRes = 0
        $sentCancelCap = [PellicBenchHelper]::SendMsgTimeout($coordHwnd, $kMsgTestCancelCapture, [IntPtr]::Zero, [IntPtr]::Zero, 10000, [ref]$cancelCapRes)
        $overlayGone = Wait-ForWindowGone -ProcessId $proc.Id -ClassName "Pellic_CaptureOverlay_Wnd" -TimeoutMs 3000
        $allChecksPassed = (Assert-Condition ($sentCancelCap -and $cancelCapRes -eq 1 -and $overlayGone) "WM_APP+8 Cancel Capture destroyed CaptureOverlay HWND") -and $allChecksPassed

        # Post-Overlay Idle (5s)
        Start-Sleep -Milliseconds 2500
        $phaseResults.Add((Sample-IdleMemory -Process $proc -PhaseName "Post-Overlay Idle" -Seconds 5))
    } else {
        Write-Host "[SKIP] CaptureOverlay live BitBlt (WM_APP+1): SKIPPED (locked session)" -ForegroundColor Yellow
    }

    # 7b. Screen recording session (separate child process; the tray must stay free of Media Foundation / D3D)
    Write-Host "`n--- Recording Session E2E ---"
    $kMsgTestStartRecording = [uint32]($WM_APP + 11)
    $beforeMp4 = @(Get-ChildItem -LiteralPath $storageDir -Filter "*.mp4" -ErrorAction SilentlyContinue).Count
    [long]$startRecRes = 0
    $sentStartRec = [PellicBenchHelper]::SendMsgTimeout($coordHwnd, $kMsgTestStartRecording, [IntPtr]::new(1500), [IntPtr]::new(320 + (240 * 65536)), 10000, [ref]$startRecRes)
    $allChecksPassed = (Assert-Condition ($sentStartRec -and $startRecRes -eq 1) "WM_APP+11 Start Recording launched the recorder process") -and $allChecksPassed
    $recChild = $null
    $recSw = [System.Diagnostics.Stopwatch]::StartNew()
    while ($recSw.ElapsedMilliseconds -lt 20000) {
        $recChild = @(Get-CimInstance Win32_Process -Filter "Name='Pellic.exe'" | Where-Object { $_.ParentProcessId -eq $proc.Id -and $_.CommandLine -like "*--record-session=*" })
        if ($recChild.Count -gt 0) { break }
        Start-Sleep -Milliseconds 100
    }
    if ($recChild -and $recChild.Count -gt 0) {
        $childPid = [int]$recChild[0].ProcessId
        $childProc = Get-Process -Id $childPid -ErrorAction SilentlyContinue
        if ($childProc) {
            [void]$childProc.WaitForExit(30000)
            $childExited = $childProc.HasExited
            if (-not $childExited) { Stop-Process -Id $childPid -Force -ErrorAction SilentlyContinue }
            $allChecksPassed = (Assert-Condition $childExited "Recorder process exited by itself (PID $childPid)") -and $allChecksPassed
        }
    }
    Start-Sleep -Milliseconds 1500
    $afterMp4 = @(Get-ChildItem -LiteralPath $storageDir -Filter "*.mp4" -ErrorAction SilentlyContinue)
    $allChecksPassed = (Assert-Condition ($afterMp4.Count -gt $beforeMp4) "Recording produced an MP4 in the storage folder") -and $allChecksPassed
    $phaseResults.Add((Sample-IdleMemory -Process $proc -PhaseName "Post-Recording Idle" -Seconds 10))

    # 8. Loaded Modules Audit
    Write-Host "`n--- Loaded Modules Audit (after overlay and recording session) ---"
    $proc.Refresh()
    $loadedModuleNames = @($proc.Modules | ForEach-Object { $_.ModuleName })
    # oleacc.dll is deliberately not forbidden here: the probe's MSAA use is delay-loaded and
    # called only in the --element-probe helper (the tray never calls it), but the editor's
    # pre-existing text-input framework (textinputframework.dll/TextShaping.dll) maps
    # oleacc.dll in the tray when the editor opens. UIAutomationCore.dll stays forbidden.
    $forbidden = @("d3d9.dll", "d3d10.dll", "d3d11.dll", "d3d12.dll", "dxgi.dll", "nvwgf2umx.dll", "amdxc64.dll", "WebView2Loader.dll", "mfplat.dll", "mf.dll", "mfcore.dll", "mfreadwrite.dll", "mfsensorgroup.dll", "mfmediaengine.dll", "evr.dll", "msmpeg2vdec.dll", "mfh264enc.dll", "mfh265enc.dll", "igd10iumd64.dll", "igd12umd64.dll", "igdumdim64.dll", "atidxx64.dll", "amdihk64.dll", "nvd3dumx.dll", "nvcuda.dll", "mmdevapi.dll", "audioses.dll", "UIAutomationCore.dll")
    $foundForbidden = @()
    foreach ($mod in $loadedModuleNames) {
        foreach ($bad in $forbidden) {
            if ($mod.Equals($bad, [System.StringComparison]::OrdinalIgnoreCase)) {
                $foundForbidden += $mod
            }
        }
    }
    $moduleAuditPassed = ($foundForbidden.Count -eq 0)
    $allChecksPassed = (Assert-Condition $moduleAuditPassed ("No forbidden GPU/Media Foundation/WASAPI/WebView2 DLLs loaded (checked $($loadedModuleNames.Count) modules; forbidden found: $($foundForbidden -join ', '))")) -and $allChecksPassed

    # 9. Clean Exit
    Write-Host "`n--- Clean Exit ---"
    [long]$exitRes = 0
    $sentExit = [PellicBenchHelper]::SendMsgTimeout($coordHwnd, $kMsgExit, [IntPtr]::Zero, [IntPtr]::Zero, 5000, [ref]$exitRes)
    $exited = $proc.WaitForExit(5000)
    $exitCode = if ($exited) { $proc.ExitCode } else { -1 }
    $allChecksPassed = (Assert-Condition ($sentExit -and $exited -and $exitCode -eq 0) ("Clean exit via WM_APP+5 (exited=$exited, exitCode=$exitCode)")) -and $allChecksPassed
}
finally {
    if ($proc -and -not $proc.HasExited) {
        Write-Warning "Stopping lingering Pellic.exe PID $($proc.Id)..."
        try {
            Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
            $proc.WaitForExit(3000) | Out-Null
        } catch {
            # Ignore
        }
    }
}

# Summary Table
Write-Host "`n================ Idle RAM Benchmark Summary ================"
Write-Host ("{0,-20} | {1,18} | {2,18} | {3,9}" -f "Phase", "Private WS (MB)", "Total WS (MB)", "CommitAvg")
Write-Host ("{0,-20} | {1,18} | {2,18} | {3,9}" -f "--------------------", "min / avg / max", "min / avg / max", "(MB)")
Write-Host ("-" * 74)

$allSamples = New-Object System.Collections.Generic.List[object]
foreach ($pr in $phaseResults) {
    foreach ($s in $pr.Samples) {
        $allSamples.Add($s)
    }
    $pwsStr = "{0:F2}/{1:F2}/{2:F2}" -f $pr.PrivateWsMin, $pr.PrivateWsAvg, $pr.PrivateWsMax
    $twsStr = "{0:F2}/{1:F2}/{2:F2}" -f $pr.TotalWsMin, $pr.TotalWsAvg, $pr.TotalWsMax
    Write-Host ("{0,-20} | {1,18} | {2,18} | {3,9:F2}" -f $pr.Phase, $pwsStr, $twsStr, $pr.CommitAvg)
}

$overallPws = $allSamples | Measure-Object -Property PrivateWorkingSetMb -Minimum -Average -Maximum
$overallTws = $allSamples | Measure-Object -Property TotalWorkingSetMb -Minimum -Average -Maximum
$overallCommit = $allSamples | Measure-Object -Property PrivateCommitMb -Average

Write-Host ("-" * 74)
$ovPwsStr = "{0:F2}/{1:F2}/{2:F2}" -f $overallPws.Minimum, $overallPws.Average, $overallPws.Maximum
$ovTwsStr = "{0:F2}/{1:F2}/{2:F2}" -f $overallTws.Minimum, $overallTws.Average, $overallTws.Maximum
Write-Host ("{0,-20} | {1,18} | {2,18} | {3,9:F2}" -f "OVERALL IDLE", $ovPwsStr, $ovTwsStr, $overallCommit.Average)
Write-Host ("============================================================" )

$ramPwsPass = ([double]$overallPws.Average -lt $MaxAvgIdlePrivateWsMb)
$ramTwsPass = ([double]$overallTws.Average -lt $MaxAvgIdleTotalWsMb)

$allChecksPassed = (Assert-Condition $ramPwsPass ("Overall Avg Idle Private WS ({0:F2} MB) < {1:F2} MB" -f $overallPws.Average, $MaxAvgIdlePrivateWsMb)) -and $allChecksPassed
$allChecksPassed = (Assert-Condition $ramTwsPass ("Overall Avg Idle Total WS ({0:F2} MB) < {1:F2} MB" -f $overallTws.Average, $MaxAvgIdleTotalWsMb)) -and $allChecksPassed

if (-not $allChecksPassed) {
    Write-Host "`nBENCHMARK / E2E RESULT: FAILED" -ForegroundColor Red
    exit 1
}

Write-Host "`nBENCHMARK / E2E RESULT: PASSED" -ForegroundColor Green
exit 0
