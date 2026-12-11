"""Pure-logic tests for Content/Python/tag_actor_names.py: its arguments, where a package is on
disk, the before/after comparison around a save, and the report's shape. What the editor does —
loading, tagging, saving — is proven by headless editor runs on saved levels, not here.

Run (from the plugin root):
    python3 -m pytest -q -p no:cacheprovider ExternalAssets/render_api/tests/test_tag_actor_names.py
"""
import json
import os
import subprocess
import sys
from pathlib import Path

import pytest

_PY_DIR = Path(__file__).resolve().parents[3] / "Content" / "Python"
import tag_actor_names as tan


# --- it imports where there is no editor ---

def test_imports_without_unreal():
    # conftest.py installs a fake `unreal` for this process, so the proof is a clean interpreter:
    # no `unreal` module exists there, and the import must not ask for one.
    code = ("import sys; sys.path.insert(0, %r); import tag_actor_names as t; "
            "assert 'unreal' not in sys.modules; print(t.REPORT_VERSION)" % str(_PY_DIR))
    done = subprocess.run([sys.executable, "-I", "-c", code], capture_output=True, text=True)
    assert done.returncode == 0, done.stderr
    assert done.stdout.strip() == "2"


# --- arguments ---

def test_parse_args_a_tag():
    assert tan.parse_args(["--scope", "exported", "--restamp", "--report", "D:/out/r.json"]) == {
        "scope": "exported", "restamp": True, "unmark": False, "report": "D:/out/r.json"}


def test_parse_args_defaults_leave_the_scope_to_the_levels_mark():
    assert tan.parse_args(["--report=R.json"]) == {"scope": "", "restamp": False, "unmark": False, "report": "R.json"}


def test_parse_args_unmark():
    assert tan.parse_args(["--unmark", "--report", "R.json"])["unmark"] is True


def test_parse_args_requires_a_report():
    # The editor's exit status says nothing: without a report a caller learns nothing at all.
    for argv in (["--scope", "exported"], ["--unmark"], ["--scope", "all", "--report", "  "], []):
        with pytest.raises(tan.ArgumentError) as bad:
            tan.parse_args(argv)
        assert "--report <file> is required" in str(bad.value)


@pytest.mark.parametrize("argv, says", [
    (["--scope", "selection", "--report", "R.json"], "selection"),
    (["--unmark", "--restamp", "--report", "R.json"], "--restamp goes with a tag"),
    (["--unmark", "--scope", "all", "--report", "R.json"], "--scope goes with a tag"),
    (["--scope", "all", "--scope", "exported", "--report", "R.json"], "--scope is given more than once"),
    (["--report", "A.json", "--report=B.json"], "--report is given more than once"),
    (["--restamp", "--restamp", "--report", "R.json"], "--restamp is given more than once"),
    (["--scop", "all", "--report", "R.json"], "unrecognized arguments"),       # no abbreviations: a typo is not guessed
    (["--scope", "--report", "R.json"], "expected one argument"),
    (["exported", "--report", "R.json"], "unrecognized arguments"),
])
def test_parse_args_refuses(argv, says):
    with pytest.raises(tan.ArgumentError) as bad:
        tan.parse_args(argv)
    assert says in str(bad.value)


def test_parse_args_never_exits_the_interpreter():
    # argparse's own error path is SystemExit, which inside the editor is a logged error and a
    # process left open. ArgumentError is a ValueError.
    try:
        tan.parse_args(["--nonsense"])
    except SystemExit:  # pragma: no cover - the failure this test exists for
        pytest.fail("parse_args raised SystemExit")
    except ValueError:
        pass


def test_find_report_arg_survives_arguments_that_do_not_parse():
    assert tan.find_report_arg(["--scop", "all", "--report", "D:/r.json"]) == "D:/r.json"
    assert tan.find_report_arg(["--report=D:/r.json", "--unmark", "--restamp"]) == "D:/r.json"
    assert tan.find_report_arg(["--scope", "all"]) == ""
    assert tan.find_report_arg(["--report"]) == ""


# --- packages and files ---

def test_split_package():
    assert tan.split_package("/Game/Maps/A") == ("Game", "Maps/A")
    assert tan.split_package("/MyPlugin/A") == ("MyPlugin", "A")
    for bad in ("Game/Maps/A", "/Game", "/Game/", "D:/P/Content/A.umap"):
        with pytest.raises(ValueError):
            tan.split_package(bad)


