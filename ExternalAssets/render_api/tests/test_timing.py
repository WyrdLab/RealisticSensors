"""Tests for render progress and job timing in run_workflow.

Progress is read from the LOG's engine frame counter, not by counting output
files, because the log read is O(1) while every counting approach grows with the
run (W012: 25.43s rglob vs 0.052s scandir vs 0.0035s log tail, same 5978-file
tree). The load-bearing tests here are the ones that fence that choice:

  - test_frame_ignores_body_brackets     log BODIES contain brackets too, and a
                                         loose regex silently reports garbage
  - test_frame_survives_partial_line     a tail read starts mid-line by nature
  - test_tail_read_is_constant_cost      the whole justification for the design
  - test_timing_written_when_render_fails  a timing file that only appears on
                                         success cannot tell you how long the
                                         failures took
"""
import importlib.util
import io
import json
import pathlib

import pytest

_MOD = pathlib.Path(__file__).resolve().parents[1] / "run_workflow.py"
spec = importlib.util.spec_from_file_location("run_workflow_timing", _MOD)
rw = importlib.util.module_from_spec(spec)
spec.loader.exec_module(rw)


# Real prefixes, copied from a run90 log (2026-08-03).
def _line(frame: int, body: str = "LogTemp: x") -> str:
    return f"[2026.08.03-12.07.31:550][{frame:3d}]{body}\n"


# ── read_log_frame ───────────────────────────────────────────────────────────
def test_frame_reads_last_prefix(tmp_path):
    log = tmp_path / "workflow.log"
    log.write_text(_line(1) + _line(200) + _line(389))
    assert rw.read_log_frame(log) == 389


def test_frame_ignores_body_brackets(tmp_path):
    """Bracketed digits appear in log BODIES all the time — MRQ writes
    '[550] Finished processing Camera Cut [1/1]'. Anchoring to the line prefix is
    what keeps '1' from being read as the current frame."""
    log = tmp_path / "workflow.log"
    log.write_text(_line(550, "LogMovieRenderPipeline: [550] Finished processing "
                              "Camera Cut [1/1].") +
                   _line(552, "LogConfig: Set CVar [[r.ViewDistanceScale:1.0]]"))
    assert rw.read_log_frame(log) == 552


def test_frame_survives_partial_first_line(tmp_path):
    """A tail read begins wherever the byte offset lands, so the first line in the
    buffer is usually a fragment. It must be skipped, not misparsed."""
    log = tmp_path / "workflow.log"
    log.write_text("31:550][999]LogTemp: truncated fragment\n" + _line(42))
    assert rw.read_log_frame(log) == 42


def test_frame_none_before_any_line(tmp_path):
    """UE writes hundreds of untimestamped boot lines before the logger exists."""
    log = tmp_path / "workflow.log"
    log.write_text("LogWindows: Failed to load 'aqProf.dll' (GetLastError=126)\n")
    assert rw.read_log_frame(log) is None
    assert rw.read_log_frame(tmp_path / "absent.log") is None


def test_tail_read_is_constant_cost(tmp_path):
    """The reason this design exists: cost must not grow with the run. A log 500x
    longer must read the same amount of data, not 500x more.

    Ticks are written `% 1000`, as UE writes them. This test previously used a bare
    range(50_000) and asserted 49_999 — a 5-digit prefix UE cannot emit — which read
    as evidence that large counters parse fine in the field. They never appear;
    the counter wraps (see the unwrap tests below). The cost claim is the point
    here, so the values must not quietly assert a false model alongside it."""
    small, big = tmp_path / "s.log", tmp_path / "b.log"
    small.write_text(_line(10))
    big.write_text("".join(_line(i % 1000) for i in range(50_000)))
    assert rw.read_log_frame(small) == 10
    assert rw.read_log_frame(big) == 49_999 % 1000      # 999, not 49_999
    assert big.stat().st_size > 500 * small.stat().st_size
    # Whatever the file size, only the tail window is ever read.
    assert rw._TAIL_BYTES <= 65536


# ── expected_frames ──────────────────────────────────────────────────────────
def test_expected_frames_matches_engine(tmp_path):
    """18.186530061997978 * 30 -> 546, the exact figure the editor independently
    wrote as frames_expected for run90. If these ever diverge the ETA is lying."""
    cfg = tmp_path / "run90.json"
    cfg.write_text(json.dumps({"sequence_settings": {
        "length_seconds": 18.186530061997978, "fps": 30}}))
    assert rw.expected_frames(cfg) == 546


def test_expected_frames_none_when_absent(tmp_path):
    """An MRQ-only config drives no sequence; progress degrades to a bare frame
    number rather than crashing the render."""
    cfg = tmp_path / "c.json"
    cfg.write_text(json.dumps({"workflow": {}}))
    assert rw.expected_frames(cfg) is None


@pytest.mark.parametrize("ss, frames", [
    ({}, 300),                        # 10.0 s at 30 fps, sequence.py's defaults
    ({"fps": 24}, 240),
    ({"length_seconds": 2}, 60),
])
def test_expected_frames_takes_the_editors_defaults(tmp_path, ss, frames):
    """sequence.py gives a config without length_seconds or fps 10.0 s and 30 fps, and records the
    count in render_result.json; timing.json's frames_expected must not be null beside it."""
    cfg = tmp_path / "c.json"
    cfg.write_text(json.dumps({"sequence_settings": ss}))
    assert rw.expected_frames(cfg) == frames


def test_expected_frames_falls_back_on_a_dilation_time_that_is_not_a_number(tmp_path):
    """"time": null raised TypeError out of DilationMap, past the ValueError fallback."""
    cfg = tmp_path / "c.json"
    cfg.write_text(json.dumps({"sequence_settings": {"length_seconds": 10.0, "fps": 30},
                               "time_dilation": [{"time": None, "value": 2.0}]}))
    assert rw.expected_frames(cfg) == 300


