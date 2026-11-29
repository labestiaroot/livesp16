# base/os/windows — reserved

Not implemented yet (plan §13.3, decision D9). A Windows port implements every service header of `base/os/` here:
`WaitWord` → `WaitOnAddress`, `Event` → event objects, `Poller` → `WaitForMultipleObjects`, `Thread` → Win32 threads
with MMCSS for real-time roles, `File` → `ReplaceFileW` / `FlushFileBuffers`, `DynLib` → `LoadLibraryW`, `Paths` →
known folders. Build with MSVC or clang-cl.

Nothing outside `base/os/windows/` and `platform/windows/` may change for the port.