def test_content_root_of():
    assert tan.content_root_of("D:/P/Content/Maps/A.umap", "/Game/Maps/A") == "D:/P/Content"
    assert tan.content_root_of("D:\\P\\Content\\Maps\\A.umap", "/Game/Maps/A") == "D:/P/Content"
    # A plugin's mount point, and Windows' indifference to case.
    assert tan.content_root_of("D:/P/Plugins/X/Content/maps/a.umap", "/X/Maps/A") == "D:/P/Plugins/X/Content"
    # A file that is not where the package name says: no root is guessed.
    assert tan.content_root_of("D:/P/Saved/Autosaves/A_Auto1.umap", "/Game/Maps/A") is None
    assert tan.content_root_of("D:/P/Content/OtherMaps/A.umap", "/Game/Maps/A") is None


def test_package_file_candidates_and_level_watch():
    assert tan.package_file_candidates("D:/P/Content", "/Game/__ExternalActors__/Maps/A/0/AB/XYZ") == [
        "D:/P/Content/__ExternalActors__/Maps/A/0/AB/XYZ.umap",
        "D:/P/Content/__ExternalActors__/Maps/A/0/AB/XYZ.uasset"]
    files, dirs = tan.level_watch("D:/P/Content", "/Game/Maps/A")
    assert files == ["D:/P/Content/Maps/A.umap", "D:/P/Content/Maps/A_BuiltData.uasset"]
    assert dirs == ["D:/P/Content/__ExternalActors__/Maps/A", "D:/P/Content/__ExternalObjects__/Maps/A"]


def _level_on_disk(tmp_path):
    root = tmp_path / "Content"
    (root / "Maps").mkdir(parents=True)
    (root / "__ExternalActors__" / "Maps" / "A" / "0" / "AB").mkdir(parents=True)
    (root / "Maps" / "A.umap").write_bytes(b"map")
    (root / "Maps" / "A_BuiltData.uasset").write_bytes(b"built")
    (root / "Maps" / "Neighbour.umap").write_bytes(b"another level")
    (root / "__ExternalActors__" / "Maps" / "A" / "0" / "AB" / "ONE.uasset").write_bytes(b"one")
    (root / "__ExternalActors__" / "Maps" / "A" / "0" / "AB" / "TWO.uasset").write_bytes(b"two")
    return root


def _touch(path, content):
    st = os.stat(path)
    Path(path).write_bytes(content)
    os.utime(path, ns=(st.st_atime_ns, st.st_mtime_ns + 5_000_000_000))


def test_snapshot_is_the_level_and_only_the_level(tmp_path):
    root = _level_on_disk(tmp_path)
    files, dirs = tan.level_watch(str(root), "/Game/Maps/A")
    snap = tan.snapshot(files, dirs)
    names = sorted(Path(p).name for p in snap)
    assert names == ["A.umap", "A_BuiltData.uasset", "ONE.uasset", "TWO.uasset"]     # not the neighbour
    assert all("\\" not in p for p in snap)


def test_compare_snapshots(tmp_path):
    root = _level_on_disk(tmp_path)
    files, dirs = tan.level_watch(str(root), "/Game/Maps/A")
    before = tan.snapshot(files, dirs)
    actors = root / "__ExternalActors__" / "Maps" / "A" / "0" / "AB"
    _touch(actors / "ONE.uasset", b"one, stamped")
    (actors / "THREE.uasset").write_bytes(b"three")
    os.remove(actors / "TWO.uasset")
    moved = tan.compare_snapshots(before, tan.snapshot(files, dirs))
    assert [Path(p).name for p in moved["changed"]] == ["ONE.uasset"]
    assert [Path(p).name for p in moved["added"]] == ["THREE.uasset"]
    assert [Path(p).name for p in moved["removed"]] == ["TWO.uasset"]
    assert tan.compare_snapshots(before, before) == {"changed": [], "added": [], "removed": []}


ONE = "/Game/__ExternalActors__/Maps/A/0/AB/ONE"
MAP = "/Game/Maps/A"


def _around_a_save(tmp_path, write):
    """Snapshots before and after `write(root)` touched the level's files."""
    root = _level_on_disk(tmp_path)
    files, dirs = tan.level_watch(str(root), MAP)
    before = tan.snapshot(files, dirs)
    write(root)
    touched = {ONE: tan.package_file_candidates(str(root), ONE)[1], MAP: tan.package_file_candidates(str(root), MAP)[0]}
    return touched, before, tan.snapshot(files, dirs)


def _write_both(root):
    _touch(root / "Maps" / "A.umap", b"map, marked")
    _touch(root / "__ExternalActors__" / "Maps" / "A" / "0" / "AB" / "ONE.uasset", b"one, stamped")


def test_verify_save_exactly_what_was_asked(tmp_path):
    touched, before, after = _around_a_save(tmp_path, _write_both)
    saved, also_saved, other_dirty, other_files, verified = tan.verify_save(touched, before, after, dirty_after=[])
    assert [e["package"] for e in saved] == sorted([ONE, MAP])
    assert all(e["saved"] and e["mtime_moved"] and not e["still_dirty"] for e in saved)
    assert (also_saved, other_dirty, other_files, verified) == ([], [], [], True)
    # The size of each file, before and after: a stamp is tens of bytes, and a reader should see
    # a change that is not.
    by_package = {e["package"]: e for e in saved}
    assert (by_package[ONE]["size_before"], by_package[ONE]["size_after"]) == (len(b"one"), len(b"one, stamped"))
    assert (by_package[MAP]["size_before"], by_package[MAP]["size_after"]) == (len(b"map"), len(b"map, marked"))


