"""Piecewise world<->sequence time mapping for render_api.

Authoring semantics (from 942caf0, preserved):
  - `length_seconds` in the render config is total GAME/WORLD time.
  - ALL `time` fields in the JSON are world time, including the
    time_dilation track's own keys.

Render model — SLOMO-NATIVE (corrected 2026-06-12): UE 5.7's legacy
AutomatedLevelSequenceCapture DOES respect the slomo track — playback slows
through low-dilation spans and the world ticks dilated (slomo feeds global
time dilation; that is why the WorldSettings 20x clamp bites). So the
timeline is built 1:1 with world time, the slomo keys go at their world
times (world_keys()), and the rendered video lasts about video_duration() =
integral of 1/v over world time. The renderer steps rather than integrates: each
output frame advances world time by v/fps, v taken where the frame starts, up to
the playback end (length_seconds rounded to a whole frame, playback_end_frame());
expected_frames() counts those steps, measured on disk 2026-11-04. The 942caf0 assumption that capture walks
the sequence at a fixed rate regardless of slomo is FALSE for this path
(verified by frame count: a 1108-frame render matching the harmonic
integral to the frame). MRQ is slomo-native too (parity-verified
2026-07-06, tests/manual/compare_dilation_parity.py; legacy path since
removed). The pre-compression model (sequence_duration(),
world_to_sequence(), placed_keys()) is retained for any future render path
that ignores slomo — do NOT combine both models: that double-applies
dilation.

Interp rules: a key's interp governs the segment LEAVING it (UE-native).
'constant' holds the value; 'linear' ramps to the next key's value; 'cubic'
is rejected — the engine's auto-tangent curve cannot be reproduced offline
without risking silent world-time drift.

This module is deliberately engine-free (no `unreal` import) so the math is
unit-testable outside the editor: tests/test_dilation_map.py.
"""
import bisect
import math

_EPS = 1e-9
_VALID_INTERPS = ('constant', 'linear')

# The editor's defaults for a config without sequence_settings.length_seconds / fps: sequence.py
# builds the sequence with them and run_workflow.py counts its frames with them. validate_json.py
# keeps its own literals (it loads this module only to check a time_dilation).
DEFAULT_LENGTH_SECONDS = 10.0
DEFAULT_FPS = 30


def playback_end_frame(fps: float, length_seconds: float) -> int:
    """Return the sequence's playback end in display frames: length_seconds rounded to a whole frame.

    The ONE rule for where a render stops. sequence.py sets the playback end with it, and
    DilationMap.expected_frames counts frames up to it, so the two cannot disagree.

    Parameters
    ----------
    fps : float
        Output frame rate (the sequence's display rate).
    length_seconds : float
        Total world time from the config.

    Returns
    -------
    int
        The end frame (exclusive).
    """
    return int(round(fps * length_seconds))


def _number(x, what):
    """Return a key's time or value as a float; ValueError for anything but an int or a float (a bool too)."""
    if isinstance(x, bool) or not isinstance(x, (int, float)):
        raise ValueError(f"time_dilation {what} must be a number, got {x!r}")
    return float(x)


def _normalize_key(key):
    """Accept a dict or an object with .time/.value/.interp attributes."""
    if hasattr(key, 'get'):
        t = key.get('time', 0.0)
        v = key.get('value', 1.0)
        interp = key.get('interp') or 'constant'
    else:
        t = getattr(key, 'time', 0.0)
        v = getattr(key, 'value', 1.0)
        interp = getattr(key, 'interp', None) or 'constant'
    return _number(t, 'time'), _number(v, 'value'), str(interp).lower()