def test_expected_frames_is_the_editors_formula(tmp_path):
    """2315.31 s * 30 fps = 69459.3. render_result.json and timing.json once disagreed
    about it, 69460 against 69459 (reported by rsforge, 2026-08-26). Both must carry the
    editor's figure: the sequence plays to frame round(69459.3) = 69459, so 69459 is
    expected (2026-11-04: the 69460 counted to the unrounded length; no disk count of
    that series is on record)."""
    cfg = tmp_path / "series2.json"
    cfg.write_text(json.dumps({"sequence_settings": {
        "length_seconds": 2315.31, "fps": 30}}))
    assert rw.expected_frames(cfg) == 69459
    assert rw.expected_frames(cfg) == rw.DilationMap.from_config(
        None, 2315.31).expected_frames(30)


def test_expected_frames_follows_time_dilation(tmp_path):
    """A constant 2x dilation halves the video; the plain product never knew.
    The number asserted is DilationMap's own, so this pins delegation, not
    the dilation model (test_dilation_map.py owns that)."""
    keys = [{"time": 0.0, "value": 2.0, "interp": "constant"}]
    cfg = tmp_path / "dilated.json"
    cfg.write_text(json.dumps({"sequence_settings": {"length_seconds": 10.0, "fps": 30},
                               "time_dilation": keys}))
    expected = rw.DilationMap.from_config(keys, 10.0).expected_frames(30)
    assert expected != 300
    assert rw.expected_frames(cfg) == expected


def test_expected_frames_survives_a_dilation_the_editor_will_refuse(tmp_path):
    """A bad curve raises in DilationMap; the render fails on the same input
    moments later. Until then the denominator falls back to the plain product
    rather than taking the launch banner down with it."""
    cfg = tmp_path / "bad.json"
    cfg.write_text(json.dumps({"sequence_settings": {"length_seconds": 10.0, "fps": 30},
                               "time_dilation": [{"time": 0.0, "value": -1.0}]}))
    assert rw.expected_frames(cfg) == 300


# ── ProgressReporter ─────────────────────────────────────────────────────────
def _reporter(tmp_path, total=546, tty=False, frames=()):
    log = tmp_path / "workflow.log"
    log.write_text("".join(_line(f) for f in frames) or "boot\n")
    return rw.ProgressReporter(log, total, label="run90",
                               stream=io.StringIO(), isatty=tty), log


def test_zero_frame_reads_as_starting(tmp_path):
    """The counter sits at 0 through boot and shader compilation. Printing '0%'
    there would claim the render had started and stalled; it has not started."""
    r, _ = _reporter(tmp_path, frames=(0,))
    r.poll(100.0)
    assert "starting" in r.line(100.0)
    assert "%" not in r.line(100.0)


def test_rate_excludes_startup(tmp_path):
    """Rate is measured from the FIRST frame seen, not from launch. Including a
    20-minute shader compile would drag the live rate toward zero and inflate the
    ETA at exactly the moment it is most looked at."""
    r, log = _reporter(tmp_path, frames=(100,))
    r.poll(1000.0)                      # first sighting at t=1000, frame 100
    log.write_text("".join(_line(f) for f in (100, 200)))
    r.poll(1010.0)                      # +100 frames in 10s
    assert r.rate(1010.0) == pytest.approx(10.0)
    assert r.eta_s(1010.0) == pytest.approx((546 - 200) / 10.0)


def test_percentage_clamped_at_100(tmp_path):
    """The counter counts engine ticks, not written frames, and overshoots near
    the end (554 against 546 expected on run90). It must not print 101%."""
    r, _ = _reporter(tmp_path, frames=(554,))
    r.poll(10.0)
    assert "100%" in r.line(10.0)


# ── The %1000 wrap (2026-08-03 incident) ─────────────────────────────────────
# UE writes GFrameCounter % 1000 in the prefix, so the counter resets every 1000
# ticks. run90 was 546 frames — entirely inside the first cycle — so every test
# below is a size the original design was never exercised at.
def test_unwrap_passes_the_first_reading_through():
    assert rw.unwrap_frame(None, 0) == 0
    assert rw.unwrap_frame(None, 742) == 742


def test_unwrap_advances_within_a_cycle():
    assert rw.unwrap_frame(100, 120) == 120
    assert rw.unwrap_frame(998, 999) == 999


def test_unwrap_reconstructs_across_the_wrap():
    """The exact transition seen in the failing series0 log: 990 -> 9."""
    assert rw.unwrap_frame(990, 9) == 1009
    assert rw.unwrap_frame(1009, 29) == 1029


def test_unwrap_handles_repeated_and_static_readings():
    """A quiet poll re-reads the same tail; that must not invent 1000 ticks."""
    assert rw.unwrap_frame(1500, 500) == 1500
    assert rw.unwrap_frame(0, 0) == 0


def test_unwrap_is_length_agnostic():
    """10, 100, 1k, 10k, 100k frames — the counter has no notion of run length,
    and the bug existed precisely because only one size was ever tried."""
    for total in (10, 100, 1_000, 10_000, 100_000):
        frame = None
        for tick in range(total + 1):
            frame = rw.unwrap_frame(frame, tick % 1000)
        assert frame == total, f"length sweep failed at {total}"


def test_poll_keeps_advancing_across_a_wrap(tmp_path):
    """The reported bug: the line froze at 990 while frames kept rendering."""
    r, log = _reporter(tmp_path, total=2352, frames=(989,))
    r.poll(1.0)
    assert r.frame == 989
    log.write_text(_line(9))            # 1009 in true terms
    r.poll(2.0)
    assert r.frame == 1009


