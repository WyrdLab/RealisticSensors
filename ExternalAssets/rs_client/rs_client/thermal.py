"""rs_client.thermal — thermal/weather domain operations, composed onto RsClient as `rs.thermal.*`.

These wrap typed RPCs (the environment state, the thermal clock, the
thermal solves, the level pin/release/inspect trio, the sun driver); they are
NOT part of the generic client (review 2026-07-02 §3 "Generalization").
"""
from __future__ import annotations

from collections.abc import Sequence
from typing import Any, Optional

from .core import RsApiError, RsError

__all__ = ["ThermalOps", "RsThermalSolveError", "env_balance_c", "SIGMA_SB", "TC2K"]

#: RsErr_ThermalRegistryEmpty — the server solved nothing because no dynamic thermal
#: components are registered (see Api/Handlers/ThermalHandlers.cpp / rs_api.schema.json).
_ERR_THERMAL_REGISTRY_EMPTY = -32007


class RsThermalSolveError(RsError):
    """A thermal solve failed: the server found nothing to solve, or the solve did not converge.

    The second only when ``allow_partial`` was not set. ``code``, ``message`` and ``data`` are
    kept as attributes, as passed.

    Parameters
    ----------
    message : str
        What failed.
    code : Optional[int]
        The server's error code when the server refused the solve (-32007, an empty registry;
        the :class:`~rs_client.core.RsApiError` is the ``__cause__``), None (the default) when
        the solve ran and did not converge.
    data : Optional[dict]
        The server error's ``data`` when there was one; default None.
    """

    def __init__(self, message: str, code: Optional[int] = None, data: Optional[dict] = None) -> None:
        super().__init__(f"[{code}] {message}" if code is not None else message)
        self.code = code
        self.message = message
        self.data = data


#: Stefan-Boltzmann constant [W/(m²·K⁴)] and the °C → K offset, as `env_balance_c` uses them.
SIGMA_SB = 5.670374419e-8
TC2K = 273.15


def env_balance_c(entry: dict) -> Optional[float]:
    """Compute the AIR + SKY half of the Tier-1 equilibrium for one component, in °C.

    From the component's own :meth:`ThermalOps.get_inputs` reading (one ``components[]``
    entry), the surface-condition flux (the evaporation a WET surface feels) deliberately
    left out:

        h_r   = 4·eps·sigma·T_m^3,  T_m = (T_self + T_air)/2   [K]
        T_env = (h_c·T_air + h_r·F_sky·T_sky + h_r·(1 − F_sky)·T_air) / (h_c + h_r)

    ``h_c`` is ``provenance.h_c_w_per_m2k`` — wind-augmented, as the solve used it.
    Subtracting the result from the engine's ``outputs.t_eq_c`` leaves the wetting term
    and nothing else; the difference between two readings is the move the air and the
    sky alone imply.

    Recomputed from the wire's INPUTS, never read from an engine output: a stage check
    built on it reproduces the engine's arithmetic independently (a fixture that is a
    copy of the code's own belief cannot fail).

    Parameters
    ----------
    entry : dict
        One ``components[]`` entry of a :meth:`ThermalOps.get_inputs` reply; reads its
        ``inputs`` (``air_c``, ``sky_c``, ``f_sky``, ``eps``, ``t_self_c``) and
        ``provenance.h_c_w_per_m2k``.

    Returns
    -------
    float or None
        ``T_env`` in °C; ``None`` when any number it reads is ``None`` — the server writes a
        value that is not finite (NaN or an infinity, a bad input this report exists to show)
        as JSON ``null``, and there is no balance to compute from one.
    """
    i, p = entry["inputs"], entry["provenance"]
    air, sky, f_sky, eps = i["air_c"], i["sky_c"], i["f_sky"], i["eps"]
    h_c = p["h_c_w_per_m2k"]
    if any(v is None for v in (air, sky, f_sky, eps, i["t_self_c"], h_c)):
        return None
    t_m = 0.5 * ((i["t_self_c"] + TC2K) + (air + TC2K))
    h_r = 4.0 * eps * SIGMA_SB * t_m ** 3
    return (h_c * air + h_r * f_sky * sky + h_r * (1.0 - f_sky) * air) / (h_c + h_r)


def _held_of(report: dict) -> int:
    """Read the ``held`` count of a solve or spin-up reply: values the server held at their last finite value.

    Parameters
    ----------
    report : dict
        A ``solve_thermal_steady_state`` / ``thermal_diurnal_spinup`` reply.

    Returns
    -------
    int
        ``report["held"]``; 0 when the reply has none (a server before schema 2026-11-01.1 sends none).
    """
    held = report.get("held")
    return int(held) if isinstance(held, (int, float)) else 0


