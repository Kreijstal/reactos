#!/usr/bin/env python3
"""Check linked ARM64 DLL import names and FEX entry points with llvm-readobj."""
import argparse
from pathlib import Path
import re
import subprocess


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("--guest", type=Path, help="i386 guest ntdll.dll")
    parser.add_argument("--readobj", default="llvm-readobj")
    parser.add_argument("--guest-kernel32", type=Path, help="i386 guest kernel32.dll")
    args = parser.parse_args()
    if args.guest_kernel32 and not args.guest:
        parser.error("--guest-kernel32 requires --guest")
    source = Path(__file__).resolve().parents[1] / "dll"
    files = {name + ".dll": args.build / "dll" / name / (name + ".dll")
             for name in ("ntdll", "wow64", "wow64win")}
    for name in ("wow64fex.dll", "arm64ecfex.dll"):
        files[name] = args.build / name

    def inspect(path, kind):
        return subprocess.check_output(
            [args.readobj, "--coff-" + kind, path], text=True)

    exports = {dll: set(re.findall(r"Name: (\S+)", inspect(path, "exports")))
               for dll, path in files.items()}

    def check(client, provider, symbols):
        missing = symbols - exports.get(provider.lower(), set())
        if not symbols or missing:
            raise SystemExit(f"{client} -> {provider}: missing {sorted(missing) or 'symbol table'}")
        print(f"{client} -> {provider}: {len(symbols)} resolved")

    for dll, path in files.items():
        if dll == "ntdll.dll":
            continue
        tables = re.findall(r"Name: (\S+)([^}]+)", inspect(path, "imports"))
        if not tables:
            raise SystemExit(f"{dll}: no import table")
        for provider, table in tables:
            check(dll, provider, set(re.findall(r"Symbol: (\S+)", table)))

    bridge = (source / "wow64/arm64/fex.c").read_text()
    check("WoW64 callbacks", "wow64fex.dll",
          {"BTCpu" + name for name in re.findall(r"RESOLVE\((\w+)\);", bridge)})
    loader = (source / "ntdll/chpe.c").read_text()
    check("CHPE callbacks", "arm64ecfex.dll",
          set(re.findall(r'ANSI_STRING \w+Name = RTL_CONSTANT_STRING\("(\w+)"\)', loader)))

    if args.guest:
        exports["guest"] = set(re.findall(r"Name: (\S+)", inspect(args.guest, "exports")))
        check("i386 startup", "guest", {"LdrInitializeThunk", "KiUserExceptionDispatcher",
                                       "KiUserApcDispatcher", "KiUserCallbackDispatcher",
                                       "RtlUserThreadStart"})

    if args.guest_kernel32:
        tables = re.findall(r"Name: (\S+)([^}]+)", inspect(args.guest_kernel32, "imports"))
        if not tables:
            raise SystemExit("i386 kernel32.dll: no import table")
        for provider, table in tables:
            if provider.lower() != "ntdll.dll":
                raise SystemExit(f"i386 kernel32.dll: unexpected provider {provider}")
            check("i386 kernel32.dll", "guest", set(re.findall(r"Symbol: (\S+)", table)))


if __name__ == "__main__":
    main()
