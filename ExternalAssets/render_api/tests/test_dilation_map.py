"""Unit tests for dilation_map.DilationMap — pure math, no engine.

Run from ExternalAssets/render_api/:  python3 -m pytest tests/ -v
"""
from types import SimpleNamespace

import pytest

from dilation_map import DilationMap, playback_end_frame


def seq_times(m):
    return [t for t, _, _ in m.placed_keys()]


# --- identity / constant (backward compatibility with 942caf0 behavior) ---

def test_empty_is_identity():
    m = DilationMap.from_config(None, 10.0)
    assert m.sequence_duration() == pytest.approx(10.0)
    assert m.world_to_sequence(4.0) == pytest.approx(4.0)
    assert m.placed_keys() == [(0.0, 1.0, 'constant')]


def test_single_constant_key_matches_old_behavior():
    m = DilationMap.from_config([{'time': 0.0, 'value': 2.0}], 10.0)
    assert m.sequence_duration() == pytest.approx(5.0)
    assert m.world_to_sequence(10.0) == pytest.approx(5.0)
    assert m.world_to_sequence(4.0) == pytest.approx(2.0)


# --- piecewise steps ---

def test_multi_step_durations_and_placement():
    keys = [{'time': 0.0, 'value': 1.0}, {'time': 3.0, 'value': 0.25},
            {'time': 5.0, 'value': 1.0}, {'time': 8.0, 'value': 2.0}]
    m = DilationMap.from_config(keys, 10.0)
    # 3/1 + 2/0.25 + 3/1 + 2/2 = 3 + 8 + 3 + 1
    assert m.sequence_duration() == pytest.approx(15.0)
    assert seq_times(m) == pytest.approx([0.0, 3.0, 11.0, 14.0])
    assert m.world_to_sequence(4.0) == pytest.approx(7.0)
    assert m.world_to_sequence(8.0) == pytest.approx(14.0)
    assert m.world_to_sequence(10.0) == pytest.approx(15.0)


# --- linear ramps ---

def test_linear_ramp_uses_average_dilation():
    keys = [{'time': 0.0, 'value': 1.0, 'interp': 'linear'},
            {'time': 4.0, 'value': 3.0}]
    m = DilationMap.from_config(keys, 10.0)
    # ramp 1->3 over 4 world-sec: mean 2 -> 2 seq-sec; then 6 world-sec @3 -> 2
    assert m.sequence_duration() == pytest.approx(4.0)
    (t0, v0, i0), (t1, v1, i1) = m.placed_keys()
    assert (t0, v0, i0) == (0.0, 1.0, 'linear')
    assert t1 == pytest.approx(2.0)
    assert (v1, i1) == (3.0, 'constant')


def test_linear_ramp_quadratic_inverse():
    keys = [{'time': 0.0, 'value': 1.0, 'interp': 'linear'},
            {'time': 4.0, 'value': 3.0}]
    m = DilationMap.from_config(keys, 10.0)
    # on the ramp w(sigma) = sigma + sigma^2/2; w(1.0) = 1.5
    assert m.world_to_sequence(1.5) == pytest.approx(1.0)


def test_decreasing_ramp_inverse():
    keys = [{'time': 0.0, 'value': 3.0, 'interp': 'linear'},
            {'time': 4.0, 'value': 1.0}]
    m = DilationMap.from_config(keys, 4.0)
    assert m.sequence_duration() == pytest.approx(2.0)
    assert m.world_to_sequence(4.0) == pytest.approx(2.0)
    # w(sigma) = 3*sigma - sigma^2/2; w(1.0) = 2.5
    assert m.world_to_sequence(2.5) == pytest.approx(1.0)


def test_monotonic_across_boundaries():
    keys = [{'time': 0.0, 'value': 2.0, 'interp': 'linear'},
            {'time': 2.0, 'value': 0.5},
            {'time': 6.0, 'value': 1.5}]
    m = DilationMap.from_config(keys, 8.0)
    samples = [i * 8.0 / 200 for i in range(201)]
    out = [m.world_to_sequence(t) for t in samples]
    assert all(b > a for a, b in zip(out, out[1:]))
    assert out[0] == pytest.approx(0.0)
    assert out[-1] == pytest.approx(m.sequence_duration())


# --- injection / hold rules ---

