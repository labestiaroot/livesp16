## Summary
<!-- Briefly describe what this PR changes and why. -->

## Target Track
- [ ] `two-layer` (**SP16:LIVE**)
- [ ] `main` (**Classic Base**)
- [ ] Hardware/HAL/OS/GPU fix (`sync:twl` or `sync:base` label applied if cherry-picking across tracks)

## Verification Checklist
- [ ] Architecture & RT lints pass (`python3 tools/lint/check-deps.py`, `lint-specifics.py`, `rt-lint.py`)
- [ ] Host build & tests pass (`cmake --preset linux-gcc -DAPP_SANITIZERS=ON`, `ctest --preset linux-gcc`, `scripts/smoke-boot.sh`)
- [ ] Hardware cross-build passes if platform/DSP/ABI touched (`scripts/unit-build.sh`, `scripts/armel-check.sh`)
- [ ] Clean-room & secret hygiene verified (zero proprietary firmware/keys, zero RFC 1918 LAN IPs, zero host paths)
- [ ] Documentation / `CHANGELOG.md` updated if user-facing behavior changed
