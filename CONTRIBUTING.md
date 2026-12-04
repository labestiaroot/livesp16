# Contributing

Bug reports, feature ideas, and pull requests are always welcome! For larger changes or questions about how something
works, please open an issue first to discuss it.

## Reporting bugs

[Open an issue](https://github.com/labestiaroot/livesp16/issues/new) and include:
- your `livesp16` version,
- whether you are running on the SP-16 hardware or on Linux desktop, and
- step-by-step instructions to reproduce the issue.

If the problem happened on the SP-16, please attach `bootmenu.log` from the root of your USB stick—it captures the
app's runtime output as well.

## Pull requests & local checks

Small, focused pull requests with tests are easiest to review. Every change must pass the CI pipeline
(`.github/workflows/ci.yml`), so please run the checks that match your changes before opening a PR:

- **Architecture & real-time lint (`lint` job):**
  ```bash
  python3 tools/lint/check-deps.py
  python3 tools/lint/lint-specifics.py
  python3 tools/lint/rt-lint.py
  ```
- **Desktop & headless builds, sanitizers, and boot smoke (`build` job):**
  ```bash
  cmake --preset linux-gcc -DAPP_SANITIZERS=ON
  cmake --build --preset linux-gcc -j"$(nproc)"
  ctest --preset linux-gcc -LE "^unit:(midi|sync)$" --parallel "$(nproc)"
  ctest --preset linux-gcc -L "^unit:(midi|sync)$"
  scripts/smoke-boot.sh build/linux-gcc/src/app/livesp16 --display=none

  cmake --preset headless -DAPP_SANITIZERS=ON
  cmake --build --preset headless -j"$(nproc)"
  ctest --preset headless -LE "^unit:(midi|sync)$" --parallel "$(nproc)"
  ctest --preset headless -L "^unit:(midi|sync)$"
  scripts/smoke-boot.sh build/headless/src/app/livesp16 --display=none
  ```
- **CLAP SDK example (`sdk` job):**
  ```bash
  cmake -S sdk/sp16-clap -B build/sdk -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS=-Werror
  cmake --build build/sdk
  sdk/sp16-clap/check-plugin.sh build/sdk/sp16_example_synth.clap
  ```
- **Hardware `armel` cross-build & NEON parity (`armel` job, requires Docker):**
  ```bash
  scripts/unit-build.sh                 # builds unit-armel and verifies <= GLIBC_2.13 compatibility
  bash scripts/armel-check.sh           # builds armel-headless and runs NEON parity & qemu-arm tests
  ```
  When touching `src/app/` or `resources/icons/`, also verify the embedded app metadata via
  `python3 tools/gen/gen_app_info.py --check build/unit-armel/src/app/livesp16` inside the toolchain container.

## Code guidelines

- **Real-time audio thread:** Never allocate memory, acquire locks, or perform file/console I/O on the audio thread
  (`tools/lint/rt-lint.py` checks this). When modifying audio-path code, add or update a benchmark under
  `tests/bench/` (`bench_fx`, `bench_engine`, `bench_decode`, `bench_plugin` in `linux-release`) and verify it stays
  within the CI regression gate (`<= 20%` and `< 100 ns`).
- **Modular architecture:** Modules may only depend on layers below them (`tools/lint/check-deps.py`). New screens,
  effects, and controllers register themselves without modifying shared files, and `tools/lint/lint-specifics.py`
  enforces OS header isolation, macro boundaries, and literal limits.
- **Commit messages:** Use an imperative subject line of at most 72 characters; explain *why* in the body.
- **Clean-room rule (no firmware):** Never commit proprietary firmware, encryption keys, update files, disk images,
  hardware recordings, or anything derived from disassembly. All test data must be generated or open-source.

## Licence of contributions

freesp16 is dual-licensed: AGPL-3.0-only, and a commercial licence sold by the copyright holder
([LICENSING.md](LICENSING.md)). So that both stay possible, by submitting a contribution you:

1. license it under AGPL-3.0-only, like the rest of the code (contributions to `sdk/sp16-clap` under MIT);
2. grant technopop, the project's copyright holder, a perpetual, worldwide, non-exclusive, royalty-free, irrevocable
   licence to use, copy, modify, distribute, sublicense and relicense it, including under commercial licence terms;
3. confirm that you wrote it, or otherwise have the right to grant these licences, and that it contains no code under
   a licence that would prevent them.

You keep the copyright of your contribution and may use it as you like.
