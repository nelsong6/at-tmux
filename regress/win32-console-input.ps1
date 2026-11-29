# Put bytes into the input of the console process ProcessId runs in, as key
# events, so they reach what reads it exactly as given: what a pseudo-console
# is fed goes through its own parser first, which keeps or drops a sequence
# that is not finished yet. Hex is the bytes, two digits each, in pieces split
# by commas. With WaitLog, each piece but the last is followed by a wait until
# that file has grown a line matching WaitFor since the piece went in (a tmux
# server's -v log saying it has read the piece and is waiting for the rest);
# it fails if none comes in 10 seconds, and puts the next piece in anyway.
param(
    [Parameter(Mandatory)][int]$ProcessId,
    [Parameter(Mandatory)][string]$Hex,
    [string]$WaitLog = '',
    [string]$WaitFor = ''
)
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class ConsoleInput {
    [StructLayout(LayoutKind.Explicit, CharSet = CharSet.Unicode)] struct INPUT_RECORD {
        [FieldOffset(0)] public ushort type;
        [FieldOffset(4)] public int down;
        [FieldOffset(8)] public ushort repeat;
        [FieldOffset(10)] public ushort vk;
        [FieldOffset(12)] public ushort scan;
        [FieldOffset(14)] public char ch;
        [FieldOffset(16)] public uint state;
    }
    [DllImport("kernel32.dll")] static extern bool FreeConsole();
    [DllImport("kernel32.dll")] static extern bool AttachConsole(int pid);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr CreateFileW(string n, uint a, uint s, IntPtr sa, uint c, uint f, IntPtr t);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool WriteConsoleInputW(IntPtr h, INPUT_RECORD[] r, int n, out int w);
    static IntPtr h = IntPtr.Zero;
    public static string Attach(int pid) {
        FreeConsole();
        if (!AttachConsole(pid))
            return "cannot attach to the console of " + pid + ": " + Marshal.GetLastWin32Error();
        h = CreateFileW("CONIN$", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
        return "";
    }
    public static string Send(byte[] bytes) {
        var r = new INPUT_RECORD[bytes.Length];
        for (int i = 0; i < bytes.Length; i++) {
            r[i].type = 1; r[i].down = 1; r[i].repeat = 1; r[i].ch = (char)bytes[i];
        }
        int w;
        if (!WriteConsoleInputW(h, r, r.Length, out w))
            return "cannot write the console's input: " + Marshal.GetLastWin32Error();
        return w == r.Length ? "" : "wrote " + w + " of " + r.Length;
    }
}
'@

# The size of the log now, or 0 before it exists.
function LogSize {
	if (-not $WaitLog -or -not (Test-Path -LiteralPath $WaitLog)) { return 0 }
	return (Get-Item -LiteralPath $WaitLog).Length
}

# Whether the log has a line matching WaitFor past byte $from. The server
# keeps it open, so it is read shared.
function LogHas($from) {
	if (-not (Test-Path -LiteralPath $WaitLog)) { return $false }
	$f = [IO.File]::Open($WaitLog, 'Open', 'Read', 'ReadWrite')
	try {
		if ($f.Length -le $from) { return $false }
		[void]$f.Seek($from, 'Begin')
		$text = (New-Object IO.StreamReader($f)).ReadToEnd()
	} finally { $f.Dispose() }
	return $text -match $WaitFor
}

$err = [ConsoleInput]::Attach($ProcessId)
if ($err) { [Console]::Error.WriteLine($err); exit 1 }
$pieces = $Hex.Split(',')
$status = 0
for ($p = 0; $p -lt $pieces.Count; $p++) {
	$piece = $pieces[$p]
	$from = LogSize
	$bytes = [byte[]]@(for ($i = 0; $i -lt $piece.Length; $i += 2) { [Convert]::ToByte($piece.Substring($i, 2), 16) })
	$err = [ConsoleInput]::Send($bytes)
	if ($err) { [Console]::Error.WriteLine($err); exit 1 }
	if ($p -eq $pieces.Count - 1 -or -not $WaitLog) { continue }
	$sw = [Diagnostics.Stopwatch]::StartNew()
	while (-not (LogHas $from)) {
		if ($sw.ElapsedMilliseconds -gt 10000) {
			[Console]::Error.WriteLine("no line matching '$WaitFor' after piece $($p + 1)")
			$status = 2
			break
		}
		Start-Sleep -Milliseconds 5
	}
}
exit $status
