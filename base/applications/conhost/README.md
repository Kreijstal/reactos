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
input records. A separate worker sends changed screen rows, colors and cursor
position as UTF-8 and VT sequences. A third worker handles resize and clear
signals independently of blocked I/O on the text pipes. Closing the signal
pipe requests shutdown of the attached console.

The current host samples the screen buffer. Output which scrolls off between
samples can be lost. Mouse reporting, full VT key handling and terminal
scrollback are incomplete.

Run `kernel32_apitest.exe PseudoConsole` on a Windows 10 target to exercise
client attachment, standard handles, suspended process image queries, input,
UTF-8 output, resizing and shutdown with a live client.