class DilationMap:
    """A piecewise world<->sequence time map, built from a config's time_dilation keys.

    Build it with DilationMap.from_config(keys, length_seconds), which validates the keys; the
    constructor takes the segments from_config computed and checks nothing. No method changes
    the map, and each list a method returns is a copy. Its public attributes:
    `length_seconds` (total world time, the domain end of world_to_sequence), `notes` (info-level
    messages for the caller to log) and `warnings` (warning-level messages for the caller to log).

    Parameters
    ----------
    segments : list
        One dict per segment, keys w0, s0, dw, ds, v0, v1 (world start, sequence start, world and
        sequence spans, dilation at its two ends).
    length_seconds : float
        Total world time.
    keys : list
        The keys as (sequence_time, value, interp), the pre-compression model's placement.
    world_keys : list
        The validated keys as (world_time, value, interp).
    notes : list
        Info-level messages.
    warnings : list
        Warning-level messages.
    """

    def __init__(self, segments: list, length_seconds: float, keys: list, world_keys: list, notes: list,
                 warnings: list):
        self._segments = segments      # dicts: w0, s0, dw, ds, v0, v1
        self._keys = keys              # [(sequence_time, value, interp)]
        self._world_keys = world_keys  # [(world_time, value, interp)]
        self._world_key_times = [k[0] for k in world_keys]
        self.length_seconds = length_seconds
        self.notes = notes
        self.warnings = warnings

    @classmethod
    def from_config(cls, time_dilation_list: list | None, length_seconds: float):
        """Validate a config's time_dilation keys and build the map.

        A key is a dict or an object with time / value / interp; a missing time is 0.0, a missing
        value 1.0, a missing interp 'constant'. No keys at all is one constant 1.0 key. With no
        key at t=0 a constant 1.0 key is injected there (a `notes` line); a 'linear' last key has
        no destination and is demoted to constant (a `warnings` line). A key exactly at
        length_seconds only ends the ramp before it.

        Parameters
        ----------
        time_dilation_list : list | None
            The config's `time_dilation` keys (world times), or None for none.
        length_seconds : float
            Total world time.

        Returns
        -------
        DilationMap
            The map.

        Raises
        ------
        ValueError
            If length_seconds is not > 0, a time or value is not a number (null, a string or a
            bool), a value is not > 0, an interp is 'cubic' (its curve cannot be reproduced
            offline) or not 'constant' / 'linear', a key lies outside [0, length_seconds], or two
            keys share a time.
        """
        length_seconds = float(length_seconds)
        if length_seconds <= 0:
            raise ValueError(f"length_seconds must be > 0, got {length_seconds}")

        notes, warnings = [], []
        raw = [_normalize_key(k) for k in (time_dilation_list or [])]
        if not raw:
            raw = [(0.0, 1.0, 'constant')]

        for t, v, interp in raw:
            if v <= 0:
                raise ValueError(
                    f"time_dilation value must be > 0, got {v} at time={t}")
            if interp == 'cubic':
                raise ValueError(
                    "time_dilation interp 'cubic' is not supported: the engine's "
                    "auto-tangent curve cannot be reproduced offline without "
                    "risking silent world-time drift. Use 'linear' or 'constant'.")
            if interp not in _VALID_INTERPS:
                raise ValueError(
                    f"Unknown time_dilation interp {interp!r} at time={t} "
                    f"(use 'constant' or 'linear')")
            if t < 0 or t > length_seconds + _EPS:
                raise ValueError(
                    f"time_dilation key at t={t} outside [0, "
                    f"length_seconds={length_seconds}]")

        raw.sort(key=lambda k: k[0])
        for (a, _, _), (b, _, _) in zip(raw, raw[1:]):
            if b - a < _EPS:
                raise ValueError(f"Duplicate time_dilation key times at t={a}")

        if raw[0][0] > 0:
            raw.insert(0, (0.0, 1.0, 'constant'))
            notes.append(
                "time_dilation: no key at t=0; injected value=1.0 (constant)")

        # The last key's outgoing segment runs to length_seconds: 'linear'
        # there has no destination key -> hold constant instead.
        t_last, v_last, interp_last = raw[-1]
        if interp_last == 'linear':
            warnings.append(
                f"time_dilation: 'linear' on the last key (t={t_last}) has no "
                f"destination key; treating as constant")
            raw[-1] = (t_last, v_last, 'constant')

        # A key exactly AT length_seconds is a pure ramp destination: it
        # terminates the previous segment but starts none of its own (the only
        # way to author "ramp until the end of the sequence").
        at_end = abs(raw[-1][0] - length_seconds) < _EPS
        seg_keys = raw[:-1] if at_end else raw

        segments, keys, s = [], [], 0.0
        for i, (w0, v0, interp) in enumerate(seg_keys):
            keys.append((s, v0, interp))
            w1 = raw[i + 1][0] if i + 1 < len(raw) else length_seconds
            v1 = raw[i + 1][1] if (interp == 'linear' and i + 1 < len(raw)) else v0
            dw = w1 - w0
            ds = dw / ((v0 + v1) / 2.0)
            segments.append(
                {'w0': w0, 's0': s, 'dw': dw, 'ds': ds, 'v0': v0, 'v1': v1})
            s += ds
        if at_end:
            keys.append((s, raw[-1][1], raw[-1][2]))

        return cls(segments, length_seconds, keys, list(raw), notes, warnings)

    def sequence_duration(self):
        """Total sequence seconds for length_seconds of world time, under the PRE-COMPRESSION model.

        No shipped render path uses that model (the module docstring): under the slomo-native
        one the sequence is playback_end_frame(fps, length_seconds) / fps long, and the video
        lasts expected_frames(fps) / fps.

        Returns
        -------
        float
            The sum of the segments' sequence spans.
        """
        last = self._segments[-1]
        return last['s0'] + last['ds']

    def world_to_sequence(self, t_world: float):
        """Map a world/game time to sequence seconds under the PRE-COMPRESSION model.

        Parameters
        ----------
        t_world : float
            World time in [0, length_seconds]; up to 1e-9 outside is clamped in.

        Returns
        -------
        float
            The sequence time.

        Raises
        ------
        ValueError
            If t_world is further outside [0, length_seconds].
        """
        t = float(t_world)
        if t < -_EPS or t > self.length_seconds + _EPS:
            raise ValueError(
                f"world time {t} outside [0, {self.length_seconds}]")
        t = min(max(t, 0.0), self.length_seconds)

        seg = self._segments[-1]
        for s in self._segments:
            if t <= s['w0'] + s['dw'] + _EPS:
                seg = s
                break

        x = max(t - seg['w0'], 0.0)
        dv = seg['v1'] - seg['v0']
        if abs(dv) < _EPS:
            sigma = x / seg['v0']
        else:
            # solve (dv/2dS)*sigma^2 + v0*sigma = x; the discriminant stays in
            # [min(v0,v1)^2, max(v0,v1)^2] > 0 because all values are > 0.
            a = dv / seg['ds']
            sigma = (-seg['v0']
                     + math.sqrt(seg['v0'] ** 2 + 2.0 * a * x)) / a
        return seg['s0'] + sigma

    def placed_keys(self):
        """Return the dilation keys placed by the PRE-COMPRESSION model.

        Only valid for a render path whose capture ignores the slomo track. None did: the legacy
        capture was verified slomo-native 2026-06-12 (since removed), MRQ 2026-07-06 - use
        world_keys() for the render.

        Returns
        -------
        list
            (sequence_time, value, interp) per key.
        """
        return list(self._keys)

    def world_keys(self):
        """Return the validated dilation keys for the slomo-native model.

        The timeline is built 1:1 with world time and the slomo track does both playback
        compression and world-time scaling. Includes the injected t=0 key and any ramp-destination
        key at length_seconds; a last-key 'linear' is already demoted to constant.

        Returns
        -------
        list
            (world_time, value, interp) per key, sorted by time.
        """
        return list(self._world_keys)

    def video_duration(self):
        """Return the smooth video length, the integral of 1/v over length_seconds of world time.

        An approximation of the rendered length: the renderer steps (expected_frames), so the
        video lasts expected_frames(fps) / fps, a frame or two off this on a ramp.

        The integral of 1/v over world time: a constant segment contributes dw/v, a linear ramp
        dw * ln(v1/v0) / (v1 - v0).

        Returns
        -------
        float
            Video seconds.
        """
        total = 0.0
        for s in self._segments:
            dv = s['v1'] - s['v0']
            if abs(dv) < _EPS:
                total += s['dw'] / s['v0']
            else:
                total += s['dw'] * math.log(s['v1'] / s['v0']) / dv
        return total

    def _key_index(self, world_t):
        """Return the index of the last key at or before world_t (0 before the first)."""
        return max(bisect.bisect_right(self._world_key_times, world_t) - 1, 0)

    def dilation_at(self, world_t: float):
        """Return the slomo track's value at a world time, as the engine evaluates it.

        A 'constant' key holds until the next key, a 'linear' key ramps to it, and past the last
        key its value holds.

        Parameters
        ----------
        world_t : float
            World seconds.

        Returns
        -------
        float
            The dilation.
        """
        keys = self._world_keys
        i = self._key_index(world_t)
        t0, v0, interp = keys[i]
        if interp == 'linear' and i + 1 < len(keys):
            t1, v1, _ = keys[i + 1]
            return v0 + (v1 - v0) * (world_t - t0) / (t1 - t0)
        return v0

    def expected_frames(self, fps: float):
        """Return the frame count the renderer actually writes.

        MRQ plays the sequence to its playback end, E = playback_end_frame(fps, length_seconds)
        display frames, writing one frame per step; each step advances the timeline by the
        dilation where that frame starts (dilation_at), in display frames. The count is the number
        of steps that start before E. Undilated it is E itself. NOTE: this is not ceil(integral of
        1/v): on a ramp the two differ by a frame or two, and the disk follows the steps. Measured
        live 2026-11-04 (PNGs counted on disk, Showcase map; each also re-rendered on this code): undilated 1.01 s @ 30 fps -> 30;
        constant 0.5 over 1.01 s @ 30 -> 60; constant 0.25 over 1.02 s @ 30 -> 124; 1.0, then 0.25
        from a key at 1.02 = length_seconds, @ 30 -> 31; linear 1.0 -> 0.2 over 2 s @ 30 -> 120;
        linear 1.0 -> 4.0 over 2 s @ 30 -> 29; linear 1.0 -> 0.1 over 3 s @ 12 -> 91; and the
        2026-07-06 ramp, 1.0, 0.25 linear to 1.0 over 2 s @ 12 -> 35. A constant stretch is
        crossed in one jump (its step count in closed form), so a tiny dilation over a long render
        neither takes millions of loop turns nor piles up float error; a ramp is stepped frame by
        frame. The epsilon (1e-6 frames) lets a step that lands on an end or a key exactly count as
        landing there, not a hair before it, so no phantom frame appears.

        Parameters
        ----------
        fps : float
            Output frame rate.

        Returns
        -------
        int
            Frames on disk for one render.
        """
        end = playback_end_frame(fps, self.length_seconds)
        keys, times = self._world_keys, self._world_key_times
        position, frames = 0.0, 0
        while position < end - 1e-6:
            i = self._key_index(position / fps)
            _, value, interp = keys[i]
            if interp == 'linear' and i + 1 < len(keys):
                frames += 1
                position += self.dilation_at(position / fps)
                continue
            # Constant until the next key or the end: every step that STARTS before it, at once.
            stop = min(end, times[i + 1] * fps) if i + 1 < len(keys) else end
            steps = max(math.ceil((stop - position - 1e-6) / value), 1)
            frames += steps
            position += steps * value
        return frames

    def describe(self):
        """Return a human-readable segment table for logs.

        Video spans use the slomo-native model, the one the render follows.

        Returns
        -------
        list of str
            One line per segment: its world span, its dilation, and its video span.
        """
        lines, video_t = [], 0.0
        for s in self._segments:
            dv = s['v1'] - s['v0']
            if abs(dv) < _EPS:
                shape = f"{s['v0']:g}"
                dvid = s['dw'] / s['v0']
            else:
                shape = f"{s['v0']:g}->{s['v1']:g} (linear)"
                dvid = s['dw'] * math.log(s['v1'] / s['v0']) / dv
            lines.append(
                f"  world [{s['w0']:g}, {s['w0'] + s['dw']:g}]s @ dilation "
                f"{shape} -> video [{video_t:.4g}, {video_t + dvid:.4g}]s")
            video_t += dvid
        return lines
