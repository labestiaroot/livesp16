# Contributing

Bug reports, ideas and pull requests are welcome. For bigger changes, or to ask how something works, open an issue
first.

- **Bugs:** [open an issue](https://github.com/labestiaroot/livesp16/issues/new) with the `livesp16` version, whether it
  runs on the instrument or on Linux, and how to reproduce it. On the instrument, attach `bootmenu.log` from the stick: it
  holds the app's output too.
- **Pull requests:** small, focused changes with tests are easiest to review. Every change must pass the full CI
  pipeline (`.github/workflows/ci.yml`). Before opening a PR, run the local checks matching your change:
  - **Architecture & RT lint (`lint` job):**
    ```bash
    python3 tools/lint/check-deps.py
    python3 tools/lint/lint-specifics.py
    python3 tools/lint/rt-lint.py
    ```
  - **Host builds, sanitizers & boot smoke (`build` job — `linux-gcc`, `linux-clang`, `headless`):**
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
    scripts/unit-build.sh                 # builds unit-armel & runs toolchain/check-glibc.sh (<= GLIBC_2.13)
    bash scripts/armel-check.sh           # builds armel-headless, checks glibc, runs NEON parity & qemu-arm tests
    ```
    When touching `src/app/` or `resources/icons/`, also verify `.note.appinfo` via
    `python3 tools/gen/gen_app_info.py --check build/unit-armel/src/app/livesp16` inside the toolchain container.
- **Audio thread:** new audio-path code adds a benchmark under `tests/bench/` (`bench_fx`, `bench_engine`,
  `bench_decode`, `bench_plugin` in `linux-release`) and stays within the CI regression gate (`<= 20%` and
  `< 100 ns`). No allocation, locks, or I/O on the audio thread: the tests and `tools/lint/rt-lint.py` check this.
- **Modules:** a module only depends on the modules below it (`tools/lint/check-deps.py`). New screens, effects and
  controllers register themselves instead of editing shared files, and `tools/lint/lint-specifics.py` enforces OS
  header isolation, OS macro boundaries, and bounded literal/string counts.
- **Commit messages:** an imperative subject of at most 72 characters; the body says why.
- **No firmware:** never commit firmware, keys, update files, disk images, recordings of the instrument or anything
  derived from disassembly. Test data is generated.

## Licence of contributions

freesp16 is dual-licensed: AGPL-3.0-only, and a commercial licence sold by the copyright holder
([LICENSING.md](LICENSING.md)). So that both stay possible, by submitting a contribution you:

1. license it under AGPL-3.0-only, like the rest of the code (contributions to `sdk/sp16-clap` under MIT);
2. grant technopop, the project's copyright holder, a perpetual, worldwide, non-exclusive, royalty-free, irrevocable
   licence to use, copy, modify, distribute, sublicense and relicense it, including under commercial licence terms;
3. confirm that you wrote it, or otherwise have the right to grant these licences, and that it contains no code under
   a licence that would prevent them.

You keep the copyright of your contribution and may use it as you like.