def test_verify_save_a_touched_package_that_was_not_written(tmp_path):
    def only_the_map(root):
        _touch(root / "Maps" / "A.umap", b"map, marked")
    touched, before, after = _around_a_save(tmp_path, only_the_map)
    saved, _also, _dirty, _files, verified = tan.verify_save(touched, before, after, dirty_after=[ONE])
    by_package = {e["package"]: e for e in saved}
    assert by_package[MAP]["saved"] is True
    assert by_package[ONE] == {"package": ONE, "file": touched[ONE].replace("\\", "/"), "mtime_moved": False,
                               "still_dirty": True, "size_before": 3, "size_after": 3, "saved": False}
    assert verified is False


def test_verify_save_written_but_still_dirty_is_not_saved(tmp_path):
    touched, before, after = _around_a_save(tmp_path, _write_both)
    saved, _also, other_dirty, _files, verified = tan.verify_save(touched, before, after, dirty_after=[MAP])
    assert {e["package"]: e["saved"] for e in saved} == {ONE: True, MAP: False}
    assert other_dirty == [] and verified is False


def test_verify_save_says_which_other_file_changed(tmp_path):
    def with_built_data(root):
        _write_both(root)
        _touch(root / "Maps" / "A_BuiltData.uasset", b"built, again")
        (root / "__ExternalActors__" / "Maps" / "A" / "0" / "AB" / "NEW.uasset").write_bytes(b"new")
    touched, before, after = _around_a_save(tmp_path, with_built_data)
    saved, also_saved, _dirty, other_files, verified = tan.verify_save(touched, before, after, dirty_after=[])
    assert all(e["saved"] for e in saved) and also_saved == []
    assert [Path(f.split(" (")[0]).name + " (" + f.split(" (")[1] for f in other_files] == [
        "A_BuiltData.uasset (changed)", "NEW.uasset (added)"]
    assert verified is False


def test_verify_save_expects_the_built_data_the_library_named_and_nothing_else(tmp_path):
    def with_built_data(root):
        _write_both(root)
        _touch(root / "Maps" / "A_BuiltData.uasset", b"built, again")
    touched, before, after = _around_a_save(tmp_path, with_built_data)
    built_file = tan.package_file_candidates(str(tmp_path / "Content"), MAP + "_BuiltData")[1]
    saved, also_saved, other_dirty, other_files, verified = tan.verify_save(
        touched, before, after, dirty_after=[], built_data=[(MAP, MAP + "_BuiltData", built_file)])
    # Written with its map by the editor's save: listed apart, and not a failure.
    assert also_saved == [{"map": MAP, "package": MAP + "_BuiltData", "file": built_file.replace("\\", "/"),
                           "mtime_moved": True, "size_before": len(b"built"), "size_after": len(b"built, again")}]
    assert (other_dirty, other_files, verified) == ([], [], True)
    # The SAME change with nobody having named that package: a file that changed unasked.
    _saved, also_saved, _dirty, other_files, verified = tan.verify_save(touched, before, after, dirty_after=[])
    assert also_saved == [] and len(other_files) == 1 and verified is False
    # Named, and a built-data package whose file could not be located: listed, with no file.
    _saved, also_saved, _dirty, other_files, verified = tan.verify_save(
        touched, before, after, dirty_after=[MAP + "_BuiltData"], built_data=[(MAP, MAP + "_BuiltData", None)])
    assert also_saved[0]["file"] == "" and also_saved[0]["mtime_moved"] is False
    assert len(other_files) == 1 and verified is False               # the file that moved is still said


def test_packages_of_level():
    levels = ["/Game/Maps/A", "/Game/Maps/A_Sub"]
    dirty = ["/Game/Maps/A", "/Game/__ExternalActors__/Maps/A/0/AB/ONE", "/Game/__ExternalObjects__/Maps/A_Sub/1/CD/TWO",
             "/Game/Maps/Neighbour", "/Game/__ExternalActors__/Maps/AB/0/AB/NOT", "/Game/Materials/M_Wall",
             "/Other/__ExternalActors__/Maps/A/0/AB/OTHERMOUNT", "/game/maps/a_sub"]
    assert tan.packages_of_level(dirty, levels) == sorted([
        "/Game/Maps/A", "/Game/__ExternalActors__/Maps/A/0/AB/ONE", "/Game/__ExternalObjects__/Maps/A_Sub/1/CD/TWO",
        "/game/maps/a_sub"])
    assert tan.packages_of_level(dirty, []) == []


