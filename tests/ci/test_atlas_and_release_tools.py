#!/usr/bin/env python3
"""Executable unit and CLI tests for tools/atlas/build-livesp16-corpus.py and tools/release/{changelog,check-release}.py."""

from __future__ import annotations

import errno
import hashlib
import importlib.util
import io
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
CORPUS_PY = REPO_ROOT / "tools" / "atlas" / "build-livesp16-corpus.py"
CHANGELOG_PY = REPO_ROOT / "tools" / "release" / "changelog.py"
CHECK_RELEASE_PY = REPO_ROOT / "tools" / "release" / "check-release.py"


def _load_module(name: str, path: pathlib.Path):
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Could not load spec for {path}")
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class TestBuildLivesp16CorpusUnits(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.C = _load_module("build_corpus_mod", CORPUS_PY)

    def test_hash_write_atomic_retry_and_cleanup(self) -> None:
        C = self.C
        self.assertEqual(C.sha256_bytes(b"abc"), C.sha256_text("abc"))
        with tempfile.TemporaryDirectory() as tmp:
            target = pathlib.Path(tmp) / "sub" / "file.txt"
            C.write_atomic(target, "a\r\nb\rc\n")
            self.assertEqual(target.read_bytes(), b"a\nb\nc\n")
            self.assertEqual([p.name for p in target.parent.iterdir()], ["file.txt"])

            # Transient EACCES retry succeeds on 2nd call
            real_replace = os.replace
            calls = {"n": 0}

            def flaky_replace(src, dst):
                calls["n"] += 1
                if calls["n"] == 1:
                    raise OSError(errno.EACCES, "busy")
                return real_replace(src, dst)

            with (
                mock.patch.object(C.os, "replace", side_effect=flaky_replace),
                mock.patch.object(C.time, "sleep"),
            ):
                C.write_atomic(target, "ok\n")
            self.assertEqual(calls["n"], 2)
            self.assertEqual(target.read_text(encoding="utf-8"), "ok\n")

            # Persistent failure cleans up temp file
            with (
                mock.patch.object(C.os, "replace", side_effect=OSError(errno.EINVAL, "fail")),
                self.assertRaises(OSError),
            ):
                C.write_atomic(target, "bad\n")
            self.assertEqual([p.name for p in target.parent.iterdir()], ["file.txt"])

    def test_cleanroom_sanitization_and_git_info(self) -> None:
        C = self.C
        win_path = "C:\\" + "Users\\alice\\secret.cpp"
        posix_path = "/home/" + "alice/work/file.cpp"
        priv_ip = "192." + "168.10.20"
        key_name = "aes256" + ".key"
        pem_hdr = "-----BEGIN " + "RSA PRIVATE KEY-----"
        dirty_text = f"paths {win_path} {posix_path} ip={priv_ip} key={key_name} {pem_hdr}"

        findings = C.verify_clean_room(dirty_text, "test.json")
        rules = {f["rule"] for f in findings}
        self.assertEqual(rules, {"windows_host_path", "posix_host_path", "private_lan_ip", "aes_key_file", "pem_private_key"})
        self.assertEqual(C.verify_clean_room("clean output text", "ok.json"), [])

        sanitized = C.sanitize_record({"s": dirty_text, "l": [priv_ip, 42, None]})
        self.assertEqual(C.verify_clean_room(json.dumps(sanitized), "sanitized.json"), [])

        # git_info in temp git repo (clean vs dirty) and non-git dir
        with tempfile.TemporaryDirectory() as tmp:
            tdir = pathlib.Path(tmp)
            self.assertEqual(C.git_info(tdir), ("unknown", False))
            repo = tdir / "repo"
            (repo / "src" / "app").mkdir(parents=True)
            (repo / "src" / "app" / "main.cpp").write_text("int main(){return 0;}\n", encoding="utf-8")
            subprocess.run(["git", "init", "-q"], cwd=repo, check=True)
            subprocess.run(["git", "config", "user.email", "t@example.com"], cwd=repo, check=True)
            subprocess.run(["git", "config", "user.name", "Test"], cwd=repo, check=True)
            subprocess.run(["git", "add", "."], cwd=repo, check=True)
            subprocess.run(["git", "commit", "-q", "-m", "init"], cwd=repo, check=True)
            commit, dirty = C.git_info(repo)
            self.assertEqual(len(commit), 12)
            self.assertFalse(dirty)
            (repo / "src" / "app" / "main.cpp").write_text("int main(){return 1;}\n", encoding="utf-8")
            _, dirty2 = C.git_info(repo)
            self.assertTrue(dirty2)

    def test_module_dag_rt_lint_and_subsystem_helpers(self) -> None:
        C = self.C
        self.assertEqual(C.canonical_module_of("src/dsp/Filter.cpp"), "dsp")
        self.assertEqual(C.canonical_module_of("src/custom/Foo.cpp"), "custom")
        self.assertEqual(C.canonical_module_of("tests/unit/test_a.cpp"), "tests")
        self.assertEqual(C.canonical_module_of("CMakeLists.txt"), "root")

        self.assertEqual(C.dag_module_of("base/os/Clock.h"), "base/os")
        self.assertEqual(C.dag_module_of("platform/shared/linux/Fd.h"), "platform/shared/linux")
        self.assertEqual(C.dag_module_of("platform/shared/Bus.h"), "platform/shared")
        self.assertEqual(C.dag_module_of("platform/imx6/Led.h"), "platform/imx6")
        self.assertEqual(C.dag_module_of("dsp/Osc.h"), "dsp")

        self.assertTrue(C.dag_allowed("dsp", "dsp/Other.h"))
        self.assertTrue(C.dag_allowed("dsp", "base/Span.h"))
        self.assertFalse(C.dag_allowed("dsp", "gui/View.h"))
        self.assertFalse(C.dag_allowed("platform/shared", "platform/shared/linux/Fd.h"))
        self.assertTrue(C.dag_allowed("platform/imx6", "platform/shared/Bus.h"))

        state = {"block": False}
        self.assertEqual(C.strip_rt_line("int a; /* start", state).strip(), "int a;")
        self.assertTrue(state["block"])
        self.assertEqual(C.strip_rt_line("still comment */ int b; // tail", state).strip(), "int b;")
        self.assertFalse(state["block"])
        self.assertEqual(C.strip_rt_line('const char* s = "new \\"x\\"";', state).strip(), "const char* s =  ;")

        rt_lines = [
            "Foo* p = new Foo();",
            "void bar() = delete;",
            "delete p;",
            "void* m = malloc(4);",
            "auto u = std::make_unique<int>(1);",
            "vec.push_back(1);",
            "std::string s;",
            "std::string_view sv;",
            "std::mutex mtx;",
            'printf("x");',
            "std::ofstream f;",
            "throw 1;",
            "malloc(8); // rt-ok: init",
        ]
        self.assertEqual(C.run_rt_lint_on_file("src/gui/Foo.cpp", rt_lines), [])
        self.assertEqual(C.run_rt_lint_on_file("src/base/rt/RealtimeContract.cpp", rt_lines), [])
        self.assertEqual(C.run_rt_lint_on_file("src/dsp/readme.txt", rt_lines), [])
        findings = C.run_rt_lint_on_file("src/dsp/Bad.cpp", rt_lines)
        hit_lines = {f["line"] for f in findings}
        self.assertEqual(hit_lines, {1, 3, 4, 5, 6, 7, 9, 10, 11, 12})

        self.assertEqual(C.infer_hal_subsystem("/dev/gpiodrv", "src/hal/Gpio.cpp"), "03-gpio-gpiodrv-watchdog-backlight-safety")
        self.assertIsNone(C.infer_hal_subsystem("nothing relevant", "src/other/Plain.cpp"))

    def test_cpp20_lexer_and_parser_edge_cases(self) -> None:
        C = self.C
        src = r'''
// line comment
/* multi
   comment */
#include "base/Foo.h"
#include <vector>
#define LONG_MAC 1 \
    + 2
template <typename T>
[[nodiscard]] int tmplFn(T x) noexcept {
    auto r = R"TAG(hello
world)TAG";
    auto s = u8"escaped \"quote\"\n";
    char c = '\'';
    int num = 1'000'000;
    double d = 1.5e-3;
    auto cmp = x <=> x;
    return num + (int)d + (int)c + (r[0] - s[0]) + (cmp == 0);
}
extern "C" {
inline namespace inner {
namespace {
class Base {
public:
    virtual ~Base() = default;
    int baseVal = 0;
};
}
class __attribute__((aligned(8))) Derived final : public Base, private Other<int> {
    int x_{0};
public:
    Derived(int x) : x_(x) {}
    bool operator==(const Derived& o) const { return x_ == o.x_; }
    Derived& operator=(const Derived&) = default;
    int operator()(int v) { return x_ + v; }
    virtual auto compute(int y) -> int override { return y; }
    friend class Helper;
};
enum class Mode { Off = 0, On = 1 };
}
}
template <typename T>
void Derived::outOfLine(T) {}
auto lam = []() { return 1; };
if (true) {}
namespace unclosed {
'''
        tokens, literals, includes = C.lex_cpp20(src)
        self.assertEqual([inc for _, inc in includes], ["base/Foo.h"])
        self.assertTrue(any("hello\nworld" in lit.text for lit in literals))
        self.assertTrue(any(t.text == "1'000'000" for t in tokens))
        self.assertTrue(any(t.text == "<=>" for t in tokens))

        lits_by_line: dict[int, list[str]] = {}
        for lit in literals:
            lits_by_line.setdefault(lit.line, []).append(lit.text)
        fns, clss, errs = C.parse_cpp20_file("src/dsp/Sample.cpp", src, lits_by_line, tokens, True, set())
        fn_names = {f.name for f in fns}
        self.assertIn("tmplFn", fn_names)
        self.assertIn("Derived", fn_names)
        self.assertIn("operator==", fn_names)
        self.assertIn("operator()", fn_names)
        self.assertIn("compute", fn_names)
        self.assertIn("outOfLine", fn_names)
        cls_names = {c.name for c in clss}
        self.assertEqual(cls_names, {"Base", "Derived", "Mode"})
        mode_cls = next(c for c in clss if c.name == "Mode")
        self.assertEqual(mode_cls.fields, ["Off", "On"])
        self.assertEqual(errs, 1)

        # Unterminated block comment handled cleanly
        toks_u, _, _ = C.lex_cpp20("int a; /* unterminated\ncomment")
        self.assertEqual([t.text for t in toks_u], ["int", "a", ";"])

        # _try_parse_function_header rejection cases
        self.assertIsNone(C._try_parse_function_header([], []))
        t_eq, _, _ = C.lex_cpp20("auto f = []()")
        self.assertIsNone(C._try_parse_function_header(t_eq, []))
        t_call, _, _ = C.lex_cpp20("obj.foo()")
        self.assertIsNone(C._try_parse_function_header(t_call, []))
        t_post, _, _ = C.lex_cpp20("foo(x) =")
        self.assertIsNone(C._try_parse_function_header(t_post, []))
        t_bad, _, _ = C.lex_cpp20("foo(x) weird")
        self.assertIsNone(C._try_parse_function_header(t_bad, []))
        self.assertIsNone(C._extract_fn_name_and_class([], []))
        t_if, _, _ = C.lex_cpp20("if")
        self.assertIsNone(C._extract_fn_name_and_class(t_if, []))
        t_op, _, _ = C.lex_cpp20("Box<int>::operator=")
        self.assertEqual(C._extract_fn_name_and_class(t_op, []), ("operator=", "Box::operator=", "Box"))
        t_dtor, _, _ = C.lex_cpp20("A::B::~B")
        self.assertEqual(C._extract_fn_name_and_class(t_dtor, []), ("~B", "A::B::~B", "A::B"))

    def test_synthetic_mini_repo_build_check_and_cli(self) -> None:
        C = self.C
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp) / "repo"
            out_dir = pathlib.Path(tmp) / "out"
            for sub in (
                "src/base",
                "src/dsp",
                "src/params",
                "src/model",
                "src/platform/imx6",
                "src/gui/screens/utility",
                "src/app/views",
                "tests/unit",
                "build/gcc",
            ):
                (root / sub).mkdir(parents=True, exist_ok=True)

            (root / "CMakeLists.txt").write_text("project(livesp16 VERSION 0.0.1 LANGUAGES C CXX)\n", encoding="utf-8")
            (root / "src/base/Core.h").write_text("namespace base { struct Root {}; }\n", encoding="utf-8")
            (root / "src/model/fields.def").write_text('APP_FIELD(Track, gain, 1, "track.gain")\n', encoding="utf-8")
            (root / "src/params/catalogue.def").write_text(
                'APP_PARAM(TrackGain, { .key = "track.gain", .label = "Gain", .group = "Mix", '
                '.type = ParamType::Float, .minValue = 0.0, .maxValue = 1.0, .defaultValue = 0.5, .scope = ParamScope::Track })\n'
                'APP_PARAM(TrackGainSub, { .key = "track.gain.sub" })\n',
                encoding="utf-8",
            )
            (root / "src/dsp/Engine.cpp").write_text(
                '#include "base/Core.h"\n'
                '#include "gui/Missing.h"\n'
                'namespace dsp {\n'
                'int helperFn() { return 1; }\n'
                'class Filter : public base::Root {\n'
                'public:\n'
                '    int applyGain() {\n'
                '        auto k = "track.gain";\n'
                '        auto p = ParamId::TrackGain;\n'
                '        void* x = malloc(16);\n'
                '        return helperFn() + (k != nullptr) + (int)p + (x != nullptr);\n'
                '    }\n'
                '};\n'
                'int runAll() {\n'
                '    Filter f;\n'
                '    return f.applyGain() + dsp::helperFn();\n'
                '}\n'
                '}\n',
                encoding="utf-8",
            )
            priv_ip = "192." + "168.1.99"
            (root / "src/platform/imx6/Led.cpp").write_text(
                '#include "base/Core.h"\n'
                'namespace plat {\n'
                'void openLed() {\n'
                '    const char* dev = "/dev/gpiodrv";\n'
                '    const char* msg = "gpio error H-05";\n'
                f'    const char* ip = "{priv_ip}";\n'
                '    (void)dev; (void)msg; (void)ip;\n'
                '}\n'
                '}\n',
                encoding="utf-8",
            )
            (root / "src/gui/screens/utility/Categories.h").write_text(
                'constexpr Cat kCategories[] = { {"utility.audio", "Audio"} };\n',
                encoding="utf-8",
            )
            (root / "src/gui/Screens.cpp").write_text(
                'constexpr auto kMyPopup = "popup.my";\n'
                'void reg() {\n'
                '    screens.add(utility::page(c.id, c.title));\n'
                '    screens.add(utility::page("utility.midi", "MIDI", "desc", "utility"));\n'
                '    screens.add({ .id = "home", .title = "Home", .parent = "", .body = BodyTemplate::Full, .bodyComponent = "HomeView" });\n'
                '    r.add({ .id = kMyPopup, .kind = PopupSpec::Kind::Modal, .title = "My", .create = &makeMy, .bodyComponent = "MyPop" });\n'
                '    const char* s = "home"; (void)s;\n'
                '}\n',
                encoding="utf-8",
            )
            (root / "src/app/views/MainView.h").write_text("struct MainView { int count; };\n", encoding="utf-8")
            (root / "tests/unit/test_filter.cpp").write_text(
                '#include "dsp/Engine.h"\n'
                'int testApply() { Filter f; return f.applyGain(); }\n',
                encoding="utf-8",
            )
            # compile_commands.json: valid + malformed + non-list
            (root / "build/gcc/compile_commands.json").write_text(
                json.dumps([{"file": str(root / "src/dsp/Engine.cpp")}, "not-a-dict"]),
                encoding="utf-8",
            )
            (root / "build/bad").mkdir()
            (root / "build/bad/compile_commands.json").write_text("{broken", encoding="utf-8")
            (root / "build/nonlist").mkdir()
            (root / "build/nonlist/compile_commands.json").write_text("{}", encoding="utf-8")

            # CLI build -> BUILT
            with redirect_stdout(io.StringIO()):
                self.assertEqual(C.main(["--repo-root", str(root), "--out-dir", str(out_dir)]), 0)
            manifest = json.loads((out_dir / "livesp16-manifest.json").read_text(encoding="utf-8"))
            self.assertGreater(manifest["totals"]["dagViolations"], 0)
            self.assertGreater(manifest["totals"]["rtLintFindings"], 0)
            self.assertGreater(manifest["totals"]["edgesCount"], 0)
            self.assertGreater(manifest["totals"]["hwXrefsCount"], 0)
            self.assertEqual(manifest["totals"]["screensCount"], 3)
            self.assertEqual(manifest["totals"]["popupsCount"], 1)
            self.assertEqual(manifest["totals"]["paramsCount"], 2)

            # Ensure private IP was redacted in emitted xrefs
            xrefs_txt = (out_dir / "livesp16-strings-and-hw-xrefs.jsonl").read_text(encoding="utf-8")
            self.assertNotIn(priv_ip, xrefs_txt)

            # CLI --check -> FRESH
            buf_ok = io.StringIO()
            with redirect_stdout(buf_ok):
                self.assertEqual(C.main(["--repo-root", str(root), "--out-dir", str(out_dir), "--check"]), 0)
            self.assertEqual(json.loads(buf_ok.getvalue())["status"], "FRESH")

            # Missing manifest
            ok, rep = C.check_corpus(root, pathlib.Path(tmp) / "empty_out")
            self.assertFalse(ok)
            self.assertEqual(rep["status"], "MISSING_ARTIFACT")

            # Corrupt manifest
            mpath = out_dir / "livesp16-manifest.json"
            orig_manifest = mpath.read_text(encoding="utf-8")
            mpath.write_text("{corrupt", encoding="utf-8")
            ok, rep = C.check_corpus(root, out_dir)
            self.assertFalse(ok)
            self.assertEqual(rep["status"], "CORRUPT_MANIFEST")
            mpath.write_text(orig_manifest, encoding="utf-8")

            # SIZE_MISMATCH (matching sha256, wrong bytes)
            m_obj = json.loads(orig_manifest)
            m_obj["files"]["livesp16-classes.json"]["bytes"] += 1
            mpath.write_text(json.dumps(m_obj), encoding="utf-8")
            ok, rep = C.check_corpus(root, out_dir)
            self.assertFalse(ok)
            self.assertEqual(rep["status"], "SIZE_MISMATCH")

            # INVALID_JSON inside jsonl with updated sha/bytes
            fn_path = out_dir / "livesp16-functions.jsonl"
            orig_fn = fn_path.read_bytes()
            bad_fn = b"{not-json\n"
            fn_path.write_bytes(bad_fn)
            m_obj = json.loads(orig_manifest)
            m_obj["files"]["livesp16-functions.jsonl"]["sha256"] = _sha256_bytes(bad_fn)
            m_obj["files"]["livesp16-functions.jsonl"]["bytes"] = len(bad_fn)
            mpath.write_text(json.dumps(m_obj), encoding="utf-8")
            ok, rep = C.check_corpus(root, out_dir)
            self.assertFalse(ok)
            self.assertEqual(rep["status"], "INVALID_JSON")
            fn_path.write_bytes(orig_fn)

            # Missing artifact entry
            m_obj = json.loads(orig_manifest)
            del m_obj["files"]["livesp16-classes.json"]
            mpath.write_text(json.dumps(m_obj), encoding="utf-8")
            ok, rep = C.check_corpus(root, out_dir)
            self.assertFalse(ok)
            self.assertEqual(rep["status"], "missing_manifest_entry")
            mpath.write_text(orig_manifest, encoding="utf-8")

            # Clean-room leak in artifact with updated sha/bytes
            cls_path = out_dir / "livesp16-classes.json"
            orig_cls = cls_path.read_bytes()
            leaked_cls = orig_cls.replace(b'"totalClasses"', f'"leak": "{priv_ip}", "totalClasses"'.encode("utf-8"))
            cls_path.write_bytes(leaked_cls)
            m_obj = json.loads(orig_manifest)
            m_obj["files"]["livesp16-classes.json"]["sha256"] = _sha256_bytes(leaked_cls)
            m_obj["files"]["livesp16-classes.json"]["bytes"] = len(leaked_cls)
            mpath.write_text(json.dumps(m_obj), encoding="utf-8")
            ok, rep = C.check_corpus(root, out_dir)
            self.assertFalse(ok)
            self.assertEqual(rep["status"], "clean_room_leak")
            cls_path.write_bytes(orig_cls)
            mpath.write_text(orig_manifest, encoding="utf-8")

            # Source added + modified + deleted -> STALE_CORPUS
            (root / "src/base/New.h").write_text("// new\n", encoding="utf-8")
            (root / "src/base/Core.h").write_text("namespace base { struct Root { int x; }; }\n", encoding="utf-8")
            (root / "src/app/views/MainView.h").unlink()
            ok, rep = C.check_corpus(root, out_dir)
            self.assertFalse(ok)
            reasons = {m["reason"] for m in rep["mismatches"]}
            self.assertTrue({"STALE_CORPUS", "NEW_SOURCE_FILE", "SOURCE_MODIFIED", "DELETED_SOURCE_FILE"}.issubset(reasons))

            # CLI invalid repo root -> exit 2; BUILD_FAILED -> exit 1
            err_buf = io.StringIO()
            with redirect_stderr(err_buf):
                self.assertEqual(C.main(["--repo-root", str(pathlib.Path(tmp) / "missing"), "--out-dir", str(out_dir)]), 2)
            with (
                mock.patch.object(C, "build_corpus", side_effect=RuntimeError("boom")),
                redirect_stderr(io.StringIO()),
            ):
                self.assertEqual(C.main(["--repo-root", str(root), "--out-dir", str(out_dir)]), 1)

        # Missing optional dirs return empty collections cleanly
        with tempfile.TemporaryDirectory() as empty_repo:
            ep = pathlib.Path(empty_repo)
            self.assertEqual(C.parse_params_catalogue(ep), ([], {}))
            self.assertEqual(C.extract_screens_and_popups(ep), ([], []))
            self.assertEqual(C.load_compile_commands_metadata(ep), {})


