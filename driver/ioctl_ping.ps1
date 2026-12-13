# ============================================================================
# ioctl_ping.ps1 - verify crsed_rw.sys without launching the game.
#
#   1) open   \\.\WinCacheMgr
#   2) ping   IOCTL 0x22200C  -> expects magic 'CSDR'
#   3) read   IOCTL 0x222004  -> read 'MZ' from THIS powershell process image
#   4) write  IOCTL 0x222008  -> write/read roundtrip on a heap buffer we own
#
# The write test never touches an image page (image pages are read-only, a
# kernel write to them faults and would look like a broken channel).
#
# usage (admin):
#   powershell -ExecutionPolicy Bypass -File driver\ioctl_ping.ps1
#
# ASCII only on purpose: PS 5.1 reads .ps1 as GBK when there is no BOM.
# NOTE: use decimal access masks - in PS 5.1 the literal 0x80000000 parses as a
# negative Int32 and the [uint32] cast then fails ("too large or small").
# ============================================================================

param(
    [string]$Device = '\\.\WinCacheMgr'
)

$ErrorActionPreference = 'Stop'

$cs = @'
using System;
using System.Runtime.InteropServices;

public static class CrsdIo {
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern IntPtr CreateFileW(string lpFileName, uint dwDesiredAccess, uint dwShareMode,
        IntPtr lpSecurityAttributes, uint dwCreationDisposition, uint dwFlagsAndAttributes, IntPtr hTemplateFile);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool DeviceIoControl(IntPtr hDevice, uint dwIoControlCode,
        byte[] lpInBuffer, uint nInBufferSize, byte[] lpOutBuffer, uint nOutBufferSize,
        out uint lpBytesReturned, IntPtr lpOverlapped);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool CloseHandle(IntPtr hObject);
}
'@
Add-Type -TypeDefinition $cs -Language CSharp | Out-Null

$IOCTL_READ  = [uint32]0x222004
$IOCTL_WRITE = [uint32]0x222008
$IOCTL_PING  = [uint32]0x22200C

$GENERIC_READ   = [uint32]2147483648    # 0x80000000
$GENERIC_WRITE  = [uint32]1073741824    # 0x40000000
$OPEN_EXISTING  = [uint32]3
$SHARE_ALL      = [uint32]3             # FILE_SHARE_READ | FILE_SHARE_WRITE

$SELF = $PID

function Show-Win32([string]$what) {
    $e = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
    Write-Host ("  {0} FAILED  win32={1}" -f $what, $e)
    switch ($e) {
        2       { Write-Host "  -> device not found: driver not loaded (sc query CrsedRw / sc start CrsedRw)" }
        3       { Write-Host "  -> path not found: driver not loaded" }
        5       { Write-Host "  -> access denied: run as administrator" }
        87      { Write-Host "  -> invalid parameter: IOCTL code or buffer layout mismatch" }
        998     { Write-Host "  -> invalid address: driver reached the target but the VA was not mapped" }
        1784    { Write-Host "  -> user buffer not valid for this IOCTL" }
        default { }
    }
}

# Fills a 24-byte RW_HDR in place: { u32 pid, u32 flags, u64 va, u64 size }
function Set-Header([byte[]]$buf, [uint32]$targetPid, [uint64]$va, [uint64]$size) {
    [BitConverter]::GetBytes($targetPid).CopyTo($buf, 0)
    [BitConverter]::GetBytes([uint32]0).CopyTo($buf, 4)
    [BitConverter]::GetBytes($va).CopyTo($buf, 8)
    [BitConverter]::GetBytes($size).CopyTo($buf, 16)
}

# ---------------------------------------------------------------- 1) open
$h = [CrsdIo]::CreateFileW($Device, ($GENERIC_READ -bor $GENERIC_WRITE), $SHARE_ALL, [IntPtr]::Zero, $OPEN_EXISTING, [uint32]0, [IntPtr]::Zero)
if ($h.ToInt64() -eq -1 -or $h -eq [IntPtr]::Zero) {
    Show-Win32 "open $Device"
    exit 1
}
Write-Host ("[1/4] open   OK   {0}" -f $Device)