def test_poll_across_two_wraps_reaches_the_real_total(tmp_path):
    """series0: 2352 expected frames, log peaks at 990, ends at 360. Unwrapped it
    must reach 2360 — matching MRQ's own '[2356] Finished processing Camera Cut'
    within the 8-tick setup offset."""
    r, log = _reporter(tmp_path, total=2352, frames=(0,))
    for raw in (500, 990, 9, 500, 989, 9, 360):
        log.write_text(_line(raw))
        r.poll(10.0)
    assert r.frame == 2360
    assert "100%" in r.line(10.0)       # 2360 clamped against 2352


def test_percentage_advances_past_the_first_cycle(tmp_path):
    """Guards the user-visible symptom directly: with a >999 total, the percentage
    must keep climbing after the wrap instead of sticking."""
    r, log = _reporter(tmp_path, total=2000, frames=(990,))
    r.poll(1.0)
    early = r.line(1.0)
    log.write_text(_line(500))          # 1500 in true terms -> 75%
    r.poll(2.0)
    assert "49%" in early and "75%" in r.line(2.0)


def test_non_tty_uses_newlines_on_a_slower_cadence(tmp_path):
    """Redirected output and nohup are how the server runs. Carriage returns
    collapse a whole run into one unreadable line there."""
    r, _ = _reporter(tmp_path, tty=False, frames=(100,))
    r.poll(0.0)
    r.poll(1.0)                        # inside the interval — must not print again
    out = r.stream.getvalue()
    assert "\r" not in out
    assert out.count("\n") == 1


def test_tty_overwrites_in_place(tmp_path):
    r, _ = _reporter(tmp_path, tty=True, frames=(100,))
    r.poll(0.0)
    assert r.stream.getvalue().startswith("\r")


def test_broken_stream_never_kills_a_render(tmp_path):
    """Reporting is advisory. A closed pipe must not take a two-hour render with
    it."""
    class _Broken(io.StringIO):
        def write(self, s): raise OSError("broken pipe")

    log = tmp_path / "workflow.log"
    log.write_text(_line(5))
    r = rw.ProgressReporter(log, 546, stream=_Broken(), isatty=True)
    r.poll(1.0)                        # must not raise
    r.finish(2.0)


# ── log facts + timing.json ──────────────────────────────────────────────────
_REAL_LOG = """LogWindows: Failed to load 'aqProf.dll' (GetLastError=126)
[2026.08.03-12.05.48:650][  0]LogRHI: Using Default RHI: D3D12
[2026.08.03-12.05.49:056][  0]LogD3D12RHI:   Driver Version: 581.57 (internal:32.0.15.8157)
[2026.08.03-12.05.49:409][  0]LogInit: CPU Page size=4096, Cores=64
[2026.08.03-12.05.49:409][  0]LogMemory: Process Physical Memory: 832.96 MB used, 1148.28 MB peak
[2026.08.03-12.05.49:409][  0]LogMemory: Physical Memory: 38404.98 MB used,  59749.70 MB free, 98154.68 MB total
[2026.08.03-12.05.50:024][  0]LogRHI:             Name: NVIDIA GeForce RTX 4090
[2026.08.03-12.05.51:084][  0]LogShaderCompilers: Guid format shader working directory
[2026.08.03-12.05.55:660][  0]LogShaderCompilers: Display: Autogen file is unchanged
[2026.08.03-12.06.12:238][  0]LogMovieRenderPipeline: MoviePipelineLinearExecutorBase starting 1 jobs.
[2026.08.03-12.08.02:956][552]LogMovieRenderPipeline: Movie Pipeline completed. Duration: +00:01:48.851
[2026.08.03-12.08.06:960][554]LogShaderCompilers: Display: Shaders left to compile 0
"""


def test_parse_log_facts_real_shapes(tmp_path):
    """Every pattern here was verified against a real run90 log. They are the whole
    reason the host block costs nothing — UE already writes all of it."""
    log = tmp_path / "workflow.log"
    log.write_text(_REAL_LOG)
    f = rw.parse_log_facts(log)
    assert f["render_s"] == pytest.approx(108.851)
    assert f["host"] == {"rhi": "D3D12", "driver": "581.57", "cores": 64,
                         "ram_mb": 98155, "gpu": "NVIDIA GeForce RTX 4090"}


def test_shader_span_stops_at_render_start(tmp_path):
    """The trailing 'Shaders left to compile 0' lands AFTER the render. Counting it
    would report a 135s shader phase for a run whose cache was warm."""
    log = tmp_path / "workflow.log"
    log.write_text(_REAL_LOG)
    assert rw.parse_log_facts(log)["shader_compile_s"] == pytest.approx(4.58, abs=0.01)


def test_log_start_skips_untimestamped_head(tmp_path):
    """UE writes 398 untimestamped lines before its logger exists in a real run.
    A short scan cap silently returned None here and left startup_s unmeasurable."""
    log = tmp_path / "workflow.log"
    log.write_text("boot noise\n" * 400 + _REAL_LOG)
    assert rw._log_start_ts(log) is not None


def test_timing_has_both_rates(tmp_path):
    """fps_render says how hard the scene is; fps_job says how long a sweep takes.
    They differ by 30% on a short run and conflating them mis-plans a batch."""
    log = tmp_path / "workflow.log"
    log.write_text(_REAL_LOG)
    d = rw.write_timing(tmp_path / "timing.json", run_id="run90",
                        started_wall=0.0, total_s=141.4, frames_expected=546,
                        engine_ticks_seen=554, exit_code=0, editor_exit_code=0, logfile=log)
    assert d["fps_render"] == pytest.approx(5.02, abs=0.01)
    assert d["fps_job"] == pytest.approx(3.86, abs=0.01)
    assert d["render_s"] == pytest.approx(108.85, abs=0.01)
    assert json.loads((tmp_path / "timing.json").read_text())["run_id"] == "run90"


