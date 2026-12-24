# ReactOS headless console host

Builds with `DLL_EXPORT_VERSION >= 0x0A00` include `conhost.exe`, register
`condrv.sys` and export `CreatePseudoConsole`, `ResizePseudoConsole` and
`ClosePseudoConsole`. Boot the matching system hive with these binaries.

Each `\Device\ConDrv\Server` open creates a separate session. The host
allocates a hidden CSRSS console and registers its process ID on the server
handle. A launcher opens a relative `Reference` and supplies the pseudoconsole
through `PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE`. Kernel32 duplicates the
reference into the child even when ordinary handle inheritance is disabled.
The child uses it to attach to the host's console during process startup.
CSRSS handles console reads, line editing and control events.

The host translates UTF-8 input and common VT navigation sequences to console
input records. With virtual terminal input enabled, the host passes escape
sequences through as characters. A separate worker sends changed screen rows, colors and cursor
position as UTF-8 and VT sequences. A third worker handles resize and clear
signals independently of blocked I/O on the text pipes. Closing the signal
pipe requests shutdown of the attached console.

The headless console starts with virtual terminal output processing enabled.
CSRSS interprets cursor positioning, erasing, visibility and SGR colors in the
same screen buffer used by Win32 console APIs. Each buffer retains its own
parser state across writes. RGB and indexed colors use the nearest console
palette entry. Applications can turn processing off with SetConsoleMode.

The host samples the screen buffer. CSRSS keeps the rows that scroll off in
between and hands them over together with the screen (`ConsolepGetPtyOutput`).
The host scrolls them through the terminal, so they reach its history. When the
host falls behind because nobody reads its output, programs wait in their
writes. Alternate screens, terminal queries, mouse reporting and full VT key
handling are incomplete.

Run `kernel32_apitest.exe PseudoConsole` on a Windows 10 target to exercise
client attachment, standard handles, suspended process image queries, input,
UTF-8 output, split VT sequences, delayed line wrapping, fast scrolling output, resizing and shutdown
with a live client.
