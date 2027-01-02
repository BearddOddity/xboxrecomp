import sys

from tools import setup_check as sc


def test_parse_version():
    assert sc.parse_version("cmake version 3.28.1\n") == (3, 28, 1)
    assert sc.parse_version("17.9") == (17, 9)
    assert sc.parse_version("nope") is None
    assert sc.parse_version(None) is None


def test_python_too_old_fails():
    assert sc.check_python((3, 9, 7)).status == sc.FAIL
    assert sc.check_python((3, 12, 0)).status == sc.PASS


def test_missing_module_required_fails_optional_warns():
    assert sc.check_module("no_such_mod_xyz", True, "x").status == sc.FAIL
    c = sc.check_module("no_such_mod_xyz", False, "x")
    assert c.status == sc.WARN and "-m pip install no_such_mod_xyz" in c.fix


def test_cmake_missing_and_old():
    assert sc.check_cmake(which=lambda _: None).status == sc.FAIL
    old = sc.check_cmake(which=lambda _: "cmake", run=lambda _: "cmake version 3.16.3")
    assert old.status == sc.FAIL
    ok = sc.check_cmake(which=lambda _: "cmake", run=lambda _: "cmake version 3.29.0")
    assert ok.status == sc.PASS


def test_windows_visual_studio():
    none = sc.check_compiler("Windows", vswhere=lambda: None)
    assert none.status == sc.FAIL and "Desktop development with C++" in none.fix
    old = sc.check_compiler("Windows", vswhere=lambda: "vswhere", run=lambda _: "16.11.3\n")
    assert old.status == sc.FAIL
    ok = sc.check_compiler("Windows", vswhere=lambda: "vswhere", run=lambda _: "17.9.34607.119\n")
    assert ok.status == sc.PASS


def test_posix_compiler_missing():
    c = sc.check_compiler("Linux", which=lambda _: None)
    assert c.status == sc.FAIL and "install_deps.sh" in c.fix


def test_posix_libs():
    assert sc.check_posix_libs("Windows") == []
    libs = sc.check_posix_libs("Linux", which=lambda _: "pkg-config",
                               run=lambda cmd: "2.30.0" if cmd[-1] == "sdl2" else "")
    assert [c.status for c in libs] == [sc.PASS, sc.FAIL, sc.FAIL]
    assert [c.name[9:] for c in libs] == ["sdl2", "epoxy", "openssl"]
    # the build cannot do without these two either, and one command brings all of it
    for system, command in (("Linux", "install_deps.sh"), ("Darwin", "brew install")):
        no_make = sc.check_posix_libs(system, which=lambda n: n == "pkg-config", run=lambda _: "3.0")
        assert [c.status for c in no_make] == [sc.FAIL] + [sc.PASS] * 3
        no_pkg = sc.check_posix_libs(system, which=lambda n: n == "ninja")
        assert [c.status for c in no_pkg] == [sc.FAIL] and command in no_pkg[0].fix
        assert command in sc.check_cmake(system, which=lambda _: None).fix
    assert "cmake.org" in sc.check_cmake("Windows", which=lambda _: None).fix


def test_homebrews_own_openssl_folder_counts(tmp_path):
    assert sc.openssl_keg([None, "", tmp_path]) is None
    keg = tmp_path / "opt" / "openssl@3"
    (keg / "include" / "openssl").mkdir(parents=True)
    assert sc.openssl_keg([None, "/no/such/folder", tmp_path]) == keg

    def run(cmd):       # pkg-config knows it only by the full path of its .pc file
        return {"openssl": "Package openssl was not found",
                str(keg / "lib" / "pkgconfig" / "libcrypto.pc"): "3.5.10"}.get(cmd[-1], "2.0")

    def status(system, folder):
        return sc.check_posix_libs(system, which=lambda n: n, run=run, keg=lambda: folder)[-1].status
    assert status("Darwin", keg) == sc.PASS
    assert status("Darwin", None) == status("Linux", keg) == sc.FAIL


def test_a_python_that_refuses_pip_gets_a_fix_that_works(monkeypatch):
    monkeypatch.setattr(sc, "managed_python", lambda: True)
    assert "-m venv .venv" in sc.check_module("no_such_mod_xyz", True, "x").fix


def test_checkout_and_build(tmp_path):
    assert sc.check_checkout(tmp_path, run=lambda _: "").status == sc.FAIL
    for d in ("include", "src", "tools", "templates/new-game"):
        (tmp_path / d).mkdir(parents=True)
    (tmp_path / "CMakeLists.txt").write_text("")
    assert sc.check_checkout(tmp_path, run=lambda _: "").status == sc.PASS
    assert sc.check_toolkit_build(tmp_path).status == sc.WARN


def test_xbe(tmp_path):
    assert sc.check_xbe(None) is None
    assert sc.check_xbe(tmp_path / "missing.xbe").status == sc.FAIL
    bad = tmp_path / "bad.xbe"
    bad.write_bytes(b"MZ\0\0")
    assert sc.check_xbe(bad).status == sc.FAIL
    good = tmp_path / "default.xbe"
    good.write_bytes(b"XBEH" + b"\0" * 60)
    assert sc.check_xbe(good).status == sc.PASS


def test_report_and_exit_code(tmp_path):
    checks = [sc.Check(sc.PASS, "A", "ok"), sc.Check(sc.FAIL, "B", "bad", "do X")]
    text = sc.format_report(checks)
    assert "[FAIL] B: bad" in text and "Fix: do X" in text
    assert "1 pass, 0 warn, 1 fail" in text
    log = tmp_path / "out.log"
    rc = sc.main(["--log", str(log)])
    assert rc in (0, 1) and log.read_text(encoding="utf-8").startswith("xboxrecomp setup check")


def test_run_survives_bytes_that_are_not_text():
    """A localized compiler or tool may print bytes the locale cannot decode."""
    code = "import sys; sys.stdout.buffer.write(b'ok \\xff\\x81')"
    assert sc._run([sys.executable, "-c", code]).startswith("ok ")
