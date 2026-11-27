## Summary

Describe what changed and why. Link any related issues.

## Checklist

- [ ] `ci/run-local.sh lint host` passes locally
- [ ] If touching `src/platform/imx6/`, `toolchain/`, or hardware paths: `ci/run-local.sh armel glibc` passes (`<= GLIBC_2.13`, `armel softfp`, no X11/GL `DT_NEEDED`)
- [ ] Real-time audio path changes include benchmarks (`tests/bench/`) and pass `tools/rt-lint.py`
- [ ] Module boundaries pass `tools/check-deps.py`
- [ ] Identity remains isolated in `cmake/ProjectIdentity.cmake` (`tools/check-identity.sh`)
- [ ] Clean-room verified (`tools/check-no-firmware.sh` — zero firmware, keys, `.UPD`, or proprietary assets)
- [ ] Updated `CHANGELOG.md` under `[Unreleased]`
