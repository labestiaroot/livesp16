#!/usr/bin/env python3
"""SPEC-BLD-01 & SPEC-LV2-PIT-01..03 & SPEC-ZYN-04:
Executes real build/architecture/ABI gates (gen-zyn-pages.py, check-deps.py, rt-lint.py, toolchain/check-glibc.sh).
"""
import json
import os
import pathlib
import stat
import subprocess
import sys
import tempfile


def src_root() -> pathlib.Path:
    env = os.environ.get("APP_SOURCE_DIR")
    if env:
        return pathlib.Path(env)
    return pathlib.Path(__file__).resolve().parents[3]


def test_gen_zyn_pages(root: pathlib.Path) -> None:
    tool = root / "tools" / "gen-zyn-pages.py"
    res = subprocess.run([sys.executable, str(tool), "--check"], capture_output=True, text=True, check=False)
    assert res.returncode == 0, f"gen-zyn-pages --check failed: {res.stdout}\n{res.stderr}"

    with tempfile.TemporaryDirectory() as tmp:
        out_dir = pathlib.Path(tmp)
        gen = subprocess.run([sys.executable, str(tool), "--out-dir", str(out_dir)], capture_output=True, text=True, check=False)
        assert gen.returncode == 0, f"gen-zyn-pages --out-dir failed: {gen.stderr}"
        cat = json.loads((out_dir / "zyn-catalog.json").read_text(encoding="utf-8"))
        pages = json.loads((out_dir / "zyn-ui-pages.json").read_text(encoding="utf-8"))
        assert len(cat["plugins"]) >= 40
        for uri, pdata in pages["plugins"].items():
            for page in pdata["pages"]:
                assert len(page["encoders"]) <= 6, f"page overflow on {uri}"
                for enc in page["encoders"]:
                    assert len(enc["label"]) <= 8, f"label too long on {uri}: {enc['label']}"


def test_check_deps_and_rt_lint(root: pathlib.Path) -> None:
    for script in ("tools/check-deps.py", "tools/rt-lint.py"):
        res = subprocess.run([sys.executable, str(root / script)], cwd=root, capture_output=True, text=True, check=False)
        assert res.returncode == 0, f"{script} failed:\n{res.stdout}\n{res.stderr}"


def make_exec(path: pathlib.Path, body: str) -> None:
    path.write_text(body, encoding="utf-8")
    path.chmod(path.stat().st_mode | stat.S_IXUSR)


def test_check_glibc_gate(root: pathlib.Path) -> None:
    gate = root / "toolchain" / "check-glibc.sh"
    if os.name == "nt":
        return  # POSIX shell gate runs on Linux/WSL2 host
    with tempfile.TemporaryDirectory() as tmp:
        td = pathlib.Path(tmp)
        bin_dir = td / "bin"
        bin_dir.mkdir()
        target_elf = td / "plugin.so"
        target_elf.write_bytes(b"\x7fELF")

        def run_gate(dynsyms: str, needed: str, arm_attrs: str, asm_text: str) -> int:
            readelf = bin_dir / "mock-readelf"
            objdump = bin_dir / "mock-objdump"
            make_exec(
                readelf,
                f"""#!/bin/sh
case "$1" in
  -h) echo "  Type:                              DYN (Shared object file)"; echo "  Flags:                             0x5000200, Version5 EABI, soft-float ABI" ;;
  -l) echo "  LOAD           0x000000 0x00000000 0x00000000 0x00100 0x00100 R E 0x1000" ;;
  -d) printf '%s\\n' {json.dumps(needed)} ;;
  -A) printf '%s\\n' {json.dumps(arm_attrs)} ;;
  -V) echo "" ;;
esac
""",
            )
            make_exec(
                objdump,
                f"""#!/bin/sh
case "$1" in
  -T) printf '%s\\n' {json.dumps(dynsyms)} ;;
  -d) printf '%s\\n' {json.dumps(asm_text)} ;;
esac
""",
            )
            env = dict(os.environ, READELF=str(readelf), OBJDUMP=str(objdump))
            proc = subprocess.run(["/bin/sh", str(gate), "--allow-shared-plugin", str(target_elf)],
                                  env=env, capture_output=True, text=True, check=False)
            return proc.returncode

        # Clean armel softfp <= GLIBC_2.13 plugin passes (rc == 0)
        rc_ok = run_gate(
            "00000000 DF *UND* 00000000 GLIBC_2.4 memcpy",
            " 0x00000001 (NEEDED) Shared library: [libc.so.6]",
            "  Tag_CPU_arch: v7\n  Tag_ABI_VFP_args: AAPCS (base)",
            "  0: e1a00000 nop",
        )
        assert rc_ok == 0

        # GLIBC_2.17 rejected
        assert run_gate("00000000 DF *UND* 00000000 GLIBC_2.17 clock_gettime",
                        " 0x00000001 (NEEDED) Shared library: [libc.so.6]", "", "") != 0

        # GLIBCXX_3.4 / libstdc++.so.6 rejected
        assert run_gate("00000000 DF *UND* 00000000 GLIBCXX_3.4 _ZSt3cin",
                        " 0x00000001 (NEEDED) Shared library: [libstdc++.so.6]", "", "") != 0

        # armhf Tag_ABI_VFP_args: VFP registers rejected
        assert run_gate("00000000 DF *UND* 00000000 GLIBC_2.4 memcpy",
                        " 0x00000001 (NEEDED) Shared library: [libc.so.6]",
                        "  Tag_ABI_VFP_args: VFP registers", "") != 0

        # VFPv4 vfma.f32 rejected
        assert run_gate("00000000 DF *UND* 00000000 GLIBC_2.4 memcpy",
                        " 0x00000001 (NEEDED) Shared library: [libc.so.6]", "", "  10: eea00a00 vfma.f32 s0, s1, s2") != 0

        # libX11.so.6 rejected
        assert run_gate("00000000 DF *UND* 00000000 GLIBC_2.4 memcpy",
                        " 0x00000001 (NEEDED) Shared library: [libX11.so.6]", "", "") != 0


def main() -> int:
    root = src_root()
    test_gen_zyn_pages(root)
    test_check_deps_and_rt_lint(root)
    test_check_glibc_gate(root)
    print("test_build_gates: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