def test_missing_time_zero_injects_identity():
    m = DilationMap.from_config([{'time': 2.0, 'value': 0.5}], 4.0)
    assert m.placed_keys()[0] == (0.0, 1.0, 'constant')
    assert m.sequence_duration() == pytest.approx(2.0 + 4.0)
    assert any('injected' in n for n in m.notes)


def test_linear_on_last_key_warns_and_holds():
    m = DilationMap.from_config([{'time': 0.0, 'value': 2.0, 'interp': 'linear'}], 10.0)
    assert m.sequence_duration() == pytest.approx(5.0)
    assert m.placed_keys() == [(0.0, 2.0, 'constant')]
    assert any('linear' in w for w in m.warnings)


def test_unsorted_input_is_sorted():
    keys = [{'time': 5.0, 'value': 2.0}, {'time': 0.0, 'value': 1.0}]
    m = DilationMap.from_config(keys, 10.0)
    assert seq_times(m) == pytest.approx([0.0, 5.0])
    assert m.sequence_duration() == pytest.approx(7.5)


# --- validation ---

def test_value_must_be_positive():
    with pytest.raises(ValueError, match='> 0'):
        DilationMap.from_config([{'time': 0.0, 'value': 0.0}], 10.0)


def test_cubic_rejected_with_guidance():
    with pytest.raises(ValueError, match='cubic'):
        DilationMap.from_config(
            [{'time': 0.0, 'value': 1.0, 'interp': 'cubic'}], 10.0)


def test_unknown_interp_rejected():
    with pytest.raises(ValueError, match='interp'):
        DilationMap.from_config(
            [{'time': 0.0, 'value': 1.0, 'interp': 'bezier'}], 10.0)


def test_duplicate_times_rejected():
    with pytest.raises(ValueError, match='[Dd]uplicate'):
        DilationMap.from_config(
            [{'time': 1.0, 'value': 1.0}, {'time': 1.0, 'value': 2.0}], 10.0)


@pytest.mark.parametrize('key', [
    {'time': None, 'value': 2.0},     # JSON null: float() raised TypeError
    {'time': '1.5', 'value': 2.0},    # a string, even one float() reads
    {'time': True, 'value': 2.0},     # a bool is not a time (float(True) is 1.0)
    {'time': 0.0, 'value': None},
    {'time': 0.0, 'value': 'fast'},
    {'time': 0.0, 'value': True},
    SimpleNamespace(time=None, value=1.0, interp='constant'),
])
def test_a_time_or_value_that_is_not_a_number_is_a_value_error(key):
    with pytest.raises(ValueError, match='must be a number'):
        DilationMap.from_config([key], 10.0)


def test_editor_defaults_are_defined_once_here():
    # sequence.py and run_workflow.py read these; validate_json.py keeps its own literals.
    import dilation_map
    assert (dilation_map.DEFAULT_LENGTH_SECONDS, dilation_map.DEFAULT_FPS) == (10.0, 30)


def test_key_beyond_length_rejected():
    with pytest.raises(ValueError, match='length_seconds'):
        DilationMap.from_config([{'time': 11.0, 'value': 2.0}], 10.0)


def test_key_at_length_is_ramp_destination():
    # the only way to author "ramp until the end of the sequence"
    keys = [{'time': 0.0, 'value': 1.0, 'interp': 'linear'},
            {'time': 10.0, 'value': 2.0}]
    m = DilationMap.from_config(keys, 10.0)
    assert m.sequence_duration() == pytest.approx(10.0 / 1.5)
    last_t, last_v, last_i = m.placed_keys()[-1]
    assert last_t == pytest.approx(10.0 / 1.5)
    assert (last_v, last_i) == (2.0, 'constant')


def test_negative_time_rejected():
    with pytest.raises(ValueError, match='outside'):
        DilationMap.from_config([{'time': -1.0, 'value': 2.0}], 10.0)


def test_query_outside_domain_raises_but_endpoint_ok():
    m = DilationMap.from_config([{'time': 0.0, 'value': 2.0}], 10.0)
    assert m.world_to_sequence(0.0) == pytest.approx(0.0)
    assert m.world_to_sequence(10.0) == pytest.approx(5.0)
    with pytest.raises(ValueError):
        m.world_to_sequence(11.0)
    with pytest.raises(ValueError):
        m.world_to_sequence(-0.5)


