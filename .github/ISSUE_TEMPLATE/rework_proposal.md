---
name: Rework proposal
about: Propose or track a LiveSP16 rework feature, Track Machine, or hardware optimization
title: "[Rework]: "
labels: enhancement, type:rework
---

## Area

- [ ] Audio & DSP (`area:audio-dsp`)
- [ ] GPU & UI (`area:gpu-ui`)
- [ ] Hardware HAL (`area:hardware-hal`)
- [ ] Stage Security & Resilience (`area:security-stage`)
- [ ] Toolchain & CI (`area:toolchain-ci`)

## Summary

Describe the proposed capability or change and how it aligns with `docs/ARCHITECTURE-VISION.md` and `docs/HARDWARE-INVARIANTS.md`.

## Real-Time, RAM & VRAM Impact

- **Audio Thread RT Safety:** (Zero allocs/locks/I/O verified by `tools/rt-lint.py`)
- **DDR3 Footprint Impact:** (Within `<= 720 MiB` budget)
- **Vivante VRAM Impact:** (Within `8.59 - 9.64 MiB <= SZ_16M`)

## Verification Plan

- Unit / snapshot / benchmark tests (`ci/run-local.sh lint host`)
- Hardware / `armel` ABI verification (`ci/run-local.sh armel glibc`)
