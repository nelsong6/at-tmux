# Make the tmux server PID fault inside one of its own functions, for
# regress/win32-crash-log.sh: a new thread runs xstrdup on a bad pointer. Exe is
# a tmux.exe of the same build, with its PDB beside it, where this finds the
# function; the server's crash handler has to find the PDB by itself. It returns
# once the server has ended, so its crash log is finished: the server's own
# handler writes it before the process goes, and ordos-wer.dll, in Windows' error
# reporting, writes a fail-fast's while the process waits for it (TMUX-260: the
# test read the log as it appeared, and in CI once read it unfinished).
param([int]$Id, [string]$Exe, [string]$Function = 'xstrdup', [int]$TimeoutMs = 60000)

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class Crash {
    [DllImport("kernel32.dll")] public static extern IntPtr GetCurrentProcess();
    [DllImport("kernel32.dll", SetLastError = true)] public static extern IntPtr OpenProcess(uint access, bool inherit, int pid);
    [DllImport("kernel32.dll", SetLastError = true)] public static extern IntPtr CreateRemoteThread(IntPtr proc, IntPtr attrs, UIntPtr stack, IntPtr start, IntPtr param, uint flags, IntPtr id);
    [DllImport("kernel32.dll", SetLastError = true)] public static extern uint WaitForSingleObject(IntPtr handle, uint ms);
    [DllImport("dbghelp.dll", SetLastError = true)] public static extern bool SymInitialize(IntPtr proc, string path, bool invade);
    [DllImport("dbghelp.dll", SetLastError = true)] public static extern ulong SymLoadModuleEx(IntPtr proc, IntPtr file, string image, string module, ulong dllBase, uint size, IntPtr data, uint flags);
    [DllImport("dbghelp.dll", SetLastError = true)] public static extern bool SymFromName(IntPtr proc, string name, byte[] symbol);
}
'@

$me = [Crash]::GetCurrentProcess()
if (-not [Crash]::SymInitialize($me, (Split-Path $Exe), $false)) { throw 'SymInitialize failed' }
$base = [Crash]::SymLoadModuleEx($me, [IntPtr]::Zero, $Exe, $null, 0, 0, [IntPtr]::Zero, 0)
if ($base -eq 0) { throw 'SymLoadModuleEx failed' }

# SYMBOL_INFO: SizeOfStruct at 0, Address at 56, Name at 84.
$symbol = New-Object byte[] 512
[BitConverter]::GetBytes([uint32]88).CopyTo($symbol, 0)
$symbol[80] = 64
if (-not [Crash]::SymFromName($me, $Function, $symbol)) { throw "no $Function in the PDB" }
$rva = [BitConverter]::ToUInt64($symbol, 56) - $base

$start = [IntPtr]([Int64](Get-Process -Id $Id).MainModule.BaseAddress + [Int64]$rva)
# What CreateRemoteThread needs, and SYNCHRONIZE: this handle, opened before the
# crash, waits on this process, never a later one given the same ID.
$proc = [Crash]::OpenProcess(0x10043A, $false, $Id)
if ($proc -eq [IntPtr]::Zero) { throw 'OpenProcess failed' }
if ([Crash]::CreateRemoteThread($proc, [IntPtr]::Zero, [UIntPtr]::Zero, $start, [IntPtr]1, 0, [IntPtr]::Zero) -eq [IntPtr]::Zero) { throw 'CreateRemoteThread failed' }
if ([Crash]::WaitForSingleObject($proc, $TimeoutMs) -ne 0) { throw "the server did not end within $TimeoutMs ms of its crash" }