def test_timing_written_when_render_fails(tmp_path):
    """The run you most need timings for is the one that died. On failure the
    count comes from the log/output tree, since render_result.json was never
    written — and never from frames_expected, which would report a dead run as the
    fastest in the batch."""
    log = tmp_path / "workflow.log"
    log.write_text(_REAL_LOG)
    d = rw.write_timing(tmp_path / "timing.json", run_id="run90",
                        started_wall=0.0, total_s=60.0, frames_expected=546,
                        engine_ticks_seen=120, exit_code=rw.RC_STALL, editor_exit_code=rw.RC_STALL, logfile=log)
    assert (tmp_path / "timing.json").exists()
    assert d["exit_code"] == rw.RC_STALL
    assert d["engine_ticks_seen"] == 120
    assert d["fps_job"] == pytest.approx(2.0)


def test_failed_run_rate_prefers_frames_actually_written(tmp_path):
    """frames_rendered beats the tick count when both exist: it is what landed on
    disk. Before 2026-08-03 this branch used the RAW %1000 counter, so a stalled
    2352-frame render computed its rate from 360."""
    log = tmp_path / "workflow.log"
    log.write_text(_REAL_LOG)
    d = rw.write_timing(tmp_path / "timing.json", run_id="series0",
                        started_wall=0.0, total_s=60.0, frames_expected=2352,
                        engine_ticks_seen=1208, frames_rendered=1200,
                        exit_code=rw.RC_STALL, editor_exit_code=rw.RC_STALL, logfile=log)
    assert d["frames_rendered"] == 1200
    assert d["fps_job"] == pytest.approx(20.0)      # 1200/60, not 1208 or 2352


def test_timing_records_both_exit_codes(tmp_path):
    """`exit_code` is the code run_workflow EXITS with; `editor_exit_code` the editor's. A run that
    run_workflow fails after a full render (actor_names_error, exit 1) had an editor that exited
    0: recording the editor's code alone made that run read as a success."""
    log = tmp_path / "workflow.log"
    log.write_text(_REAL_LOG)
    d = rw.write_timing(tmp_path / "timing.json", run_id="run90", started_wall=0.0, total_s=141.4,
                        frames_expected=546, engine_ticks_seen=554, exit_code=1, editor_exit_code=0, logfile=log)
    on_disk = json.loads((tmp_path / "timing.json").read_text())
    assert on_disk["exit_code"] == 1 and on_disk["editor_exit_code"] == 0
    # The rate's numerator asks whether the EDITOR exited cleanly: the render did complete.
    assert d["fps_render"] == pytest.approx(5.02, abs=0.01)


def _finish(tmp_path, monkeypatch, result, editor_rc=0, launch_error=None):
    """Run finish_run as main's `finally` does: judge the run, write timing.json, return the code."""
    log = tmp_path / "workflow.log"
    log.write_text(_REAL_LOG)
    result_file = tmp_path / "render_result.json"
    if result is not None:
        result_file.write_text(json.dumps(result))
    else:
        result_file.unlink(missing_ok=True)       # the editor died before writing one
    out = rw.finish_run(result_file, editor_rc, frames_rendered=546, launch_error=launch_error,
                        timing_path=tmp_path / "timing.json", run_id="run90", started_wall=0.0, total_s=141.4,
                        frames_expected=546, engine_ticks_seen=554, logfile=log)
    return out, json.loads((tmp_path / "timing.json").read_text())


def test_finish_run_records_the_code_run_workflow_exits_with(tmp_path, monkeypatch):
    # A full render that run_workflow fails on the recording's names: exit 1, the editor's 0.
    (code, message), timing = _finish(tmp_path, monkeypatch, {
        "status": "actor_names_error", "outcome": "end_problems", "frames_expected": 546, "error": "names",
        "actor_names_end": {"outcome": "problems", "headline": "names", "worlds_started": 1, "worlds_ended": 1,
                            "reports": [{"unnamed_count": 1, "unnamed": [], "shared_count": 0, "shared": []}]}})
    assert code == 1 and "WAS rendered" in message
    assert timing["exit_code"] == 1 and timing["editor_exit_code"] == 0
    # A success: both 0.
    (code, _), timing = _finish(tmp_path, monkeypatch, {"status": "success", "frames_expected": 546})
    assert code == 0 and timing["exit_code"] == 0 and timing["editor_exit_code"] == 0
    # An editor that died without a result file: both nonzero, each its own.
    (code, _), timing = _finish(tmp_path, monkeypatch, None, editor_rc=rw.RC_STALL)
    assert code == rw.RC_STALL and timing["exit_code"] == rw.RC_STALL and timing["editor_exit_code"] == rw.RC_STALL
    (code, _), timing = _finish(tmp_path, monkeypatch, None, editor_rc=0)
    assert code == 1 and timing["exit_code"] == 1 and timing["editor_exit_code"] == 0


def test_finish_run_writes_timing_when_the_evaluation_fails_or_the_editor_never_returned(tmp_path, monkeypatch):
    def boom(*a, **k):
        raise RuntimeError("boom")
    monkeypatch.setattr(rw, "evaluate_result", boom)
    (code, message), timing = _finish(tmp_path, monkeypatch, {"status": "success"})
    assert code == 1 and "could not be evaluated" in message and "boom" in message
    assert timing["exit_code"] == 1 and timing["editor_exit_code"] == 0
    monkeypatch.undo()
    # launch() raised: no editor code. What is recorded is what the process exits with: 1 for an
    # exception (Python's own for an uncaught one), 130 for an interrupt (main exits 130 for it
    # itself), and a SystemExit's own code.
    # There is no editor code then: timing.json says null — no sentinel that a real returncode
    # (a POSIX signal kill is negative) could be mistaken for.
    for error, expected in ((RuntimeError("no editor"), 1), (KeyboardInterrupt(), 130), (SystemExit(3), 3),
                            (SystemExit("why"), 1), (SystemExit(None), 0), (SystemExit(False), 0)):
        (code, _), timing = _finish(tmp_path, monkeypatch, None, editor_rc=None, launch_error=error)
        assert code == expected and timing["exit_code"] == expected and timing["editor_exit_code"] is None, error
    assert rw.exit_code_of(KeyboardInterrupt()) == 130 and rw.exit_code_of(ValueError()) == 1