def test_verify_save_another_package_left_dirty(tmp_path):
    touched, before, after = _around_a_save(tmp_path, _write_both)
    other = "/Game/__ExternalActors__/Maps/A/0/AB/TWO"
    # Dirtied by the tag or the save itself: the save is not verified...
    _saved, _also, other_dirty, _files, verified = tan.verify_save(touched, before, after, dirty_after=[other])
    assert other_dirty == [other] and verified is False
    # ...already dirty before the tag (a package that is not the level's): listed, and not this run's doing.
    _saved, _also, other_dirty, _files, verified = tan.verify_save(touched, before, after, dirty_after=[other], dirty_before=[other])
    assert other_dirty == [other] and verified is True


def test_verify_save_a_package_whose_file_was_not_located(tmp_path):
    touched, before, after = _around_a_save(tmp_path, _write_both)
    touched[ONE] = None
    saved, _also, _dirty, other_files, verified = tan.verify_save(touched, before, after, dirty_after=[])
    by_package = {e["package"]: e for e in saved}
    assert by_package[ONE]["saved"] is False and by_package[ONE]["file"] == ""
    assert verified is False
    assert any("ONE.uasset (changed)" in f for f in other_files)      # the file that moved is still said


# --- the report ---

REPORT_FIELDS = [
    "report_version", "ok", "map", "action", "scope", "restamp", "refused", "error", "levels", "loaded",
    "packages_dirty_before", "before", "tagged", "mark_written", "mark_removed", "packages_touched", "save_call_ok",
    "packages_saved", "also_saved_with_map", "other_packages_dirty", "other_files_changed", "save_verified", "after",
    "on_disk"]


def test_build_report_has_every_field_whatever_it_is_given():
    assert list(tan.build_report()) == REPORT_FIELDS
    assert list(tan.build_report(refused="arguments: nonsense")) == REPORT_FIELDS
    json.dumps(tan.build_report())                                    # and it is JSON as it stands


def test_build_report_refuses_a_field_it_does_not_know():
    with pytest.raises(KeyError):
        tan.build_report(pakages_saved=[])


@pytest.mark.parametrize("fields, ok", [
    ({}, False),                                                              # it did not get anywhere
    ({"refused": "the level lists a sublevel whose file is missing", "after": {}}, False),
    ({"error": "Traceback ...", "save_verified": True, "packages_touched": ["/Game/A"]}, False),
    ({"packages_touched": ["/Game/A"], "save_verified": False, "after": {"verdict": "clean"}}, False),
    ({"packages_touched": ["/Game/A"], "save_verified": True, "after": {"verdict": "problems"}}, True),
    # Nothing to do is a run that went well: nothing touched, nothing to save, and an audit after.
    ({"packages_touched": [], "after": {"verdict": "clean"}}, True),
    ({"packages_touched": []}, False),
    # Touched and never saved (the save was not reached) is not ok.
    ({"packages_touched": ["/Game/A"], "after": {"verdict": "clean"}}, False),
])
def test_build_report_ok(fields, ok):
    assert tan.build_report(**fields)["ok"] is ok


def test_prepare_report_proves_the_path_with_a_placeholder(tmp_path):
    path = tmp_path / "out" / "tag.json"
    assert tan.prepare_report(str(path)) == ""
    # A run that dies now leaves this, and not an earlier run's `ok`.
    assert json.loads(path.read_text(encoding="utf-8")) == {"ok": False, "error": "run did not finish"}
    # A report left by an earlier run is replaced by the placeholder.
    tan.write_report(str(path), tan.build_report(map="/Game/Maps/A", packages_touched=[], after={"verdict": "clean"}))
    assert json.loads(path.read_text(encoding="utf-8"))["ok"] is True
    assert tan.prepare_report(str(path)) == ""
    assert json.loads(path.read_text(encoding="utf-8"))["ok"] is False


def test_prepare_report_never_replaces_a_read_only_file(tmp_path):
    path = tmp_path / "tag.json"
    path.write_text('{"kept_by": "its owner"}', encoding="utf-8")
    os.chmod(path, 0o444)
    said = tan.prepare_report(str(path))
    assert "exists and is read-only: it is not replaced" in said
    assert path.read_text(encoding="utf-8") == '{"kept_by": "its owner"}' and not os.access(path, os.W_OK)
    os.chmod(path, 0o644)


def test_prepare_report_says_why_a_path_cannot_be_written(tmp_path):
    blocker = tmp_path / "a_file"
    blocker.write_text("not a folder")
    said = tan.prepare_report(str(blocker / "tag.json"))          # its folder is a file
    assert "cannot be written" in said
    assert "no report file was named" in tan.prepare_report("")
