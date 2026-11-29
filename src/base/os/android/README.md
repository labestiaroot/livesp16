# base/os/android — reserved

Not implemented yet (plan §13.3, decision D9). Android runs a Linux kernel with bionic: most of `base/os/posix/` and
parts of `base/os/linux/` (futex, eventfd, epoll, timerfd) should be reusable; the differences (paths from the app
context, no `mlockall`, thread priorities through the platform) go here.

Nothing outside `base/os/android/` and `platform/android/` may change for the port.