def test_a_launch_error_ends_the_run_with_the_code_timing_recorded():
    # main's last step after a launch() that raised: an interrupt exits 130 itself (re-raised, the
    # exit code would be the platform's); anything else is re-raised, which Python exits 1 for.
    with pytest.raises(SystemExit) as stopped:
        rw.end_after_launch_error(KeyboardInterrupt(), 130)
    assert stopped.value.code == 130
    boom = RuntimeError("no editor")
    with pytest.raises(RuntimeError) as raised:
        rw.end_after_launch_error(boom, 1)
    assert raised.value is boom


def test_timing_survives_an_unreadable_log(tmp_path):
    """Bookkeeping must never be the thing that fails a successful render."""
    d = rw.write_timing(tmp_path / "timing.json", run_id="x", started_wall=0.0,
                        total_s=10.0, frames_expected=None,
                        engine_ticks_seen=None, exit_code=0, editor_exit_code=0,
                        logfile=tmp_path / "nope.log")
    assert d["total_s"] == 10.0
    assert d["render_s"] is None and d["host"] == {}


# ── Completion-time counts ───────────────────────────────────────────────────
def test_read_log_ticks_unwraps_the_whole_file(tmp_path):
    """The stateless end-of-run read. read_log_frame's O(1) tail cannot unwrap —
    it sees one value — so the final tick count needs a whole-file scan."""
    log = tmp_path / "workflow.log"
    log.write_text("".join(_line(t % 1000) for t in range(2361)))
    assert rw.read_log_frame(log) == 360        # raw, wrapped
    assert rw.read_log_ticks(log) == 2360       # unwrapped


def test_count_rendered_frames_counts_only_images(tmp_path):
    d = tmp_path / "Render"
    d.mkdir()
    for i in range(5):
        (d / f"shot.{i:04d}.png").write_text("x")
    (d / "manifest.json").write_text("{}")      # not a frame
    assert rw.count_rendered_frames(d) == 5
    assert rw.count_rendered_frames(tmp_path / "absent") is None


def test_render_output_dir_resolves_the_ue_game_prefix(tmp_path):
    """Configs write output_dir UE-style; /Game/.. is the project root."""
    cfg = tmp_path / "series0.json"
    cfg.write_text(json.dumps({"sequence_settings": {
        "output_dir": "/Game/../Saved/RealisticSensors/series0/Render"}}))
    assert rw.render_output_dir(cfg, pathlib.Path("/proj")) == \
        pathlib.Path("/proj/Saved/RealisticSensors/series0/Render")
    empty = tmp_path / "e.json"                     # unset: the editor's default folder
    empty.write_text(json.dumps({"workflow": {}}))
    assert rw.render_output_dir(empty, pathlib.Path("/proj")) == pathlib.Path("/proj/Saved/RealisticSensors/Render")
    assert rw.render_output_dir(tmp_path / "absent.json", pathlib.Path("/proj")) is None


def _editor_output_path(monkeypatch, project_dir, output_dir, config):
    """sequence.resolve_output_path, the editor's, with the engine's project paths under project_dir."""
    import os
    import types
    spec = importlib.util.spec_from_file_location("sequence_for_output_dir", _MOD.parent / "sequence.py")
    seq = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(seq)
    paths = types.SimpleNamespace(project_saved_dir=lambda: f"{project_dir}/Saved/",
                                  project_content_dir=lambda: f"{project_dir}/Content/")
    monkeypatch.setattr(seq, "unreal", types.SimpleNamespace(Paths=paths))
    return pathlib.Path(os.path.normpath(seq.resolve_output_path(output_dir, str(config))))


@pytest.mark.parametrize("output_dir", [None, "", "out/Render", "./out/Render", "../elsewhere/Render",
                                        "/Game/Renders/R", "/Game/../Saved/RealisticSensors/s0/Render", "ABS"])
def test_render_output_dir_is_where_the_editor_writes(tmp_path, monkeypatch, output_dir):
    """The frames are counted where the editor writes them, for every form of output_dir: a relative one is
    under the CONFIG's folder (it was taken as under the project), an unset one is the editor's default,
    <project>/Saved/RealisticSensors/Render (it was None: nothing counted)."""
    import os
    proj = tmp_path / "proj"
    cfg_dir = tmp_path / "configs" / "series"      # not beside proj: "../x" from either is another folder
    cfg_dir.mkdir(parents=True)
    if output_dir == "ABS":
        output_dir = str(tmp_path / "abs" / "Render")
    ss = {} if output_dir is None else {"output_dir": output_dir}
    cfg = cfg_dir / "c.json"
    cfg.write_text(json.dumps({"sequence_settings": ss}))
    ours = rw.render_output_dir(cfg, proj)
    assert ours is not None
    assert pathlib.Path(os.path.normpath(ours)) == _editor_output_path(monkeypatch, proj, output_dir, cfg)
    if output_dir == "out/Render":
        assert ours == cfg_dir / "out" / "Render"


def test_count_rendered_frames_since_skips_an_earlier_runs_frames(tmp_path):
    import os
    d = tmp_path / "Render"
    d.mkdir()
    for i in range(121):                          # an earlier, longer render
        f = d / f"shot.{i:04d}.png"
        f.write_text("x")
        os.utime(f, (1000.0, 1000.0))
    for i in range(120):                          # this run overwrites 120 of them
        f = d / f"shot.{i:04d}.png"
        os.utime(f, (5000.0, 5000.0))
    assert rw.count_rendered_frames(d) == 121
    assert rw.count_rendered_frames(d, since=5000.0) == 120
    assert rw.count_rendered_frames(d, since=9000.0) == 0
    assert rw.count_rendered_frames(d, since=5000.5) == 0     # no slack: half a second early is not this run


