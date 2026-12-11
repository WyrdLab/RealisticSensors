"""Launch-command construction for run_workflow. Windows builds a raw quoted
string (CreateProcess semantics); POSIX builds an argv list (execve semantics,
widened from Windows-only by the owner for the server sweep, 2026-07-30). The
`posix` kwarg pins the branch so both are testable on any platform. No UE, no
subprocess — pure string/path logic."""
import importlib.util
import pathlib

import pytest

_MOD = pathlib.Path(__file__).resolve().parents[1] / "run_workflow.py"
spec = importlib.util.spec_from_file_location("run_workflow", _MOD)
rw = importlib.util.module_from_spec(spec)
spec.loader.exec_module(rw)


def _paths():
    return {
        "ue_editor": "C:/Program Files/Epic Games/UE_5.7/Engine/Binaries/Win64/UnrealEditor.exe",
        "project_file": "D:/Projects/Example/Example.uproject",
        "sequence_py": "D:/Projects/Example/Plugins/RealisticSensors/ExternalAssets/render_api/sequence.py",
    }


def test_build_command_threads_result_file():
    settings = {"render": True, "show_editor": True, "exec_cmds": []}
    cmd = rw.build_command(_paths(), "D:/cfg.json", settings,
                           result_file="D:/out/render_result.json", posix=False)
    assert "--result-file D:/out/render_result.json" in cmd
    assert "--render" in cmd
    assert "UnrealEditor.exe" in cmd


def test_build_command_no_result_file_omits_flag():
    settings = {"render": True, "show_editor": True, "exec_cmds": []}
    cmd = rw.build_command(_paths(), "D:/cfg.json", settings, posix=False)
    assert "--result-file" not in cmd


def test_build_command_no_render_and_offscreen():
    settings = {"render": False, "show_editor": False, "exec_cmds": []}
    cmd = rw.build_command(_paths(), "D:/cfg.json", settings, posix=False)
    assert "--render" not in cmd
    assert "-RenderOffscreen" in cmd


def test_build_command_prepends_exec_cmds():
    settings = {"render": True, "show_editor": True, "exec_cmds": ["r.ForceLOD 0"]}
    cmd = rw.build_command(_paths(), "D:/cfg.json", settings, posix=False)
    # exec_cmds run before the py invocation, comma-separated inside one -ExecCmds
    assert '-ExecCmds="r.ForceLOD 0, py ' in cmd


def _linux_paths():
    return {
        "ue_editor": "/opt/unreal/5.7.4/Engine/Binaries/Linux/UnrealEditor",
        "project_file": "/srv/projects/example/Example.uproject",
        "sequence_py": "/srv/projects/example/Plugins/RealisticSensors/ExternalAssets/render_api/sequence.py",
    }


def test_build_command_posix_is_argv_list():
    # A string on POSIX would be exec'd as one FILENAME (the 2026-07-30 server
    # bring-up failure); the list contract is what launch() hands to execve.
    settings = {"render": True, "show_editor": False, "exec_cmds": ["r.ForceLOD 0"]}
    cmd = rw.build_command(_linux_paths(), "/tmp/cfg.json", settings, posix=True)
    assert isinstance(cmd, list)
    assert cmd[0] == "/opt/unreal/5.7.4/Engine/Binaries/Linux/UnrealEditor"
    assert cmd[1].endswith(".uproject")
    assert "-RenderOffscreen" in cmd


def test_build_command_posix_execcmds_is_one_unquoted_element():
    # UE receives the argv element verbatim: literal quotes would become part of
    # the value, so the POSIX form must contain NO double-quote characters.
    settings = {"render": True, "show_editor": True, "exec_cmds": ["r.ForceLOD 0"]}
    cmd = rw.build_command(_linux_paths(), "/tmp/cfg.json", settings, posix=True)
    exec_args = [a for a in cmd if a.startswith("-ExecCmds=")]
    assert len(exec_args) == 1
    assert '"' not in exec_args[0]
    assert exec_args[0].startswith("-ExecCmds=r.ForceLOD 0, py ")


@pytest.mark.parametrize("posix", [True, False])
def test_build_command_rejects_spaces_in_execcmds_paths(posix):
    # UE splits the py command on whitespace with no quoting layer — a clone
    # under "Unreal Projects" must fail HERE, not as garbage argv inside UE.
    settings = {"render": True, "show_editor": True, "exec_cmds": []}
    paths = _linux_paths() | {"sequence_py":
                              "/srv/Unreal Projects/x/sequence.py"}
    with pytest.raises(ValueError, match="space or comma"):
        rw.build_command(paths, "/tmp/cfg.json", settings, posix=posix)


def test_load_workflow_settings_reads_utf8_under_a_cp1252_locale(tmp_path, monkeypatch):
    """A config is UTF-8 (expected_frames and validate_json read it so). Under a cp1252 Windows locale an
    open() without `encoding` stops on "Ł" (C5 81; 0x81 is unmapped in cp1252). The locale is simulated:
    an open() given no encoding uses cp1252."""
    import builtins
    real_open = builtins.open

    def cp1252_locale_open(file, mode="r", *args, encoding=None, **kwargs):
        if "b" not in mode and encoding is None:
            encoding = "cp1252"
        return real_open(file, mode, *args, encoding=encoding, **kwargs)

    cfg = tmp_path / "c.json"
    cfg.write_text('{"workflow": {"render": false}, "actors": [{"name": "Łódź"}]}', encoding="utf-8")
    monkeypatch.setattr(rw, "open", cp1252_locale_open, raising=False)
    assert rw.load_workflow_settings(cfg)["render"] is False