class TestReleaseTools(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.cl = _load_module("changelog_mod", CHANGELOG_PY)
        cls.cr = _load_module("check_release_mod", CHECK_RELEASE_PY)

    def test_changelog_strip_extract_and_edge_cases(self) -> None:
        cl = self.cl
        self.assertEqual(cl.strip_v("v1.2.3"), "1.2.3")
        self.assertEqual(cl.strip_v("1.2.3"), "1.2.3")
        self.assertEqual(cl.strip_v("vv1.0.0"), "v1.0.0")

        md = (
            "# Changelog\n\n"
            "## [Unreleased]\n"
            "- Pending change\n\n"
            "## [2.0.0] - 2026-05-01\n"
            "### Added\n"
            "- Big feature\n\n"
            "## Appendix\n"
            "- Should NOT bleed into 2.0.0\n\n"
            "## [1.2.3-rc.1] - 2026-04-01\n"
            "- Candidate note\n\n"
            "## [1.2.3] - 2026-03-01\n"
            "- Stable note\n"
            "[1.2.3]: https://example.com/1.2.3\n\n"
            "## [1.0.0] - 2026-01-01\n"
            "   \n\n"
            "## [0.9.0] - 2025-12-01\n"
            "- Dup first\n\n"
            "## [0.9.0] - 2025-11-01\n"
            "- Dup second\n"
        )
        self.assertEqual(cl.extract_section(md, "Unreleased"), "- Pending change")
        # Regression for 246adf67: stops at unbracketed `## Appendix`
        sec_200 = cl.extract_section(md, "2.0.0")
        self.assertIn("Big feature", sec_200)
        self.assertNotIn("Appendix", sec_200)
        # Regression for 246adf67: stops at reference link definition `[1.2.3]:`
        self.assertEqual(cl.extract_section(md, "1.2.3"), "- Stable note")
        # Empty section returns None
        self.assertIsNone(cl.extract_section(md, "1.0.0"))
        # Missing version returns None; regex dots escaped
        self.assertIsNone(cl.extract_section(md, "1.2.3-rcX1"))
        self.assertIsNone(cl.extract_section(md, "9.9.9"))
        # Duplicate headers return first match
        self.assertEqual(cl.extract_section(md, "0.9.0"), "- Dup first")

        with tempfile.TemporaryDirectory() as tmp:
            p = pathlib.Path(tmp) / "CHANGELOG.md"
            p.write_text(md, encoding="utf-8")
            self.assertEqual(cl.resolve_section(p, " v1.2.3 "), ("- Stable note", "1.2.3"))
            self.assertEqual(cl.resolve_section(p, "1.2.3-rc.2", allow_base_fallback=False), (None, "1.2.3-rc.2"))
            self.assertEqual(cl.resolve_section(p, "1.2.3-rc.2", allow_base_fallback=True), ("- Stable note", "1.2.3"))
            self.assertEqual(cl.resolve_section(p, "1.2.3-rc.1", allow_base_fallback=True), ("- Candidate note", "1.2.3-rc.1"))

            # CLI happy paths + --check + errors
            out_ok = subprocess.run([sys.executable, str(CHANGELOG_PY), "--file", str(p), "v1.2.3"], capture_output=True, text=True, check=False)
            self.assertEqual(out_ok.returncode, 0, msg=out_ok.stderr)
            self.assertEqual(out_ok.stdout.strip(), "- Stable note")

            out_chk = subprocess.run([sys.executable, str(CHANGELOG_PY), "--file", str(p), "--check", "--allow-base-fallback", "v1.2.3-beta.1"], capture_output=True, text=True, check=False)
            self.assertEqual(out_chk.returncode, 0, msg=out_chk.stderr)
            self.assertEqual(out_chk.stdout, "")

            out_empty = subprocess.run([sys.executable, str(CHANGELOG_PY), "--file", str(p), "1.0.0"], capture_output=True, text=True, check=False)
            self.assertEqual(out_empty.returncode, 1)
            self.assertIn("::error::", out_empty.stderr)

            out_missing = subprocess.run([sys.executable, str(CHANGELOG_PY), "--file", str(pathlib.Path(tmp) / "nope.md"), "1.2.3"], capture_output=True, text=True, check=False)
            self.assertEqual(out_missing.returncode, 1)
            self.assertIn("not found", out_missing.stderr)

            # Regression for 246adf67: unreadable/invalid UTF-8 returns exit 1 cleanly
            bad_utf8 = pathlib.Path(tmp) / "bad.md"
            bad_utf8.write_bytes(b"\xff\xfe\x00\x80")
            out_utf8 = subprocess.run([sys.executable, str(CHANGELOG_PY), "--file", str(bad_utf8), "1.2.3"], capture_output=True, text=True, check=False)
            self.assertEqual(out_utf8.returncode, 1)
            self.assertIn("Failed to read", out_utf8.stderr)

    def test_check_release_cmake_comments_semver_and_temp_git_tag(self) -> None:
        cr = self.cr
        with tempfile.TemporaryDirectory() as tmp:
            tdir = pathlib.Path(tmp)
            cmake = tdir / "CMakeLists.txt"
            cl_file = tdir / "CHANGELOG.md"

            # Regression for 246adf67: commented-out project(...) line must be ignored.
            cmake.write_text(
                "# project(livesp16 VERSION 9.9.9 LANGUAGES C CXX)\n"
                "project(\n"
                "    livesp16\n"
                "    VERSION 1.2.3 # inline 8.8.8\n"
                "    LANGUAGES C CXX\n"
                ")\n",
                encoding="utf-8",
            )
            cl_file.write_text("## [1.2.3] - 2026-06-01\n- Release notes\n", encoding="utf-8")

            self.assertEqual(cr.read_cmake_version(cmake), "1.2.3")
            self.assertIn("ok: version=1.2.3", cr.verify_release("v1.2.3", cmake, cl_file))
            self.assertIn("ok: version=1.2.3-rc.1", cr.verify_release("v1.2.3-rc.1", cmake, cl_file))

            # Invalid SemVer, mismatch, missing changelog, missing section
            for bad_ver in ("1.2", "abc", "1.2.3+build", "", "v1.2.3_"):
                with self.subTest(bad_ver=bad_ver), self.assertRaises(ValueError):
                    cr.verify_release(bad_ver, cmake, cl_file)
            with self.assertRaises(ValueError):
                cr.verify_release("v1.2.4", cmake, cl_file)
            with self.assertRaises(ValueError):
                cr.verify_release("v1.2.3", cmake, tdir / "missing.md")

            empty_cl = tdir / "EMPTY.md"
            empty_cl.write_text("## [1.2.3]\n\n", encoding="utf-8")
            with self.assertRaises(ValueError):
                cr.verify_release("v1.2.3-rc.1", cmake, empty_cl)

            other_cmake = tdir / "other.cmake"
            other_cmake.write_text("project(other VERSION 1.2.3)\n", encoding="utf-8")
            with self.assertRaises(ValueError):
                cr.read_cmake_version(other_cmake)

            # Temp git repo tag check (no remote / no network)
            subprocess.run(["git", "init", "-q"], cwd=tdir, check=True)
            subprocess.run(["git", "config", "user.email", "t@example.com"], cwd=tdir, check=True)
            subprocess.run(["git", "config", "user.name", "Test"], cwd=tdir, check=True)
            subprocess.run(["git", "add", "CMakeLists.txt", "CHANGELOG.md"], cwd=tdir, check=True)
            subprocess.run(["git", "commit", "-q", "-m", "release"], cwd=tdir, check=True)
            subprocess.run(["git", "tag", "v1.2.3"], cwd=tdir, check=True)
            tag = subprocess.run(["git", "describe", "--tags", "--exact-match"], cwd=tdir, capture_output=True, text=True, check=True).stdout.strip()

            p_print = subprocess.run([sys.executable, str(CHECK_RELEASE_PY), "--print-version", "--cmake", str(cmake)], capture_output=True, text=True, check=False)
            self.assertEqual(p_print.returncode, 0, msg=p_print.stderr)
            self.assertEqual(p_print.stdout.strip(), "1.2.3")

            p_ok = subprocess.run(
                [sys.executable, str(CHECK_RELEASE_PY), "--verify", tag, "--cmake", str(cmake), "--changelog", str(cl_file)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(p_ok.returncode, 0, msg=p_ok.stderr)
            self.assertIn("release-check ok:", p_ok.stdout)

            p_mismatch = subprocess.run(
                [sys.executable, str(CHECK_RELEASE_PY), "--verify", "v1.2.4", "--cmake", str(cmake), "--changelog", str(cl_file)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(p_mismatch.returncode, 1)
            self.assertIn("::error::", p_mismatch.stderr)

            # Mutually exclusive CLI flags missing -> exit 2
            p_noargs = subprocess.run([sys.executable, str(CHECK_RELEASE_PY)], capture_output=True, text=True, check=False)
            self.assertEqual(p_noargs.returncode, 2)

            # Regression for 246adf67: invalid UTF-8 / missing file exits 1 cleanly
            bad_cmake = tdir / "bad.cmake"
            bad_cmake.write_bytes(b"\xff\xfe\x00")
            p_utf8 = subprocess.run([sys.executable, str(CHECK_RELEASE_PY), "--print-version", "--cmake", str(bad_cmake)], capture_output=True, text=True, check=False)
            self.assertEqual(p_utf8.returncode, 1)
            self.assertIn("::error::", p_utf8.stderr)


if __name__ == "__main__":
    unittest.main()