def test_launch_stamp_is_the_cutoff_from_the_frames_own_clock(tmp_path, monkeypatch):
    """The cutoff is the stamp file's mtime, not time.time() (testbed 2.1b C2): a frame
    written after the stamp counts, one older than it does not, however close."""
    import os
    log_dir = tmp_path / "Saved" / "RealisticSensors"
    log_dir.mkdir(parents=True)
    render = log_dir / "series0" / "Render"             # not yet created at launch
    monkeypatch.setattr(rw, "_on_windows_drive_from_wsl", lambda folder: False)   # the native-Linux path
    since = rw.write_launch_stamp(log_dir, render)
    assert (log_dir / "launch.stamp").stat().st_mtime == since
    render.mkdir(parents=True)
    old = render / "shot.0000.png"
    old.write_text("x")
    os.utime(old, (since - 1.0, since - 1.0))           # an earlier run's frame, 1 s before launch
    new = render / "shot.0001.png"
    new.write_text("x")
    os.utime(new, (since, since))                       # written in the stamp's own tick
    assert rw.count_rendered_frames(render, since=since) == 1


def test_launch_stamp_refuses_log_and_frames_on_different_sides(tmp_path, monkeypatch):
    """A log folder on a Windows drive and frames in a WSL-native folder (or the reverse) would
    stamp from one clock and frame from another: refused before launch, naming both, no stamp."""
    log_dir = tmp_path / "logs"
    log_dir.mkdir()
    frames = tmp_path / "out" / "series0" / "Render"    # nearest existing folder: tmp_path
    monkeypatch.setattr(rw, "_on_windows_drive_from_wsl", lambda folder: folder == log_dir)
    with pytest.raises(RuntimeError) as e:
        rw.write_launch_stamp(log_dir, frames)
    assert str(log_dir) in str(e.value) and str(frames) in str(e.value)
    assert "same side" in str(e.value)
    assert not (log_dir / "launch.stamp").exists()


def test_launch_stamp_on_a_windows_drive_is_made_by_cmd_exe(tmp_path, monkeypatch):
    """From WSL onto a Windows drive, a Windows process creates the stamp, so its time is the
    Windows clock the engine's frames carry; Python never writes it (testbed 2.1b C2)."""
    import os
    log_dir = tmp_path / "Saved"
    log_dir.mkdir()
    (log_dir / "launch.stamp").write_text("an earlier run's stamp")
    calls = []

    def fake_run(cmd, cwd=None, **kw):                  # stands in for cmd.exe: creates the file, Windows-stamped
        calls.append((cmd, cwd, kw))
        f = pathlib.Path(cwd) / "launch.stamp"
        assert not f.exists(), "the old stamp must be gone, so the new one is created, not truncated"
        f.write_text("")
        os.utime(f, (7000.0, 7000.0))
        return None

    monkeypatch.setattr(rw, "_on_windows_drive_from_wsl", lambda folder: True)
    monkeypatch.setattr(rw.subprocess, "run", fake_run)
    assert rw.write_launch_stamp(log_dir, None) == 7000.0
    assert calls == [(["cmd.exe", "/d", "/c", "type nul > launch.stamp"], log_dir,
                      {"capture_output": True, "check": True})]


def test_launch_stamp_never_falls_back_to_a_wsl_write(tmp_path, monkeypatch):
    """A cmd.exe failure is raised: a Python-written stamp would carry WSL's clock again."""
    import subprocess

    def boom(cmd, **kw):
        raise subprocess.CalledProcessError(1, cmd)

    monkeypatch.setattr(rw, "_on_windows_drive_from_wsl", lambda folder: True)
    monkeypatch.setattr(rw.subprocess, "run", boom)
    with pytest.raises(subprocess.CalledProcessError):
        rw.write_launch_stamp(tmp_path, None)
    assert not (tmp_path / "launch.stamp").exists()


@pytest.mark.parametrize("is_linux, wsl, tools, folder, wslpath_out, want", [
    (True,  True,  True,  "/mnt/d/x", "D:\\x\n", True),                         # WSL, a Windows drive
    (True,  True,  True,  "/tmp/x", "\\\\wsl.localhost\\Ubuntu\\tmp\\x\n", False),  # WSL, a WSL-native folder
    (True,  True,  False, "/tmp/x", None, False),                               # WSL, no interop, WSL-native
    (True,  True,  False, "/mnt/d/x", None, RuntimeError),                      # WSL, no interop, a drive: refuse
    (True,  False, False, "/mnt/d/x", None, False),                             # native Linux
    (False, False, True,  "/mnt/d/x", None, False),                             # native Windows
])
def test_on_windows_drive_from_wsl(monkeypatch, is_linux, wsl, tools, folder, wslpath_out, want):
    import types
    monkeypatch.setattr(rw, "IS_LINUX", is_linux)
    monkeypatch.setattr(rw, "_under_wsl", lambda: wsl)
    monkeypatch.setattr(rw.shutil, "which", lambda name: f"/usr/bin/{name}" if tools else None)
    monkeypatch.setattr(rw.subprocess, "run",
                        lambda cmd, **kw: types.SimpleNamespace(returncode=0, stdout=wslpath_out))
    if want is RuntimeError:
        with pytest.raises(RuntimeError, match="cmd.exe"):
            rw._on_windows_drive_from_wsl(pathlib.Path(folder))
    else:
        assert rw._on_windows_drive_from_wsl(pathlib.Path(folder)) is want