# ---------------------------------------------------------------- 2) ping
$outPing = New-Object byte[] 16
$ret = [uint32]0
if (-not [CrsdIo]::DeviceIoControl($h, $IOCTL_PING, $null, [uint32]0, $outPing, [uint32]16, [ref]$ret, [IntPtr]::Zero)) {
    Show-Win32 "ping 0x22200C"
} else {
    $magic = [BitConverter]::ToUInt32($outPing, 0)
    $ver   = [BitConverter]::ToUInt32($outPing, 4)
    $hsz   = [BitConverter]::ToUInt32($outPing, 8)
    $mx    = [BitConverter]::ToUInt32($outPing, 12)
    $tag   = [Text.Encoding]::ASCII.GetString($outPing, 0, 4)
    if ($magic -eq 0x52445343) {
        Write-Host ("[2/4] ping   OK   magic='{0}' ver={1} hdr={2} maxXfer={3}" -f $tag, $ver, $hsz, $mx)
        if ($hsz -ne 24) { Write-Host "  WARNING: header size is not 24 - console layout will not match" }
    } else {
        Write-Host ("[2/4] ping   BAD  magic=0x{0:X8} (expected 0x52445343 'CSDR')" -f $magic)
        Write-Host "  -> something else owns this device name, or an older crsed_rw.sys is loaded"
    }
}

# ---------------------------------------------------------------- 3) read 'MZ' from our own image
$base = [int64]0
try { $base = (Get-Process -Id $SELF).MainModule.BaseAddress.ToInt64() } catch { }

if ($base -eq 0) {
    Write-Host "[3/4] read   SKIP (cannot resolve own module base)"
} else {
    $total = 24 + 2
    $inBuf = New-Object byte[] $total
    $outBuf = New-Object byte[] $total
    Set-Header $inBuf ([uint32]$SELF) ([uint64]$base) ([uint64]2)

    if (-not [CrsdIo]::DeviceIoControl($h, $IOCTL_READ, $inBuf, [uint32]$total, $outBuf, [uint32]$total, [ref]$ret, [IntPtr]::Zero)) {
        Show-Win32 "read 0x222004"
    } elseif ($outBuf[24] -eq 0x4D -and $outBuf[25] -eq 0x5A) {
        Write-Host ("[3/4] read   OK   pid={0} base=0x{1:X} -> 'MZ'" -f $SELF, $base)
    } else {
        Write-Host ("[3/4] read   BAD  got {0:X2} {1:X2} (expected 4D 5A)" -f $outBuf[24], $outBuf[25])
        Write-Host "  -> header/offset layout mismatch between console and driver"
    }
}

# ---------------------------------------------------------------- 4) write/read roundtrip on a heap buffer
$ptr = [Runtime.InteropServices.Marshal]::AllocHGlobal(64)
try {
    $pattern = [uint64]0x1122334455667788
    $total = 24 + 8

    $wBuf = New-Object byte[] $total
    Set-Header $wBuf ([uint32]$SELF) ([uint64]$ptr.ToInt64()) ([uint64]8)
    [BitConverter]::GetBytes($pattern).CopyTo($wBuf, 24)

    $scratch = New-Object byte[] $total
    $wOk = [CrsdIo]::DeviceIoControl($h, $IOCTL_WRITE, $wBuf, [uint32]$total, $scratch, [uint32]$total, [ref]$ret, [IntPtr]::Zero)
    if (-not $wOk) {
        Show-Win32 "write 0x222008"
    } else {
        $rBuf = New-Object byte[] $total
        Set-Header $rBuf ([uint32]$SELF) ([uint64]$ptr.ToInt64()) ([uint64]8)
        $back = New-Object byte[] $total
        if (-not [CrsdIo]::DeviceIoControl($h, $IOCTL_READ, $rBuf, [uint32]$total, $back, [uint32]$total, [ref]$ret, [IntPtr]::Zero)) {
            Show-Win32 "read-back 0x222004"
        } else {
            $got = [BitConverter]::ToUInt64($back, 24)
            if ($got -eq $pattern) {
                Write-Host ("[4/4] write  OK   roundtrip 0x{0:X16} at 0x{1:X}" -f $got, $ptr.ToInt64())
            } else {
                Write-Host ("[4/4] write  BAD  read back 0x{0:X16} (expected 0x{1:X16})" -f $got, $pattern)
            }
        }
    }
} finally {
    [Runtime.InteropServices.Marshal]::FreeHGlobal($ptr)
}

[void][CrsdIo]::CloseHandle($h)
Write-Host "done."