class ThermalOps:
    """Thermal/weather wrappers over RS's typed RPC methods.

    Reached as `rs.thermal` (see core.RsClient.thermal).

    Parameters
    ----------
    client : Any
        The :class:`~rs_client.RsClient` whose ``_call`` these wrappers send through.
    """

    def __init__(self, client: Any) -> None:
        self._c = client

    def set_source_enabled(self, actor_name: str, enabled: bool) -> dict:
        """Toggle a held-temp (``RS_ThermalSource=``) source on or off.

        This triggers the M3.10.8 R11 warm-up (``False`` → ``True``) or cool-down (``True`` →
        ``False``) ramp toward the new target (the source's setpoint when enabled, the local air
        temperature when disabled).

        Matches ``actor_name`` against every registered source's owner's ADR-0024 name — its
        ``RS_Name`` tag value, else its FName — case-insensitively; never the editor label, which a
        cooked build does not have. Applies to all that match. The next thermal tick picks up the
        new target and starts the relaxation with whatever ``WarmupTimeConstant_s`` /
        ``CooldownTimeConstant_s`` the source carries (both default 0 ⇒ snap to target).

        Calls the typed ``set_source_enabled`` RPC. When no held-temperature source's actor has
        that name the server refuses with :class:`RsApiError` -32001 (``data.reason``
        ``"actor_not_found"``, ``data.field`` ``"actor_name"``) and nothing changes (schema
        2026-10-26.6; it answered ``{"matched": 0}``).

        Parameters
        ----------
        actor_name : str
            The source actor's ADR-0024 name.
        enabled : bool
            The source's new state.

        Returns
        -------
        dict
            ``{"matched": int}``: how many sources were set, one or more.
        """
        return self._c._call("set_source_enabled", {"actor_name": actor_name, "enabled": bool(enabled)})

    def set_use(
        self,
        actor: str,
        *,
        engine: "bool | None" = None,
        speed_kmh: "float | None" = None,
        measured_speed: bool = False,
        parked_minutes: "float | None" = None,
        rise: "float | None" = None,
    ) -> dict:
        """Change how an object in use is used, and read how warm that makes it.

        For an actor that carries heat from use (an ``RS_ThermalUse=`` tag, RS ADR-0061, or the label
        of a car that was seen to drive, RS ADR-0064): a car's bonnet, grille, tyres, wheel centres
        and exhaust. The engine of a car that is warm by its label goes on and off by itself until a
        call changes something. What is left out stays as it is; with nothing
        but ``actor`` the call only reads. The spots move toward the new state on the thermal clock:
        with that clock frozen their rises stay, except that ``parked_minutes`` sets them at once.

        Calls the typed ``set_thermal_use`` RPC. An actor nobody has by that name, or one that carries
        no heat from use, is refused with :class:`RsApiError` -32001 (``data.reason``
        ``"actor_not_found"``) and nothing changes.

        Parameters
        ----------
        actor : str
            The actor's FName, or its ``RS_Name`` tag value.
        engine : bool | None
            The engine runs.
        speed_kmh : float | None
            The speed the warmth follows, km/h.
        measured_speed : bool
            Follow the speed the actor is seen to move at again; not together with ``speed_kmh``.
        parked_minutes : float | None
            Make it a car parked that many minutes ago after a town drive, its engine off; not together
            with ``engine=True`` or a speed.
        rise : float | None
            A factor on every rise.

        Returns
        -------
        dict
            ``actor``, ``engine``, ``speed_kmh``, ``speed_measured``, ``rise`` and ``spots``, a list of
            ``{"name": str, "rise_c": float}``.

        Raises
        ------
        ValueError
            When ``speed_kmh`` and ``measured_speed`` are both given.
        """
        if measured_speed and speed_kmh is not None:
            raise ValueError("pass speed_kmh or measured_speed=True, not both")
        params: dict = {"actor": actor}
        if engine is not None:
            params["engine"] = bool(engine)
        if measured_speed:
            params["speed_kmh"] = None
        elif speed_kmh is not None:
            params["speed_kmh"] = float(speed_kmh)
        if parked_minutes is not None:
            params["parked_minutes"] = float(parked_minutes)
        if rise is not None:
            params["rise"] = float(rise)
        return self._c._call("set_thermal_use", params)

    def add_print(
        self,
        actor: str,
        position: "Sequence[float]",
        normal: "Sequence[float]",
        *,
        on: "str | None" = None,
        shape: str = "box",
        half_size_cm: "Sequence[float] | None" = None,
        turn_deg: "float | None" = None,
        to: "Sequence[float] | None" = None,
        between_s: "float | None" = None,
        picture: "str | None" = None,
        picture_lay: "str | None" = None,
        layout_from: "Sequence[float] | None" = None,
        layout_to: "Sequence[float] | None" = None,
        soft_edge: "float | None" = None,
        touch_c: "float | None" = None,
        touched_s: "float | None" = None,
        toucher: "str | None" = None,
        ago_s: "float | None" = None,
        material: "str | None" = None,
        first_share: "float | None" = None,
        half_left_s: "float | None" = None,
    ) -> dict:
        """Leave a print: the warmth of something that touched an actor.

        A hand on a wall, a foot on a floor, a cold can (RS ADR-0063). The touch is over when the call is
        made. From then on the thermal picture shows the print, in material mode: it blurs and fades on the
        thermal clock as the touched material makes it, and goes by itself.

        Calls the typed ``add_thermal_print`` RPC. It is refused with :class:`RsApiError`: -32001 when no
        actor has the name, -32602 with ``data.field`` when a value makes no sense or nothing of the actor
        lies at the place.

        Parameters
        ----------
        actor : str
            What was touched: the actor's FName, or its ``RS_Name`` tag value.
        position : Sequence[float]
            The point that was touched, on the surface, ``[x, y, z]`` in cm: the middle of the print, or
            the older end of a strip. In the world; with ``on``, along that part's own axes.
        normal : Sequence[float]
            The way out of the surface there.
        on : str | None
            What the places count from: a component of the actor, or a bone or socket of its meshes.
        shape : str
            ``"box"``, ``"cylinder"``, ``"ball"``, ``"picture"`` or ``"strip"``.
        half_size_cm : Sequence[float] | None
            Half the size: to the right, down, and how far the surface may lie from the point.
        turn_deg : float | None
            How far it is turned, clockwise for who looks at the surface; at 0 its upper edge lies toward
            the world's up, on a floor toward +X.
        to : Sequence[float] | None
            A strip's newer end.
        between_s : float | None
            How long after its older end a strip's newer end was touched.
        picture : str | None
            The path of the texture of a picture print (its red channel).
        picture_lay : str | None
            ``"flat"``, ``"wrapped"`` (round a pipe) or ``"by_texture"`` (the model's texture layout).
        layout_from : Sequence[float] | None
            The first corner of the rectangle of the texture layout a ``"by_texture"`` picture fills.
        layout_to : Sequence[float] | None
            Its other corner.
        soft_edge : float | None
            The outer part over which a new print falls to nothing, as a share of its smaller half size.
        touch_c : float | None
            How warm the toucher was, degC; 33 when left out.
        touched_s : float | None
            How long it touched, s; 5 when left out.
        toucher : str | None
            ``"skin"`` or ``"can"``, for how much heat it holds.
        ago_s : float | None
            How long ago the touch ended, s of the thermal clock.
        material : str | None
            What was touched: a type of the thermal sensor's library or a preset's name; found from the
            mesh when left out.
        first_share : float | None
            How far the surface has moved toward the toucher's temperature just after the touch, in place
            of the calculated share.
        half_left_s : float | None
            The time after which half of that is left, s, in place of the calculated one.

        Returns
        -------
        dict
            ``id``, ``actor``, ``component``, ``material``, ``material_from``, ``first_share``,
            ``half_left_s`` and ``kept``. ``kept`` is False, with ``why_not_kept`` in words, for a print of
            which nothing is left to see, and for one that would be the faintest of an actor that is full.
        """
        def number(v: "float | None") -> "float | None":
            return None if v is None else float(v)

        def place(v: "Sequence[float] | None") -> "list[float] | None":
            return None if v is None else [float(x) for x in v]

        params: dict = {
            "actor": actor, "shape": shape, "position": place(position), "normal": place(normal), "on": on,
            "half_size_cm": place(half_size_cm), "turn_deg": number(turn_deg), "to": place(to),
            "between_s": number(between_s), "picture": picture, "picture_lay": picture_lay,
            "layout_from": place(layout_from), "layout_to": place(layout_to), "soft_edge": number(soft_edge),
            "touch_c": number(touch_c), "touched_s": number(touched_s), "toucher": toucher, "ago_s": number(ago_s),
            "material": material, "first_share": number(first_share), "half_left_s": number(half_left_s),
        }
        for key in [k for k, v in params.items() if v is None]:   # what is left out is the server's to say
            del params[key]
        return self._c._call("add_thermal_print", params)

    def clear_prints(self, actor: "str | None" = None, *, print_id: "int | None" = None) -> int:
        """Take thermal prints away.

        Calls the typed ``clear_thermal_prints`` RPC.

        Parameters
        ----------
        actor : str | None
            Only those of this actor; None: of every one.
        print_id : int | None
            Only the one with this number (``id`` of :meth:`add_print`'s answer).

        Returns
        -------
        int
            How many went; one that had faded by itself is not counted.
        """
        params: dict = {}
        if actor is not None:
            params["actor"] = actor
        if print_id is not None:
            params["id"] = int(print_id)
        return int(self._c._call("clear_thermal_prints", params)["removed"])

    def set_thermal_time_multiplier(self, multiplier: float) -> dict:
        """Set the speed of the one thermal clock, in simulated seconds per WORLD second.

        A world second is the world's tick time: scaled by time dilation, and not
        advancing at all while the world is paused. Not wall-clock time.

        ``0`` = freeze. ``1`` = world time. ``10`` = 10x faster. Etc.

        Server-side this is sugar for ``TimeOfDayRate_hours_per_sec =
        multiplier / 3600``: there is a single thermal clock, so ``0`` freezes
        ALL thermal dynamics *and* the time-of-day clock (they are the same
        clock). Useful for visualization speedup or ML dataset frame collection.

        Calls the typed ``set_time_multiplier`` RPC. When an outside owner holds the time of
        day (RS ADR-0037; ``get_time_of_day()["time_owner"] != "RS"``) the server refuses the
        write with :class:`RsApiError` -32010, ``data["reason"] == "clock_owned_elsewhere"``,
        and changes nothing; the message names the owner.

        Parameters
        ----------
        multiplier : float
            Simulated seconds per world second.

        Returns
        -------
        dict
            The clock after the call: ``{"time_of_day_hours", "rate_hours_per_sec",
            "time_multiplier", "time_owner"}`` (as :meth:`get_time_of_day`).
        """
        return self._c._call("set_time_multiplier", {"multiplier": float(multiplier)})

    def solve_thermal_steady_state(
        self,
        max_iterations: int = 1000,
        tolerance_c: float = 0.01,
        internal_step_s: float = 1.0,
        allow_partial: bool = False,
    ) -> dict:
        """Solve to equilibrium in one shot: iterate the ODE until temperatures stabilize.

        Independent of the time multiplier; runs the resistance-network
        balance until max delta-per-iteration drops below ``tolerance_c``
        or ``max_iterations`` is hit. Useful for ML datasets where you
        want each captured frame at thermal equilibrium without waiting
        for transients to settle.

        Calls the typed ``solve_thermal_steady_state`` RPC.

        Parameters
        ----------
        max_iterations : int
            The iteration cap. Default 1000.
        tolerance_c : float
            Converged when the max delta per iteration drops below this, °C. Default 0.01.
        internal_step_s : float
            The integration step, seconds. Default 1.0.
        allow_partial : bool
            Return an unconverged report instead of raising. Default False.

        Returns
        -------
        dict
            The RPC's structured report::

                {"converged": bool, "iterations": int,
                 "components": int, "final_max_delta_c": float, "held": int}

            ``converged`` is false for two causes: the ``max_iterations`` cap, or a thermal value
            held at its last finite value (``held`` > 0: a non-finite input, which the UE log names
            in an Error). A server before schema 2026-11-01.1 sends no ``held``; it reads as 0.

        Raises
        ------
        RsThermalSolveError
            Always when the registry was empty (the server's -32007 — nothing was solved, so a
            "success" here would be a silent lie); and when the solve did not converge (the message
            says which cause, from ``held``), unless ``allow_partial=True`` is passed to accept the
            unsettled state.
        RsApiError
            Any other refusal by the server, re-raised as it came.
        """
        try:
            r = self._c._call("solve_thermal_steady_state", {
                "max_iterations": int(max_iterations),
                "tolerance_c": float(tolerance_c),
                "internal_step_s": float(internal_step_s),
            })
        except RsApiError as e:
            if e.code == _ERR_THERMAL_REGISTRY_EMPTY:
                raise RsThermalSolveError(e.message, e.code, e.data) from e
            raise
        if not r.get("converged") and not allow_partial:
            held = _held_of(r)
            if held > 0:
                raise RsThermalSolveError(
                    f"thermal solve did not converge: {held} thermal value(s) were held at their last finite "
                    f"value (a non-finite input; the UE log has an Error naming it); "
                    f"pass allow_partial=True to accept")
            raise RsThermalSolveError(
                f"thermal solve hit the max_iterations cap ({r.get('iterations')} iterations, "
                f"final_max_delta_c={r.get('final_max_delta_c')}) without converging; "
                f"pass allow_partial=True to accept")
        return r

    def advance_thermal_seconds(
        self,
        seconds: float,
        internal_step_s: "float | None" = None,
    ) -> dict:
        """Advance the thermal sim by an exact span of SIMULATED seconds.

        The deterministic form of "let the sim run for a while": the server
        integrates ``seconds`` of thermal time in steps of ``internal_step_s``
        regardless of frame rate, machine load, or the thermal clock rate (it
        runs while the clock is frozen). It replaces the wall-clock idiom — set
        a time multiplier, ``time.sleep``, restore — whose simulated span was a
        function of RPC latency and tick cadence, so the same script produced a
        different answer on a different machine.

        Per step the server sets time-of-day from the start hour plus the elapsed
        span, then steps the ODE, then advances thermal levels on the same clock —
        time-of-day and the thermal clock are one clock.

        What actually tracks the live hour is narrower than "the weather": AIR
        TEMPERATURE is the only term sampled from it (unless the profile pins air) —
        and, since RS ADR-0030, the SKY, which is no longer a constant but is derived
        from that live air plus the profile's humidity and cloud cover, so it follows
        the diurnal curve about 12-17 K below the air. (A profile with
        ``ClearSkyModel = Fixed`` — the Indoor preset, or a scene with a specified
        test sky — keeps a constant clear sky, with the cloud term still on top.)
        Humidity, cloud cover and solar gains are profile constants, and the one
        time-varying solar term is the elevation factor — which reads the sun ACTOR's
        transform. ``get_thermal_inputs`` reports ``provenance.sky_model`` /
        ``sky_emissivity`` / ``vapour_pressure_hpa`` / ``cloud_fraction_effective``
        beside ``sky_c``, so which of these applied is readable rather than assumed.

        TWO SKIES SINCE RS ADR-0031. ``sky_c`` is BROADBAND and is the sky the energy
        balance above used. ``provenance.sky_inband_c`` (with
        ``sky_inband_emissivity``) is the 8–14 µm hemispherical sky the SENSOR renders
        against — the ``(1 − ε)`` reflected term and the sky background pixel — and
        frame metadata carries it as ``thermal_stats.sky_inband_c`` beside the
        unchanged broadband ``sky_temp_c``. The two are 24–37 K apart under a clear
        sky and that is deliberate: in the atmospheric window the clear atmosphere is
        nearly transparent, so what a camera sees reflected in bare metal is far colder
        than what the metal loses heat to. Reproducing an APPARENT temperature from the
        debug channels uses ``sky_inband_c``; reproducing a SURFACE temperature uses
        ``sky_c``.

        PER-PIXEL TILT SINCE RS ADR-0032. ``sky_inband_c`` is HEMISPHERICAL — the sky a
        face-up surface sees. Since ADR-0032 each pixel reflects the part of the sky its
        own TILT sees, so reproducing an apparent temperature needs the frame's tilt
        table rather than that one number. Frame metadata carries, in ``thermal_stats``:

          ``sky_inband_tilt_table``  19 window emissivities ε_w(β), β = 0…90° in 5° steps
          ``sky_inband_tilt_c``      the same 19 rows as reflected sky temperatures, °C
          ``sky_inband_tilt_step_deg``  the step (5.0)
          ``t_ground_reflected_c``   what the ``(1 − F_sky)`` half reflects — the landscape
                                     level's temperature, or the air where there is none
          ``t_ground_is_landscape``  false when it fell back to air

        Entry 0 of either table IS ``sky_inband_emissivity`` / ``sky_inband_c``, which is
        how a reader checks the table belongs to the frame. To reproduce one pixel::

            cos_b = clip(2 * debug_sky_view_factor - 1, -1, 1)
            beta  = degrees(arccos(cos_b))
            # lerp the ENDPOINT, not the temperature: the sensor interpolates
            # (T+273.15)**4 for R-grey / band radiance for R-band, and interpolating
            # temperatures instead differs inside each 5 deg cell.
            L_env = F * lerp(endpoints, beta / 5.0) + (1 - F) * B(t_ground_reflected_c)
            L     = eps * B(T_surface) + (1 - eps) * L_env

        the testbed's ``stages/S13_MultiMaterial/test.py`` ``_closure`` is the worked example.

        A pixel that mirrors (``Config.ShineStrength`` above 0, and it is 1 by default,
        ADR-0060) has NaN in ``debug_sky_view_factor``: there ``L_env`` is
        ``B(debug_reflected_env_temp)``, a channel that holds the same for every other surface
        pixel. With ``Config.bMirrorNeighbours`` (on by default, ADR-0065) that is also a wall,
        a car or a person that the pixel mirrors, not sky and ground alone; with
        ``Config.bMirrorRays`` (off by default, ADR-0067) in its true shape. (A matt pixel of emissivity 0.99 or
        more reads its surface temperature, with no reflected part.)

        ONE CAVEAT, on the wire because it cannot be seen from it: the tilt is recovered
        from ``debug_sky_view_factor``, which carries ``min(geometric tilt, the actor's
        effective sky openness)``. The recovery is EXACT only where that openness is 1 —
        true on every outdoor climate profile, and so on every stage but S06 and on all of
        M1. Where an actor carries an ``svf=`` tag below 1 the recovered tilt is biased
        toward "leaning" and its reflected sky reads warm (at ``svf=0.7``: a face-up plate
        recovers β = 66°, +0.2 K of apparent T at ε 0.95, +2.3 K at ε 0.5). See ADR-0032
        decision 3.

        The sun moves with the march ONLY on a map that carries the RS sun driver
        (``URsSunDriverComponent``), shared with :meth:`thermal_diurnal_spinup`: every
        step sets time-of-day through the one setter, which re-aims a driver-owned
        sun synchronously, in the call. A sun rig that follows the clock from its own
        Tick (a Blueprint, a Level Sequence) cannot move inside a synchronous call —
        there, advancing 14:00 -> 20:00 gives the evening air-temperature curve but
        NOT the solar ramp-down. The sub-hour transients the stages measure are
        unaffected either way.

        Unlike :meth:`solve_thermal_steady_state` there is no convergence test, so
        a settled scene still advances its full span — which is what a transient
        measurement needs.

        ``internal_step_s`` is optional: omit it and the SERVER resolves the step
        to its own ``FixedStep_s``, the engine's canonical thermal step. That is
        deliberately the only home for the default — the resolved value comes back
        in the reply, so no client keeps a copy that can drift from the engine's.

        Calls the typed ``advance_thermal_seconds`` RPC and returns its
        structured report::

            {"seconds_advanced": float, "steps": int, "components": int,
             "internal_step_s": float}

        ``seconds_advanced`` is exactly the request: a span needing more than the
        server's 100,000-step limit is REFUSED (``RsApiError`` -32602, reason
        ``step_cap_exceeded``; nothing mutated), never truncated. The client waits for
        the call the longer of the schema's worst case for it times its margin and the
        client's ``timeout_s`` (RS ADR-0044 decision 10).

        Parameters
        ----------
        seconds : float
            The simulated span, seconds; must be > 0.
        internal_step_s : float | None
            The integration step, seconds; must be > 0. None (the default) lets the server
            choose (above).

        Returns
        -------
        dict
            The structured report above.

        Raises
        ------
        ValueError
            ``seconds``, or a passed ``internal_step_s``, is not > 0 (NaN included); nothing is sent.
        RsThermalSolveError
            When the registry was empty (the server's -32007 — nothing advanced, so a "success"
            here would be a silent lie).
        RsApiError
            Any other refusal by the server (the step cap above included), re-raised as it came.
        """
        if not seconds > 0:
            raise ValueError(f"advance_thermal_seconds: seconds must be > 0, got {seconds!r}")
        params: dict = {"seconds": float(seconds)}
        if internal_step_s is not None:
            if not internal_step_s > 0:
                raise ValueError(
                    f"advance_thermal_seconds: internal_step_s must be > 0, got {internal_step_s!r}")
            params["internal_step_s"] = float(internal_step_s)
        try:
            r = self._c._call("advance_thermal_seconds", params)
        except RsApiError as e:
            if e.code == _ERR_THERMAL_REGISTRY_EMPTY:
                raise RsThermalSolveError(e.message, e.code, e.data) from e
            raise
        return r

    def set_time_of_day(
        self,
        hours: float,
        rate_hours_per_sec: Optional[float] = None,
    ) -> dict:
        """Set the thermal world's diurnal clock (M3.10.7).

        ``hours`` is wrapped to ``[0, 24)``. The thermal subsystem uses it for
        the diurnal air-temperature curve and the solar terms; where the sun rig
        carries a ``URsSunDriverComponent`` the sun is re-aimed in the same call
        (a rig without one reads ``time_of_day`` on its own next tick), and RS
        reads the directional source's transform. ``rate_hours_per_sec``
        (optional) is the speed of the one thermal clock: hours of simulated
        time-of-day per WORLD second (dilated; not advancing while paused; not
        wall-clock). Pass ``0`` to freeze it, which freezes all thermal state as
        well; omit it to leave the current rate unchanged. For reproducible ML
        snapshots, set ``hours`` directly and leave the rate at 0.

        Calls the typed ``set_time_of_day`` RPC. When an outside owner holds the time of day
        (RS ADR-0037; ``get_time_of_day()["time_owner"] != "RS"``) the server refuses the whole
        call — hour and rate — with :class:`RsApiError` -32010, ``data["reason"] ==
        "clock_owned_elsewhere"``, and changes nothing; the message names the owner.

        Parameters
        ----------
        hours : float
            The hour of day.
        rate_hours_per_sec : Optional[float]
            The clock's new rate; None (the default) leaves it unchanged.

        Returns
        -------
        dict
            The clock after the call, as :meth:`get_time_of_day` returns it.
        """
        params: dict = {"hours": float(hours)}
        if rate_hours_per_sec is not None:
            params["rate_hours_per_sec"] = float(rate_hours_per_sec)
        return self._c._call("set_time_of_day", params)

    def get_time_of_day(self) -> dict:
        """Read the thermal world's diurnal clock (M3.10.7). Never refused under an outside owner.

        It writes nothing, so a clock owner (RS ADR-0037) does not refuse it. The server refuses
        it with :class:`RsApiError` -32603 when there is no world (reason ``no_world``) or
        the world has no thermal subsystem (``"UThermalWorldSubsystem unavailable"``, reason
        ``subsystem_unavailable``).

        Calls the typed ``get_time_of_day`` RPC.

        Returns
        -------
        dict
            ``{"time_of_day_hours": float, "rate_hours_per_sec": float, "time_multiplier": float,
            "time_owner": str}`` — the hour in [0, 24), the clock's rate in hours per WORLD second,
            the same rate as simulated seconds per world second, and ``"RS"`` or the outside
            owner's name (RS ADR-0037).
        """
        return self._c._call("get_time_of_day", {})

    def cold_start_levels(self) -> int:
        """Cold-start every RELEASED thermal level so it re-seeds at its current T_eq.

        Pinned levels keep their pin. The diurnal-sweep idiom: :meth:`set_time_of_day`, then this, then
        capture — a clean steady snapshot for that hour.

        Calls the typed ``thermal_cold_start_levels`` RPC.

        Returns
        -------
        int
            The released levels re-seeded.
        """
        return int(self._c._call("thermal_cold_start_levels", {})["levels_reseeded"])

    def left_out(self) -> list[dict]:
        """List what each material-mode thermal sensor left out of its thermal picture at its last resolve.

        Every component left out, with the material that decided it and why: no thermal switch (run the
        scene tool), a light-like or sky material, an effect, a sprite, a switched pin that compiles its
        constant, a missing usage flag. A sensor in another source mode is not listed. Read on request; no
        part of a recording.

        Calls the typed ``get_thermal_left_out`` RPC.

        Returns
        -------
        list[dict]
            One per material-mode thermal sensor of the world: ``{"sensor": str, "resolved": bool,
            "left_out": [{"object": str, "material": str, "reason": str}, ...]}``. ``sensor`` and
            ``object`` are ``"<actor>.<component>"`` by internal names; ``material`` is empty when none
            decided it; ``resolved`` is False when the world changed since the sensor's last resolve
            (its next capture resolves again).
        """
        return list(self._c._call("get_thermal_left_out", {})["sensors"])

    def attach_sun_driver(self, yaw_at_solar_noon_deg: Optional[float] = None,
                          azimuth_deg_per_hour: Optional[float] = None) -> dict:
        """Put a transient ``URsSunDriverComponent`` on the world's directional light.

        The sun is then re-aimed IN each clock write (:meth:`set_time_of_day`) instead of on a
        Blueprint rig's next tick, and the tick of every ``*ThermalSun*`` actor is turned off so
        the rig stops fighting it. No map edit; the world keeps it until it is torn down.

        Calls the typed ``attach_sun_driver`` RPC. When the world has no directional light the
        server refuses with :class:`RsApiError` -32001 ``actor_not_found``; nothing changes.

        Parameters
        ----------
        yaw_at_solar_noon_deg : Optional[float]
            The new driver's yaw at solar noon (the class default, 90, when omitted). Unused
            when the light's actor already carries a driver.
        azimuth_deg_per_hour : Optional[float]
            The new driver's azimuth rate (the class default, 15, when omitted). Unused when
            the light's actor already carries a driver.

        Returns
        -------
        dict
            ``{"added", "light_actor", "yaw_at_solar_noon_deg", "azimuth_deg_per_hour",
            "silenced_actors", "before", "after"}``: ``added`` is False when the light's actor
            already carried a driver (left as it is); ``before`` / ``after`` are sun reports, as
            :meth:`get_sun_driver_report` returns them.
        """
        params: dict = {}
        if yaw_at_solar_noon_deg is not None:
            params["yaw_at_solar_noon_deg"] = float(yaw_at_solar_noon_deg)
        if azimuth_deg_per_hour is not None:
            params["azimuth_deg_per_hour"] = float(azimuth_deg_per_hour)
        return self._c._call("attach_sun_driver", params)

    def get_sun_driver_report(self) -> dict:
        """Report the sun as RS sees it, read-only, with or without a sun driver.

        ``find_actors`` cannot give this: on the stage maps' Blueprint rig the ACTOR's rotation is
        identity at every hour, because the rig animates the light COMPONENT under it.

        Calls the typed ``get_sun_driver_report`` RPC.

        Returns
        -------
        dict
            ``{"time_of_day_hours", "source", "toward_sun", "elevation_factor", "lights"}``:
            the directional thermal source the solar solve reads (``""`` when none), the unit
            vector TOWARD the sun it resolves (``[0, 0, 0]`` without a source), the solar
            elevation factor, and every directional light as ``{"light", "actor",
            "rotation_pyr"}`` (its WORLD rotation, degrees).
        """
        return self._c._call("get_sun_driver_report", {})

    def thermal_diurnal_spinup(
        self,
        target_hour: float,
        from_hour: float = 0.0,
        internal_step_s: float = 300.0,
        max_steps: int = 2000,
        allow_partial: bool = False,
    ) -> dict:
        """Cold-start the thermal sim and march it from ``from_hour`` to ``target_hour`` (M3.10.7 R12).

        Sets every dynamic thermal component to the ``from_hour`` air temperature
        at its location, then integrates the ODE forward — advancing the diurnal
        clock as it goes — until it reaches ``target_hour``. Unlike
        :meth:`solve_thermal_steady_state` (which jumps straight to equilibrium
        at the *current* hour), this carries the thermal-mass lag the diurnal
        forcing builds up over the morning (a heavy slab is still climbing while
        a thin panel has already turned over). The clock wraps:
        ``from_hour=20, target_hour=6`` is a 10-hour spin-up across midnight.
        ``internal_step_s`` is the integration step (coarse is fine — the
        default Tier-1 relaxation is unconditionally stable). After the call,
        capture once for a snapshot at ``target_hour`` with realistic lag.

        Calls the typed ``thermal_diurnal_spinup`` RPC.

        Parameters
        ----------
        target_hour : float
            The hour to march to.
        from_hour : float
            The hour to cold-start at. Default 0.0.
        internal_step_s : float
            The integration step, seconds. Default 300.0.
        max_steps : int
            The step cap. Default 2000.
        allow_partial : bool
            Return an unconverged report instead of raising. Default False.

        Returns
        -------
        dict
            The RPC's structured report::

                {"converged": bool, "iterations": int,
                 "components": int, "final_max_delta_c": float, "held": int}

            ``iterations`` is the ODE steps run, ``components`` the number
            cold-started, and ``final_max_delta_c`` is always 0 (per-step delta is
            not tracked for a spin-up). ``converged`` is false for two causes: the
            ``max_steps`` cap was hit before ``target_hour``, or a thermal value was held at
            its last finite value at the end of the march (``held`` > 0: a non-finite input,
            which the UE log names in an Error). A server before schema 2026-11-01.1 sends no
            ``held``; it reads as 0.

        Raises
        ------
        RsThermalSolveError
            Always when the registry was empty (the server's -32007 — nothing was solved); and
            when the spin-up did not converge (the ``max_steps`` cap, or a value held at the
            end; the message says which, from ``held``), unless ``allow_partial=True`` is passed
            to accept it.
        RsApiError
            Any other refusal by the server, re-raised as it came.
        """
        try:
            r = self._c._call("thermal_diurnal_spinup", {
                "target_hour": float(target_hour),
                "from_hour": float(from_hour),
                "internal_step_s": float(internal_step_s),
                "max_steps": int(max_steps),
            })
        except RsApiError as e:
            if e.code == _ERR_THERMAL_REGISTRY_EMPTY:
                raise RsThermalSolveError(e.message, e.code, e.data) from e
            raise
        if not r.get("converged") and not allow_partial:
            steps = r.get("iterations")
            held = _held_of(r)
            if held > 0:
                # The server says so (held, schema 2026-11-01.1): not the cap, whatever the step count.
                raise RsThermalSolveError(
                    f"thermal diurnal spin-up ran {steps} step(s) and did not converge: {held} thermal "
                    f"value(s) were held at their last finite value at the end of the march (a non-finite "
                    f"input; the UE log has an Error naming it); pass allow_partial=True to accept")
            raise RsThermalSolveError(
                f"thermal diurnal spin-up hit the max_steps cap ({int(max_steps)}) after "
                f"{steps} steps without reaching target_hour={float(target_hour)}; "
                f"raise max_steps or internal_step_s, or pass allow_partial=True to accept")
        return r

    def pin_level(
        self,
        scope: str,
        temp_c: float,
        name: Optional[str] = None,
        class_id: Optional[int] = None,
        actor: Optional[str] = None,
    ) -> dict:
        """Hold one thermal level at an authored temperature.

        The *declared* end of the declared↔simulated spectrum (surface-state contract §5).
        The pinned/released flag lives in the world's level registry; this call and
        :meth:`release_level` only flip it and compute nothing. Not on this wire, by design:
        component-scope levels (a thermal component keeps its own tag and held paths), batch
        pins and wildcard releases. A pinned level consumes thermal time but does not integrate: it reads
        ``temp_c`` immediately and keeps reading it until :meth:`release_level`.
        Creating a level *by pinning it* is legal — pinning an engine before its
        first capture is the normal way to declare it — and the returned
        ``existed`` says which happened.

        ``scope`` is one of ``"class"``, ``"type"``, ``"actor_override"``,
        ``"landscape"``. ``name`` is required for ``type`` (the material-library
        type name) and ``actor_override`` (the actor's ``RS_Name:`` tag value, else
        its FName — ADR-0024: the tag is the addressable identity and survives
        cooking; either separator is read, so ``RS_Name=Foo`` resolves the same as
        ``RS_Name:Foo``); ``class_id`` is required for ``class``; ``landscape`` is
        the one key and needs neither.

        ``actor`` addresses a class/type **member** level (ADR-0027 2b): each actor
        of that class or type with no thermal tag or component owns its own level,
        and is named by the same rule as ``actor_override`` (its ``RS_Name:`` value,
        else its FName). Omit it to address the *pooled* class/type level — the one
        that what has no level of its own reads (a packed object, a landscape, a
        slot of an actor with its own thermal tag or component).
        It is refused (``-32602``) for ``actor_override`` (there the actor **is**
        ``name``) and ``landscape``. A member level exists only after a capture has
        resolved that actor to that class/type; pinning ahead of that is legal, and
        a pin survives the sweep that would otherwise remove the level.

        An ``actor_override`` pin is **refused** (``-32008``
        ``ThermalLevelOwnedElsewhere``) when something else already owns the
        named actor's rendered temperature: a non-directional thermal component,
        or an ``RS_ThermalTex=`` / ``RS_ThermalTexPattern=`` tag whose texture
        *loads*. Either way the level would render nowhere and the actor's next
        rescan would delete it. For a component, set the component instead, with
        ``set_actor_tags`` (``RS_ThermalSource=<C>`` held, or
        ``RS_ThermalDynamic=<C>`` relaxing) — that call rescans the actor itself;
        for a texture, the texels carry T per pixel.

        It is refused on this scope for one more reason: an ``RS_Thermal=`` tag
        that **fixes** the temperature (``temp=`` / ``fixed=`` / a leading bare
        number). A fixed binding renders that number directly and reads no level
        of any scope, so the pin is not deleted but *stranded* — reported by
        :meth:`get_levels` for ever while the image keeps showing the tag's
        number. Set the number in the tag, or re-author the tag so it sets no
        temperature at all — there are three fixing spellings (a ``temp=``/``fixed=``
        key, a leading bare number like ``RS_Thermal=50``, and a fixed preset name
        like ``RS_Thermal=Skin``), and only the first has a field to delete. A tag
        that sets no temperature is pinnable here, and is what the level is for.

        .. note::
           The test reads the **tag** only. An actor whose palette class is fixed
           (``RS_Seg=Person``) while its tag sets no temperature is still accepted
           and still renders the class's fixed value, and so is a pin placed before
           a fixed tag was added. Both are known gaps, marked ``DEBT`` in the
           handler; the complete fence belongs in the bind path.

        A **member** pin (a ``class``/``type`` scope plus ``actor``) is refused
        with the same code on a *wider* test: any actor the per-actor bind path
        binds at all, which includes an actor carrying only an ``RS_Thermal=``
        tag. Such an actor renders through its own bound MID, no member MID is
        ever minted for it, and a member level pinned on it would sit in
        ``get_levels`` being solved for ever while nothing displayed it.

        The refusal names the route that works, and which route that is depends
        on the tag. A tag that **fixes** the temperature (``temp=`` / ``fixed=``,
        or the legacy leading bare number) makes the binding render that number
        directly and read *no level of any scope* — change it with
        ``set_actor_tags``; no pin can move it. A tag that leaves the temperature
        **dynamic** (an ``eps``/``alpha``/micro-variation patch) is read from the
        actor's ``actor_override`` level, so that is the key to pin.

        A key naming no actor is still pinnable, and so is a tagless,
        componentless actor: pinning ahead of a spawn *or* ahead of the tag is
        legal, and the level keeps its pin through every rescan until something
        else takes the temperature.

        The refusals above are the server's, raised as :class:`RsApiError`.

        Parameters
        ----------
        scope : str
            ``"class"``, ``"type"``, ``"actor_override"`` or ``"landscape"``.
        temp_c : float
            The temperature to hold, °C.
        name : Optional[str]
            The type name (``type``) or the actor's name (``actor_override``); default None.
        class_id : Optional[int]
            The class (``class``); default None.
        actor : Optional[str]
            A member actor of a ``class``/``type`` level; default None (the pooled level).

        Returns
        -------
        dict
            ``{"pinned": True, "existed": bool}``.
        """
        params: dict[str, Any] = {"scope": scope, "temp_c": float(temp_c)}
        if name is not None:
            params["name"] = name
        if class_id is not None:
            params["class_id"] = int(class_id)
        if actor is not None:
            params["actor"] = actor
        return self._c._call("pin_thermal_level", params)

    def release_level(
        self,
        scope: str,
        name: Optional[str] = None,
        class_id: Optional[int] = None,
        actor: Optional[str] = None,
    ) -> dict:
        """Hand one thermal level back to the simulation.

        The *simulated* end of the spectrum (surface-state contract §5).

        The level stops being held and relaxes from its pinned value toward
        equilibrium on the one thermal clock; it does not teleport, so releasing
        a pinned 90 °C engine mid-capture shows it cooling.

        Key params are :meth:`pin_level`'s, minus ``temp_c``.

        Parameters
        ----------
        scope : str
            As :meth:`pin_level`.
        name : Optional[str]
            As :meth:`pin_level`; default None.
        class_id : Optional[int]
            As :meth:`pin_level`; default None.
        actor : Optional[str]
            As :meth:`pin_level`; default None.

        Returns
        -------
        dict
            ``{"released": bool}``. ``released=False`` means the key has no
            level — a **no-op by design, not an error**: releasing what was never
            pinned leaves the world exactly as it was.
        """
        params: dict[str, Any] = {"scope": scope}
        if name is not None:
            params["name"] = name
        if class_id is not None:
            params["class_id"] = int(class_id)
        if actor is not None:
            params["actor"] = actor
        return self._c._call("release_thermal_level", params)

    def get_levels(self) -> list[dict]:
        """Inspect the whole thermal level registry (surface-state contract §5).

        Pure read — computes nothing. One dict per level (Returns, below)::

            {"scope": str, "name": str, "class_id": int, "actor": str,
             "t_c": float, "t_deep_c": float, "pinned": bool, "pinned_t_c": float,
             "last_thermal_seconds": float}

        ``t_deep_c`` is the force-restore deep temperature beneath the level
        (ADR-0028) — its own running daily mean surface temperature, relaxing on a
        24 h constant, and the second half of a level's state. It is maintained for
        every level; whether anything *consumes* it is
        ``get_inputs()[...]["inputs"]["ground_h_w_per_m2k"]``, which is non-zero
        only where the material authors a ground thermal inertia (the landscape).

        ``name`` is ``""`` for keys that carry none (class / landscape) and
        ``class_id`` is 0 for keys that carry no class. ``actor`` is non-empty only
        on a class/type **member** level (ADR-0027 2b) — the one actor
        whose surface that level is; it is ``""`` on the pooled class/type key and
        on every other scope. So a class or type can appear several times: once
        pooled, once per member. The registry is small by construction —
        types + classes + members + actor overrides + one landscape.

        Names match case-insensitively on the server (FName semantics), but
        this list returns the engine's STORED case — e.g. pinning "stone"
        against a library that registered "Stone" hits the same key and
        reads back as "Stone". Compare names case-insensitively.

        Returns
        -------
        list[dict]
            The reply's ``levels`` array, as it came.
        """
        return self._c._call("get_thermal_levels")["levels"]

    def get_inputs(
        self,
        actor: Optional[str] = None,
        scope: Optional[str] = None,
        name: Optional[str] = None,
        class_id: Optional[int] = None,
    ) -> dict:
        """Read the RESOLVED thermal inputs: what the solver *used*, not what was authored.

        ``Schema/rs_api.schema.json`` is the authority on the fields. Not here, by design:
        writes (``set_environment``, tags and pins move things), per-pixel or per-texel data, and
        history (one snapshot per call; loop for a curve).

        A tag says ``alpha=0.15,wet,1.0``; the number that reaches the equilibrium
        is α clamped, the wetness composed with the weather at the probe, the
        evaporation flux at the **wind-augmented** h_c, the sun visibility from a
        trace. This returns the same ``FThermalEqInputs`` the solve consumes,
        produced by the same resolver — not a second resolution that could drift.

        Pure inspection: resolves at the current clock and environment, changes
        nothing.

        Selection — pass at most one::

            get_inputs()                              # every component AND every level
            get_inputs(actor="S09_Pond")              # one actor's components
            get_inputs(scope="landscape")             # one level
            get_inputs(scope="type", name="Stone")
            get_inputs(scope="type", name="Stone", actor="S14_Sphere")  # member

        ``actor`` matches an actor's FName or its ``RS_Name`` tag value. On its own
        it selects that actor's components; with a ``class``/``type`` ``scope`` it
        completes a **member** level key (ADR-0027 2b) and selects that one level.
        With scope ``actor_override`` or ``landscape`` the pair raises — those
        cannot carry a member actor, so the two select different things.

        Returns the whole envelope (Returns, below)::

            {"thermal_seconds": float, "time_of_day_h": float,
             "time_owner": str,   # "RS", or an outside owner's name (RS ADR-0037)
             "owner_physics_clock": str,  # "follow_owner" | "world_seconds": what physics
                                          # advances by under an outside owner
             "components": [{"key": {"actor", "rs_name", "component"},
                             "inputs": {...}, "outputs": {...}, "provenance": {...}}],
             "levels":     [{"key": {"scope", "name", "class_id", "actor"}, ...}]}

        An actor with no thermal component gives an empty ``components`` list, and
        a level key with no registered level an empty ``levels`` list — absence is
        a real state, not an error. Only an actor matching no FName and no RS_Name
        raises :class:`RsApiError` (-32001). A half-typed selector raises -32602
        rather than widening to everything: ``actor=""``, ``name``/``class_id``
        without a ``scope``, or a non-string ``scope``.

        **Tier-1 caveat.** ``components`` carries every registered thermal
        component, and this call resolves the *Tier-1 relaxation* inputs for all of
        them. That is what the solver used only for a Tier-1, non-skip-dynamics,
        non-directional component. Otherwise ``inputs``/``outputs`` are this call's
        Tier-1 resolution, **not** the solve's: Tier-2 integrates the Q_net ODE, a
        skip-dynamics component is held at its target, and a directional component
        is a source. Read ``provenance.dynamics_mode`` /
        ``provenance.skip_dynamics`` / ``provenance.directional`` first.

        ``inputs.t_clamp_c`` is ~3.4e38 (float max) when no snow clamp applies.
        ``inputs.hc_natural_w_per_m2k`` is the still-air baseline;
        ``provenance.h_c_w_per_m2k`` is the wind-augmented coefficient that drives
        evaporation — they differ whenever there is wind.
        ``inputs.forced_convection_multiplier`` (schema 2026-10-05.3) is the key's
        shape multiplier ``M`` on the wind-driven part only,
        ``h_c = hc_natural + M·5·v_rel^0.8``: a component's
        ``ForcedConvectionMultiplier`` as consumed (a negative value reads as 0,
        one that is not finite as 1),
        ``1`` when it authors none and for every level.

        **Ground heat storage (ADR-0028).** ``inputs.ground_h_w_per_m2k`` is the
        force-restore conductance ``h_g = P·sqrt(ω/2)`` from this key into the soil
        beneath it, and ``inputs.t_deep_c`` is the deep temperature it pulls toward.
        ``h_g = 0`` means "no ground beneath this key" — a physical statement, and
        the pre-ADR-0028 model exactly. It is 0 for every component, and non-zero
        on any LEVEL whose material authors a ``GroundThermalInertia_tiu``
        (ADR-0029 decision 4 opened that to mesh levels — M1's dirt ``Road`` is
        the first; the landscape has always had it).

        **Air coupling (ADR-0029).** ``inputs.air_coupling_scale`` is how many
        times the generic flat-slab air exchange ``h_c = 4 + 5·v^0.8`` this
        material gets, and ``outputs.air_extra_h_w_per_m2k`` is the resolved extra
        weight ``h_x = (scale − 1)·h_c`` the blend carried. A leaf is a few
        centimetres across, so it trades heat with the air several times faster
        than a wall; ``h_x`` is one more weight toward ``inputs.air_c``, OUTSIDE
        ``W_env``, which is why it makes a shaded canopy warmer *and* a sunlit one
        cooler. ``scale = 1`` (a flat slab) adds nothing and is the struct default;
        every shipped preset is 1 **except ``Vegetation``, which ships 4** — the
        conservative broadleaf figure (ADR-0029 decision 5), so an un-authored
        palette's vegetation class reads 4 and everything else reads 1. Anything
        else was authored in a scene's own content (M1's library carries 7). It is
        always 1 for a component, which carries no material bundle to read it from.
        ``provenance.h_c_w_per_m2k + outputs.air_extra_h_w_per_m2k`` is the
        material's effective air exchange.

        **Authored offset (RS ADR-0033 offset fix, schema 2026-09-24.1).**
        ``inputs.bulk_temp_offset_c`` is the material's authored bias ("runs N K
        above its balance"). It is a SOURCE inside the blend, beside
        ``delta_solar_c``, and ``outputs.t_eq_c`` already contains it — never add
        it again. Like the solar rise it is diluted by every weight outside
        ``W_env`` (an air-coupled leaf keeps ``N·W_env/H``); a ground-coupled level
        gets all of ``N`` back because ``t_deep_c`` carries it too.

        Two consequences for anything that checks numbers:

        * ``outputs.solar_rise_c`` is the **realised** solar rise — what ``t_eq_c``
          actually gained from the sun, ``inputs.delta_solar_c · W_env/H``. It is
          smaller than ``delta_solar_c`` exactly when the key carries an extra
          weight — the ground term, the air coupling, or a component's source
          coupling. A material pattern
          about this key is scaled by the same ratio, so a referee predicting a
          rendered lit-to-shaded step wants ``solar_rise_c``, not ``delta_solar_c``.
        * ``provenance.tau_s`` is the τ the key actually steps with. For a
          ground-coupled level that is the derived ``C_g/H``, and the
          ``provenance.inertia`` preset and ``outputs.tau_scale`` are not used at
          all — the preset is still reported so a reader can see it is unused.

        **Wet surface (RS ADR-0066, schema 2026-12-30.1).** A level entry carries ``wet``
        (``water_mm``, ``wet_share`` 0-1, ``t_c``) while rain or a ``wetness_frac`` set by hand has
        wet it and until it has dried; a dry level's entry has no such key. ``inputs`` and
        ``outputs`` stay those of the dry surface.

        Parameters
        ----------
        actor : Optional[str]
            An actor's FName or ``RS_Name`` value; default None.
        scope : Optional[str]
            A level key's scope; default None.
        name : Optional[str]
            A level key's name; default None.
        class_id : Optional[int]
            A level key's class; default None.

        Returns
        -------
        dict
            The envelope above. With no selector the request carries no params.
        """
        params: dict[str, Any] = {}
        if actor is not None:
            params["actor"] = actor
        if scope is not None:
            params["scope"] = scope
        if name is not None:
            params["name"] = name
        if class_id is not None:
            params["class_id"] = int(class_id)
        return self._c._call("get_thermal_inputs", params or None)

    def set_environment(self, changes: dict) -> dict:
        """Change the world's runtime environment state: climate and weather overrides (RS ADR-0048).

        ``changes`` is the format's document, sent as given (``None`` goes out as JSON ``null``)::

            {"world":   {"climate": {...} | None, "weather": {...} | None} | None,
             "volumes": {"<name>": {"climate": ..., "weather": ...} | None} | None}

        A key left out is unchanged; ``None`` clears everything below it: a field, a group, the
        world, one volume, or every volume (``"volumes": None``). Every change names its layer; there
        is no default target. A volume is named by its ADR-0024 name (its ``RS_Name`` tag value, else
        its FName), matched ignoring case. The fields, with the unit in each name::

            climate  air_temperature_mean_c, air_temperature_range_c, air_temperature_peak_hour_h,
                     clear_sky_model ("humidity" | "fixed"), clear_sky_temperature_c,
                     convection_coefficient_w_per_m2k, solar_bulk_gain_c, solar_surface_gain_c
            weather  air_temperature_c, humidity_pct, cloud_cover_frac (0-1),
                     precipitation_rate_mm_per_h, wetness_frac (0-1 by hand, -1 from the rain),
                     wind_velocity_m_per_s ([x, y, z], world)

        The overrides are never written to an asset and live and die with the world. The world
        layer sits under every volume: to set the weather where an unbound volume with a profile
        applies, name that volume. Rain or snow follows the composed air temperature (ADR-0018);
        precipitation also closes the sky's cloud deck (ADR-0030 decision 2b; light drizzle ~0.5
        mm/h, steady rain ~5, heavy ~25). Rain also wets the surfaces of thermal levels, which then dry
        (RS ADR-0066); ``wetness_frac`` holds them that wet instead, with no rain and the sky as it is.
        Surface temperatures are not touched: call
        :meth:`thermal_diurnal_spinup` or :meth:`cold_start_levels` afterwards for a settled scene.

        The server checks the whole document before applying any of it: an unknown volume name,
        a name two volumes share, an unknown key, a bad value or a climate value on a volume with
        no climate profile refuses the call, :class:`~rs_client.core.RsApiError` -32602
        (``data.reason`` ``volume_not_found`` / ``unknown_param`` / ``param_invalid`` /
        ``no_climate_profile``, ``data.field`` the value's path), and nothing changes.

        Parameters
        ----------
        changes : dict
            The document; its top-level keys are ``"world"`` and ``"volumes"``.

        Returns
        -------
        dict
            ``{"world": layer, "volumes": {name: layer}, "warnings": [str]}``: each layer the call
            touched, as :meth:`get_environment` returns it (``"volumes": None`` touches every
            volume), and one line per value set that its layer does not read (a peak hour under a
            shape curve, a clear-sky temperature under the humidity model, a field an inherit flag
            replaces), ``[]`` when none.

        Raises
        ------
        ValueError
            ``changes`` has a top-level key other than ``"world"`` and ``"volumes"``; nothing is
            sent.
        """
        unknown = sorted(set(changes) - {"world", "volumes"})
        if unknown:
            raise ValueError(f"set_environment: a change holds 'world' and 'volumes', not {unknown}")
        # Copied key by key, values untouched, so the keys sent are the ones the schema declares.
        params: dict[str, Any] = {}
        if "world" in changes:   params["world"] = changes["world"]
        if "volumes" in changes: params["volumes"] = changes["volumes"]
        return self._c._call("set_environment", params)

    def get_environment(self, selection: Optional[dict] = None) -> dict:
        """Read the world's runtime environment state (RS ADR-0048 decision 7).

        Selection::

            get_environment()                          # the world and every registered volume
            get_environment({"world": True})           # the world layer
            get_environment({"volumes": ["A", "B"]})   # those volumes (with "world": both)
            get_environment({"at": [x, y, z]})         # the values at a point (cm, world), alone

        Each layer is ``{"authored": {"climate": {...}, "weather": {...}}, "overrides": {...}}``.
        ``authored`` holds every field as the level authors it, ``None`` where the layer does not
        set it (a volume with no profile, or an inherit flag handing it to the layer below; the
        world with no air pin); a banded profile gives its base fields. ``overrides`` holds only
        what is set, and can be sent back unchanged as a :meth:`set_environment` layer. With
        ``at``: ``{"at": [...], "values": {"climate": {...}, "weather": {...}}, "layers":
        [{"layer": "world"}, {"layer": "volume", "name": ..., "weight": ...}, ...]}``, the layers
        in apply order, each mixing into the result so far by its weight.

        Parameters
        ----------
        selection : Optional[dict]
            ``"world"`` (``True``), ``"volumes"`` (a list of names) and/or ``"at"`` (alone); default
            None, everything.

        Returns
        -------
        dict
            ``{"world": layer, "volumes": {name: layer}}`` (the selected ones), or the ``at``
            reply above. An unknown volume name is :class:`~rs_client.core.RsApiError` -32602
            ``volume_not_found``.

        Raises
        ------
        ValueError
            ``selection`` has a key other than ``"world"``, ``"volumes"`` and ``"at"``; nothing is
            sent.
        TypeError
            ``selection["volumes"]`` is a single string, not a list of names; nothing is sent.
        """
        selection = selection or {}
        unknown = sorted(set(selection) - {"world", "volumes", "at"})
        if unknown:
            raise ValueError(f"get_environment: a selection holds 'world', 'volumes' and 'at', not {unknown}")
        params: dict[str, Any] = {}
        if "world" in selection:   params["world"] = selection["world"]
        if "volumes" in selection:
            if isinstance(selection["volumes"], str):
                raise TypeError("get_environment: 'volumes' is a list of names, not one string")
            params["volumes"] = list(selection["volumes"])
        if "at" in selection:      params["at"] = [float(v) for v in selection["at"]]
        return self._c._call("get_environment", params)

    def clear_environment(self) -> dict:
        """Clear every runtime environment override: the world's and every volume's (RS ADR-0048).

        Sends ``set_environment({"world": None, "volumes": None})``; the world then resolves as
        authored.

        Returns
        -------
        dict
            The :meth:`set_environment` reply: the world and every registered volume, each with
            empty ``overrides``.
        """
        return self._c._call("set_environment", {"world": None, "volumes": None})