def test_main_counts_frames_from_the_stamps_mtime(tmp_path, monkeypatch):
    """At the call site: main() hands count_rendered_frames the STAMP's mtime as `since`, never
    the wall clock. The stamp says 5000; this run's frames are at 6000 and an older run's at
    1000; the wall clock (~now) is past all of them, so a revert to started_wall counts 0."""
    import os
    import sys
    proj = tmp_path / "proj"
    (proj / "Saved" / "RealisticSensors").mkdir(parents=True)
    render = proj / "Saved" / "RealisticSensors" / "s0" / "Render"
    render.mkdir(parents=True)
    old = render / "shot.0009.png"
    old.write_text("x")
    os.utime(old, (1000.0, 1000.0))
    cfg = tmp_path / "s0.json"
    cfg.write_text(json.dumps({"workflow": {"ue_path": str(tmp_path / "UE")},
                               "sequence_settings": {"output_dir": "/Game/../Saved/RealisticSensors/s0/Render"}}))

    def fake_launch(cmd, logfile, **kw):
        for i in range(2):
            f = render / f"shot.{i:04d}.png"
            f.write_text("x")
            os.utime(f, (6000.0, 6000.0))
        return 0

    seen = {}

    def fake_finish(result_file, editor_rc, frames_rendered, **kw):
        seen["frames"] = frames_rendered
        return 0, "ok"

    monkeypatch.setattr(sys, "argv", ["run_workflow.py", str(cfg), "--progress", "off"])
    monkeypatch.setattr(rw, "find_project", lambda: (proj, proj / "P.uproject"))
    monkeypatch.setattr(rw, "discover_paths", lambda ue, pd, pf: {"project_dir": pd, "project_file": pf})
    monkeypatch.setattr(rw, "validate_config", lambda *a: None)
    monkeypatch.setattr(rw, "build_command", lambda *a, **k: ["editor"])
    monkeypatch.setattr(rw, "write_launch_stamp", lambda log_dir, render_dir: 5000.0)
    monkeypatch.setattr(rw, "launch", fake_launch)
    monkeypatch.setattr(rw, "finish_run", fake_finish)
    rw.main()
    assert seen["frames"] == 2


def test_main_checks_the_config_before_counting_its_frames(tmp_path, monkeypatch, capfd):
    """A bad config ends the run with the validator's FAIL lines, before expected_frames reads it:
    a "time": null dilation key used to end it in a traceback from expected_frames."""
    import sys
    proj = tmp_path / "proj"
    proj.mkdir()
    cfg = tmp_path / "bad.json"
    cfg.write_text(json.dumps({"workflow": {"ue_path": str(tmp_path / "UE")},
                               "sequence_settings": {"level_path": "/Game/M", "sequence_path": "/Game/S"},
                               "time_dilation": [{"time": None, "value": 2.0}]}))
    calls = []
    real_validate, real_expected = rw.validate_config, rw.expected_frames

    def validate(script, config):
        calls.append("validate_config")
        real_validate(script, config)

    def expected(config):
        calls.append("expected_frames")
        return real_expected(config)

    monkeypatch.setattr(sys, "argv", ["run_workflow.py", str(cfg), "--progress", "off"])
    monkeypatch.setattr(rw, "find_project", lambda: (proj, proj / "P.uproject"))
    monkeypatch.setattr(rw, "discover_paths", lambda ue, pd, pf: {
        "project_dir": pd, "project_file": pf})
    monkeypatch.setattr(rw, "validate_config", validate)
    monkeypatch.setattr(rw, "expected_frames", expected)
    monkeypatch.setattr(rw, "launch", lambda *a, **k: pytest.fail("launched on a bad config"))
    with pytest.raises(SystemExit, match="Aborting"):
        rw.main()
    assert calls == ["validate_config"]
    assert "FAIL: Config validation errors in bad.json" in capfd.readouterr().out   # the validator runs as a subprocess


def test_main_checks_the_config_before_reading_its_settings(tmp_path, monkeypatch, capfd):
    """A config that is not UTF-8 (a UTF-16 save from Notepad) ends the run with the validator's FAIL
    line, before load_workflow_settings reads it: it used to end in a UnicodeDecodeError traceback."""
    import sys
    cfg = tmp_path / "utf16.json"
    cfg.write_bytes(json.dumps({"sequence_settings": {"level_path": "/Game/M", "sequence_path": "/Game/S"}})
                    .encode("utf-16"))
    monkeypatch.setattr(sys, "argv", ["run_workflow.py", str(cfg), "--progress", "off"])
    monkeypatch.setattr(rw, "find_project", lambda: pytest.fail("got past the config check"))
    with pytest.raises(SystemExit, match="Aborting"):
        rw.main()
    assert "FAIL" in capfd.readouterr().out   # the validator runs as a subprocess


def _pretend_engine(root, version):
    major, minor = version.split(".")
    (root / "Engine" / "Build").mkdir(parents=True)
    (root / "Engine" / "Build" / "Build.version").write_text(
        json.dumps({"MajorVersion": int(major), "MinorVersion": int(minor)}))
    return root


@pytest.fixture
def engine_main_takes(tmp_path, monkeypatch):
    """Run main on "Windows" in a project whose config names no engine; return the engine folder it takes.

    registry maps a value's name (a Builds entry's, or the version for the launcher's key) to a folder;
    program_files is the folder of the environment's ProgramW6432.
    """
    import sys

    class Stop(Exception):
        pass

    proj = tmp_path / "proj"
    proj.mkdir()
    cfg = tmp_path / "c.json"
    cfg.write_text(json.dumps({"sequence_settings": {"level_path": "/Game/M", "sequence_path": "/Game/S"}}))
    seen = {}

    def discover(ue, pd, pf):
        seen["ue"] = ue
        raise Stop

    monkeypatch.setattr(sys, "argv", ["run_workflow.py", str(cfg), "--progress", "off"])
    monkeypatch.setattr(rw, "IS_WINDOWS", True)
    monkeypatch.setattr(rw, "validate_config", lambda *a: None)
    monkeypatch.setattr(rw, "find_project", lambda: (proj, proj / "P.uproject"))
    monkeypatch.setattr(rw, "discover_paths", discover)

    def run(association="5.9", ue_root=None, registry=None, program_files=None, program_data=None,
            uproject_bytes=None):
        (proj / "P.uproject").write_bytes(uproject_bytes or json.dumps({"EngineAssociation": association}).encode())
        for name, value in (("UE_ROOT", ue_root), ("ProgramW6432", program_files), ("ProgramData", program_data)):
            if value is None:
                monkeypatch.delenv(name, raising=False)
            else:
                monkeypatch.setenv(name, str(value))
        monkeypatch.delenv("ProgramFiles", raising=False)

        def registry_value(hive, key, name):
            folder = (registry or {}).get(key.rsplit("\\", 1)[-1] if name == "InstalledDirectory" else name)
            return str(folder) if folder else None

        monkeypatch.setattr(rw, "_registry_value", registry_value)
        with pytest.raises(Stop):
            rw.main()
        return seen["ue"]
    return run


