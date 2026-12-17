# The 32-bit WoW64 ntdll exports everything ntdll.spec does (see
# CMakeLists.txt), so the two export sets cannot drift apart, plus the
# NtWow64* services below. An export named here replaces the ntdll.spec one.
@ stdcall -arch=i386 NtWow64ReadVirtualMemory64(ptr long long ptr long long ptr)
@ stdcall -arch=i386 NtWow64WriteVirtualMemory64(ptr long long ptr long long ptr)
@ stdcall -arch=i386 NtWow64GetNativeSystemInformation(long ptr long ptr)
@ stdcall -arch=i386 ZwWow64GetNativeSystemInformation(long ptr long ptr) NtWow64GetNativeSystemInformation
@ stdcall RtlGetNativeSystemInformation(long ptr long ptr) NtWow64GetNativeSystemInformation