def test_accepts_attribute_objects():
    key = SimpleNamespace(time=0.0, value=2.0, interp=None)
    m = DilationMap.from_config([key], 10.0)
    assert m.sequence_duration() == pytest.approx(5.0)


# --- slomo-native model (UE 5.7 legacy capture respects the slomo track:
# verified 2026-06-12, 1108-frame render matching the harmonic integral) ---

def test_world_keys_are_authored_world_times():
    keys = [{'time': 0.0, 'value': 1.0}, {'time': 3.0, 'value': 0.25}]
    m = DilationMap.from_config(keys, 10.0)
    assert m.world_keys() == [(0.0, 1.0, 'constant'), (3.0, 0.25, 'constant')]


def test_world_keys_include_injection_and_ramp_destination():
    keys = [{'time': 2.0, 'value': 0.5, 'interp': 'linear'},
            {'time': 4.0, 'value': 1.0}]
    m = DilationMap.from_config(keys, 4.0)
    assert m.world_keys() == [(0.0, 1.0, 'constant'), (2.0, 0.5, 'linear'),
                              (4.0, 1.0, 'constant')]


def test_video_duration_constant():
    m = DilationMap.from_config([{'time': 0.0, 'value': 2.0}], 10.0)
    assert m.video_duration() == pytest.approx(5.0)


def test_video_duration_piecewise_with_ramp():
    import math
    keys = [{'time': 0.0, 'value': 1.0}, {'time': 3.0, 'value': 0.25},
            {'time': 5.0, 'value': 1.0, 'interp': 'linear'},
            {'time': 8.0, 'value': 2.0}]
    m = DilationMap.from_config(keys, 10.0)
    # video time = integral of 1/v over world time; linear ramp contributes
    # dw * ln(v1/v0) / (v1 - v0)
    assert m.video_duration() == pytest.approx(3.0 + 8.0 + 3.0 * math.log(2.0) + 1.0)


def test_video_duration_ramp_to_end():
    import math
    keys = [{'time': 0.0, 'value': 1.0, 'interp': 'linear'},
            {'time': 10.0, 'value': 2.0}]
    m = DilationMap.from_config(keys, 10.0)
    assert m.video_duration() == pytest.approx(10.0 * math.log(2.0))


def test_describe_lists_each_segment():
    keys = [{'time': 0.0, 'value': 1.0}, {'time': 3.0, 'value': 0.25}]
    m = DilationMap.from_config(keys, 10.0)
    assert len(m.describe()) == 2


# --- expected_frames: one frame per step up to the playback end ---

def test_expected_frames_on_the_2026_07_06_ramp():
    # The DilationParity config as rendered live 2026-07-06: n = 34.18, and
    # BOTH renderers wrote 35 frames to disk while round(n) claimed 34.
    m = DilationMap.from_config(
        [{'time': 0.0, 'value': 1.0},
         {'time': 1.0, 'value': 0.25, 'interp': 'linear'},
         {'time': 2.0, 'value': 1.0}], 2.0)
    assert m.video_duration() * 12 == pytest.approx(34.1807, abs=1e-3)
    assert m.expected_frames(12) == 35


def test_expected_frames_aligned_is_exact():
    # Undilated 1.0s @ 12fps writes exactly 12 (live MrqTest runs).
    m = DilationMap.from_config(None, 1.0)
    assert m.expected_frames(12) == 12


def test_expected_frames_tolerates_float_error_at_boundary():
    # Steps that land on the end exactly must not gain a phantom frame from float error:
    # 0.1 * 10 is not exactly 1.0 in float, and 0.02 over a long render is millions of steps.
    assert DilationMap.from_config([{'time': 0.0, 'value': 0.1}], 1.0).expected_frames(1) == 10
    assert DilationMap.from_config([{'time': 0.0, 'value': 0.02}], 2315.31).expected_frames(30) == 3472950
    assert DilationMap.from_config([{'time': 0.0, 'value': 0.03}], 2315.31).expected_frames(30) == 2315300
    assert DilationMap.from_config([{'time': 0.0, 'value': 0.06}], 2315.31).expected_frames(30) == 1157650