def test_main_takes_the_engine_ue_root_names_when_it_is_the_projects(tmp_path, engine_main_takes, capsys):
    """UE_ROOT is the one name for the engine's folder; it comes before the registry's, and says nothing."""
    root = _pretend_engine(tmp_path / "root", "5.9")
    assert engine_main_takes(ue_root=root, registry={"5.9": _pretend_engine(tmp_path / "other", "5.9")}) == root
    assert "UE_ROOT" not in capsys.readouterr().out


def test_a_ue_root_of_another_version_is_passed_over_with_a_line(tmp_path, engine_main_takes, capsys):
    """Other tools set UE_ROOT to their own engine: a 5.7 one was launched against a 5.8 project on 2026-10-31."""
    root, good = _pretend_engine(tmp_path / "root", "5.7"), _pretend_engine(tmp_path / "good", "5.9")
    assert engine_main_takes(ue_root=root, registry={"5.9": good}) == good
    lines = [x for x in capsys.readouterr().out.splitlines() if "UE_ROOT" in x]
    assert len(lines) == 1 and f"{root} (Unreal 5.7) is passed over" in lines[0] and str(good) in lines[0]


def test_every_place_is_looked_at_and_only_the_projects_version_is_taken(tmp_path, engine_main_takes):
    """The registry's folder holds another version (an engine moved or replaced), so the launcher's list is
    asked, then the launcher's default folder, made from the environment and the project's version."""
    wrong = _pretend_engine(tmp_path / "wrong", "5.8")
    listed = _pretend_engine(tmp_path / "listed", "5.9")
    default = _pretend_engine(tmp_path / "Programs" / "Epic Games" / "UE_5.9", "5.9")
    launcher = tmp_path / "Data" / "Epic" / "UnrealEngineLauncher"
    launcher.mkdir(parents=True)
    (launcher / "LauncherInstalled.dat").write_text(json.dumps(
        {"InstallationList": [{"AppName": "UE_5.8", "InstallLocation": str(wrong)},
                              {"AppName": "UE_5.9", "InstallLocation": str(listed)}]}))
    places = {"registry": {"5.9": wrong}, "program_files": tmp_path / "Programs"}
    assert engine_main_takes(**places, program_data=tmp_path / "Data") == listed
    assert engine_main_takes(**places) == default


def test_main_ends_when_nothing_matches_and_names_all_it_looked_at(tmp_path, engine_main_takes):
    root, wrong = _pretend_engine(tmp_path / "root", "5.7"), _pretend_engine(tmp_path / "wrong", "5.8")
    with pytest.raises(SystemExit) as end:
        engine_main_takes(ue_root=root, registry={"5.9": wrong}, program_files=tmp_path / "Programs")
    said = str(end.value)
    assert "P.uproject is for Unreal 5.9" in said
    for looked_at in (f"UE_ROOT: {root} (Unreal 5.7)", f"{wrong} (Unreal 5.8)", "the launcher's list: none",
                      f"{tmp_path / 'Programs' / 'Epic Games' / 'UE_5.9'} (not an engine folder)"):
        assert looked_at in said


@pytest.mark.parametrize("name", ["{8A2B}", "MyStudioEngine", "5.9-Studio"])
def test_a_custom_build_is_the_registrys_entry_else_ue_root(tmp_path, engine_main_takes, capsys, name):
    """Only N.N is a version: no version is known for any other name, so none is compared."""
    root, custom = _pretend_engine(tmp_path / "root", "5.7"), _pretend_engine(tmp_path / "custom", "5.8")
    assert engine_main_takes(name, ue_root=root, registry={name: custom}) == custom
    assert "is passed over" in capsys.readouterr().out
    assert engine_main_takes(name, ue_root=root) == root
    assert "its version could not be checked" in capsys.readouterr().out
    with pytest.raises(SystemExit, match="UE_ROOT: none"):
        engine_main_takes(name)


@pytest.mark.parametrize("encoding", ["utf-8-sig", "utf-16", "utf-16-le"])
def test_the_uproject_is_read_in_the_encodings_the_editor_writes(tmp_path, engine_main_takes, encoding):
    text = json.dumps({"EngineAssociation": "5.9", "Description": "caf\u00e9"}, ensure_ascii=False)
    good = _pretend_engine(tmp_path / "good", "5.9")
    assert engine_main_takes(uproject_bytes=text.encode(encoding), ue_root=_pretend_engine(tmp_path / "root", "5.7"),
                             registry={"5.9": good}) == good


@pytest.mark.parametrize("content", [b'{"EngineAssociation": "5.9"', b"\xff\xff\xff", b"[]"])
def test_a_uproject_that_cannot_be_read_ends_the_run(tmp_path, engine_main_takes, content):
    """Never "no version": UE_ROOT would then be taken unchecked."""
    with pytest.raises(SystemExit, match="cannot read .*P.uproject"):
        engine_main_takes(uproject_bytes=content, ue_root=_pretend_engine(tmp_path / "root", "5.7"))
