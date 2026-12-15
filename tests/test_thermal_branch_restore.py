"""The scene tool's way back (Content/Python/thermal_branch_restore.py), without an editor: files the tool made are
deleted, backed-up files are put back and checked by their sha256, and a backup that does not match is a failure."""
import hashlib
import importlib.util
import json
import pathlib

_SPEC = importlib.util.spec_from_file_location(
    "thermal_branch_restore",
    pathlib.Path(__file__).resolve().parents[1] / "Content" / "Python" / "thermal_branch_restore.py")
restore_mod = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(restore_mod)


def _sha(data):
    return hashlib.sha256(data).hexdigest()


def _setup(tmp_path, backup_bytes=b"original"):
    project, backup = tmp_path / "project", tmp_path / "backup"
    (project / "Content" / "M").mkdir(parents=True)
    (project / "Content" / "M" / "Edited.uasset").write_bytes(b"edited by the tool")
    (project / "Content" / "M" / "Copy.uasset").write_bytes(b"made by the tool")
    (backup / "Content" / "M").mkdir(parents=True)
    (backup / "Content" / "M" / "Edited.uasset").write_bytes(backup_bytes)
    (backup / "manifest.json").write_text(json.dumps({
        "project": "D:/somewhere/else", "files": {"Content/M/Edited.uasset": _sha(b"original")},
        "new_files": ["Content/M/Copy.uasset", "Content/M/Gone.uasset"]}))
    return project, backup


def test_restore_puts_back_checks_and_deletes(tmp_path):
    project, backup = _setup(tmp_path)
    assert restore_mod.main([str(backup), "--project", str(project)]) == 0
    assert (project / "Content" / "M" / "Edited.uasset").read_bytes() == b"original"
    assert not (project / "Content" / "M" / "Copy.uasset").exists()
    result = json.loads((backup / "restore_result.json").read_text())
    assert result["restored"] == ["Content/M/Edited.uasset"]
    assert result["removed"] == ["Content/M/Copy.uasset"]   # a listed file already gone is no failure
    assert result["failed"] == []


def test_a_backup_that_does_not_match_its_sha256_fails(tmp_path):
    project, backup = _setup(tmp_path, backup_bytes=b"not the original")
    assert restore_mod.main([str(backup), "--project", str(project)]) == 1
    result = json.loads((backup / "restore_result.json").read_text())
    assert result["failed"] and result["failed"][0][0] == "Content/M/Edited.uasset"