def test_expected_frames_steps_across_a_key_inside_a_constant_stretch():
    # 1.0 for 0.5 s then 0.5, 1 s @ 10 fps: 5 steps of 1 frame reach the key, then 10 of 0.5.
    keys = [{'time': 0.0, 'value': 1.0}, {'time': 0.5, 'value': 0.5}]
    assert DilationMap.from_config(keys, 1.0).expected_frames(10) == 15
    # A key between steps: the step that starts before it keeps the old value. 1.0 to 0.55 s, then
    # 0.5: steps start at 0..5 (6 at 1.0, the last from 0.5 s reaching 0.6 s), then 8 of 0.5 to 1.0 s.
    keys = [{'time': 0.0, 'value': 1.0}, {'time': 0.55, 'value': 0.5}]
    assert DilationMap.from_config(keys, 1.0).expected_frames(10) == 14


def test_expected_frames_is_fast_at_the_engine_minimum_dilation():
    # 1e-4 (the WorldSettings default floor) over 2315.31 s @ 30 fps is ~7e8 steps: one jump.
    assert DilationMap.from_config([{'time': 0.0, 'value': 1e-4}], 2315.31).expected_frames(30) == 694590000


# --- expected_frames counts to the playback end (2026-11-04) ---

def test_expected_frames_counts_to_the_rounded_playback_end():
    # A consumer's undilated series, 95.21279824646639 s at 30 fps: n = 2856.38. The sequence
    # plays to frame round(n) = 2856 and MRQ wrote 2856 frames (.0000 to .2855); counting to the
    # unrounded length said 2857 and failed a render that had every frame.
    m = DilationMap.from_config(None, 95.21279824646639)
    assert playback_end_frame(30, 95.21279824646639) == 2856
    assert m.expected_frames(30) == 2856


@pytest.mark.parametrize("length, fps", [(1.01, 30), (1.49, 10), (1.51, 10), (0.99, 30), (95.21279824646639, 30)])
def test_undilated_expected_frames_is_the_playback_end(length, fps):
    # Undilated, the frames written ARE the played frames, whatever the fractional part.
    assert DilationMap.from_config(None, length).expected_frames(fps) == playback_end_frame(fps, length)


def test_dilated_expected_frames_counts_to_the_rounded_playback_end():
    # 1.01 s at a constant 0.5: the sequence plays to frame 30 (1.0 s world), which lasts 2.0 s of
    # video: 60 frames, as counted on disk 2026-11-04 (undilated, the same length wrote 30).
    # Counting to 1.01 s would say ceil(60.6) = 61.
    m = DilationMap.from_config([{'time': 0.0, 'value': 0.5}], 1.01)
    assert m.expected_frames(30) == 60


@pytest.mark.parametrize("keys, length, fps, on_disk", [
    (None, 1.01, 30, 30),
    ([{'time': 0.0, 'value': 0.5}], 1.01, 30, 60),
    ([{'time': 0.0, 'value': 0.25}], 1.02, 30, 124),
    ([{'time': 0.0, 'value': 1.0}, {'time': 1.02, 'value': 0.25}], 1.02, 30, 31),
    ([{'time': 0.0, 'value': 1.0, 'interp': 'linear'}, {'time': 2.0, 'value': 0.2}], 2.0, 30, 120),
    ([{'time': 0.0, 'value': 1.0, 'interp': 'linear'}, {'time': 2.0, 'value': 4.0}], 2.0, 30, 29),
    ([{'time': 0.0, 'value': 1.0, 'interp': 'linear'}, {'time': 3.0, 'value': 0.1}], 3.0, 12, 91),
])
def test_expected_frames_matches_frames_counted_on_disk(keys, length, fps, on_disk):
    # Each row rendered live 2026-11-04 (MRQ, Showcase map) and its PNGs counted on disk. The ramp
    # rows are where ceil(integral of 1/v) is off by one or two (121, 28, 93): the renderer steps.
    assert DilationMap.from_config(keys, length).expected_frames(fps) == on_disk


def test_dilation_at_follows_the_keys():
    m = DilationMap.from_config(
        [{'time': 0.0, 'value': 1.0},
         {'time': 1.0, 'value': 0.25, 'interp': 'linear'},
         {'time': 2.0, 'value': 1.0}], 2.0)
    assert m.dilation_at(0.5) == 1.0          # constant holds
    assert m.dilation_at(1.0) == 0.25         # a key takes effect at its time
    assert m.dilation_at(1.5) == pytest.approx(0.625)  # linear ramps
    assert m.dilation_at(2.5) == 1.0          # past the last key its value holds
