# Run a program at Low integrity under this account, as an agent runs, and print
# what it printed (stdout and stderr together), exiting with its exit code.
# Arguments is the rest of its command line, as written for Windows: quotes group.
param(
    [Parameter(Mandatory)][string]$Exe,
    [string]$Arguments = ''
)
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

public static class LowIntegrity {
    [StructLayout(LayoutKind.Sequential)]
    struct SID_AND_ATTRIBUTES { public IntPtr Sid; public uint Attributes; }
    [StructLayout(LayoutKind.Sequential)]
    struct TOKEN_MANDATORY_LABEL { public SID_AND_ATTRIBUTES Label; }
    [StructLayout(LayoutKind.Sequential)]
    struct SECURITY_ATTRIBUTES { public int nLength; public IntPtr lpSecurityDescriptor; public int bInheritHandle; }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct STARTUPINFO {
        public int cb; public string lpReserved, lpDesktop, lpTitle;
        public int dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
        public short wShowWindow, cbReserved2;
        public IntPtr lpReserved2, hStdInput, hStdOutput, hStdError;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct PROCESS_INFORMATION { public IntPtr hProcess, hThread; public int dwProcessId, dwThreadId; }

    [DllImport("advapi32.dll", SetLastError = true)]
    static extern bool OpenProcessToken(IntPtr process, uint access, out IntPtr token);
    [DllImport("advapi32.dll", SetLastError = true)]
    static extern bool DuplicateTokenEx(IntPtr token, uint access, IntPtr sa, int level, int type, out IntPtr copy);
    [DllImport("advapi32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool ConvertStringSidToSid(string s, out IntPtr sid);
    [DllImport("advapi32.dll")]
    static extern int GetLengthSid(IntPtr sid);
    [DllImport("advapi32.dll", SetLastError = true)]
    static extern bool SetTokenInformation(IntPtr token, int cls, ref TOKEN_MANDATORY_LABEL info, int length);
    [DllImport("advapi32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool CreateProcessAsUser(IntPtr token, string app, StringBuilder cmdline, IntPtr pa, IntPtr ta,
        bool inherit, uint flags, IntPtr env, string dir, ref STARTUPINFO si, out PROCESS_INFORMATION pi);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool CreatePipe(out IntPtr read, out IntPtr write, ref SECURITY_ATTRIBUTES sa, int size);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool SetHandleInformation(IntPtr h, uint mask, uint flags);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr CreateFile(string name, uint access, uint share, ref SECURITY_ATTRIBUTES sa,
        uint disposition, uint flags, IntPtr template);
    [DllImport("kernel32.dll")]
    static extern bool CloseHandle(IntPtr h);
    [DllImport("kernel32.dll")]
    static extern uint WaitForSingleObject(IntPtr h, uint ms);
    [DllImport("kernel32.dll")]
    static extern bool GetExitCodeProcess(IntPtr h, out uint code);
    [DllImport("kernel32.dll")]
    static extern IntPtr GetCurrentProcess();

    static void Check(bool ok, string what) {
        if (!ok) throw new Exception(what + " failed: error " + Marshal.GetLastWin32Error());
    }

    public static int Run(string cmdline, out string output) {
        IntPtr token, low, sid, read, write, nul;
        // TOKEN_ASSIGN_PRIMARY | TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ADJUST_DEFAULT
        Check(OpenProcessToken(GetCurrentProcess(), 0x0001 | 0x0002 | 0x0008 | 0x0080, out token), "OpenProcessToken");
        Check(DuplicateTokenEx(token, 0, IntPtr.Zero, 2, 1, out low), "DuplicateTokenEx");
        CloseHandle(token);
        Check(ConvertStringSidToSid("S-1-16-4096", out sid), "ConvertStringSidToSid");
        TOKEN_MANDATORY_LABEL tml = new TOKEN_MANDATORY_LABEL();
        tml.Label.Sid = sid;
        tml.Label.Attributes = 0x20; // SE_GROUP_INTEGRITY
        Check(SetTokenInformation(low, 25, ref tml, Marshal.SizeOf(tml) + GetLengthSid(sid)), "SetTokenInformation");

        SECURITY_ATTRIBUTES sa = new SECURITY_ATTRIBUTES();
        sa.nLength = Marshal.SizeOf(sa);
        sa.bInheritHandle = 1;
        Check(CreatePipe(out read, out write, ref sa, 0), "CreatePipe");
        SetHandleInformation(read, 1, 0);
        // GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING
        nul = CreateFile("NUL", 0x80000000, 3, ref sa, 3, 0, IntPtr.Zero);

        STARTUPINFO si = new STARTUPINFO();
        si.cb = Marshal.SizeOf(si);
        si.dwFlags = 0x100; // STARTF_USESTDHANDLES
        si.hStdInput = nul;
        si.hStdOutput = write;
        si.hStdError = write;
        PROCESS_INFORMATION pi;
        // CREATE_NO_WINDOW: a console of its own that is never shown.
        Check(CreateProcessAsUser(low, null, new StringBuilder(cmdline), IntPtr.Zero, IntPtr.Zero, true,
            0x08000000, IntPtr.Zero, null, ref si, out pi), "CreateProcessAsUser");
        CloseHandle(write);
        CloseHandle(nul);
        CloseHandle(low);

        using (FileStream fs = new FileStream(new SafeFileHandle(read, true), FileAccess.Read)) {
            output = new StreamReader(fs, Encoding.Default).ReadToEnd();
        }
        WaitForSingleObject(pi.hProcess, 0xFFFFFFFF);
        uint code;
        GetExitCodeProcess(pi.hProcess, out code);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        return (int)code;
    }
}
'@
$output = ''
$code = [LowIntegrity]::Run("`"$Exe`" $Arguments", [ref]$output)
[Console]::Out.Write($output)
exit $code
