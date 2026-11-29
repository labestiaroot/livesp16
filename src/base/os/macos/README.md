# base/os/macos — reserved

Not implemented yet (plan §13.3, decision D9). A macOS port implements every service header of `base/os/` here,
reusing `base/os/posix/` where it applies (pthread, dlopen, sockets, rename/fsync). Known differences to cover:
`WaitWord` → `os_sync_wait_on_address`, `Event`/`Poller`/`Timer` → kqueue, `Thread` real-time → time-constraint
policy / audio workgroups, `File::syncFile` → `F_FULLFSYNC`, `Paths` → `~/Library/...`.

Nothing outside `base/os/macos/` and `platform/macos/` may change for the port.
