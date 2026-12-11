"""Pure-logic tests for `rs_client.thermal.env_balance_c` (no engine).

The expected values are HAND-computed below, not produced by the function: two stage tests
(S08_Weather, S09_Outdoor) judge the engine's equilibrium against this one formula, so a slip
in it would move both stages' bars together and neither would notice.

Every case sits at a film temperature of exactly 300 K, where the linearised radiative
coefficient of a black surface is a round product, and eps scales it LINEARLY:

    h_r = 4 · eps · sigma · T_m^3 = 4 · 1 · 5.670374419e-8 · 2.7e7 = 6.12400437252 W/(m²·K)
"""
import pytest

from rs_client.thermal import env_balance_c

H_R_300K = 6.12400437252


def _entry(air_c, sky_c, f_sky, eps, t_self_c, h_c):
    """One `get_inputs` component entry, reduced to the fields the formula reads."""
    return {"inputs": {"air_c": air_c, "sky_c": sky_c, "f_sky": f_sky, "eps": eps,
                       "t_self_c": t_self_c},
            "provenance": {"h_c_w_per_m2k": h_c}}


def test_open_sky_weights_air_and_sky_by_their_coefficients():
    """f_sky = 1, surface at air temperature (26.85 °C = 300 K), sky 20 K colder, h_c = 10:

        T_env = (h_c·T_air + h_r·T_sky) / (h_c + h_r)
              = (10·26.85 + 6.12400437252·6.85) / 16.12400437252
              = (268.5 + 41.94942995) / 16.12400437252 = 19.2538666 °C
    """
    e = _entry(air_c=26.85, sky_c=6.85, f_sky=1.0, eps=1.0, t_self_c=26.85, h_c=10.0)
    assert env_balance_c(e) == pytest.approx(19.2538666, abs=1e-6)


def test_film_temperature_is_the_mean_of_surface_and_air():
    """T_self = 46.85 °C (320 K), T_air = 6.85 °C (280 K): T_m is their MEAN, 300 K, so h_r is
    the same 6.124 — taken at the surface alone (320 K) it would be 7.432, at the air alone
    (280 K) 4.979. Half the hemisphere sees a sky 20 K colder than the air, h_c = 10:

        T_env = T_air − F_sky · 20 · h_r / (h_c + h_r)
              = 6.85 − 0.5 · 20 · 6.12400437252 / 16.12400437252 = 6.85 − 3.7980667 = 3.0519333 °C
    """
    e = _entry(air_c=6.85, sky_c=-13.15, f_sky=0.5, eps=1.0, t_self_c=46.85, h_c=10.0)
    assert env_balance_c(e) == pytest.approx(3.0519333, abs=1e-6)


def test_emissivity_scales_the_radiative_coefficient_linearly():
    """The open-sky case again with eps = 0.9 — the only case where 0 < eps < 1 meets a sky
    term, so the only one that pins the POWER of eps:

        h_r   = 0.9 · 6.12400437252 = 5.511603935268
        T_env = T_air − 20 · h_r / (h_c + h_r)
              = 26.85 − 110.23207870536 / 15.511603935268 = 26.85 − 7.1064268 = 19.7435732 °C

    eps² (h_r 4.9604) would give 20.2186, sqrt(eps) (h_r 5.8098) 19.5004.
    """
    e = _entry(air_c=26.85, sky_c=6.85, f_sky=1.0, eps=0.9, t_self_c=26.85, h_c=10.0)
    assert env_balance_c(e) == pytest.approx(19.7435732, abs=1e-6)


@pytest.mark.parametrize("f_sky, eps", [(0.0, 0.9),     # no sky in view: the radiative term is air's
                                        (1.0, 0.0)])    # eps = 0: h_r = 0, convection alone
def test_without_a_sky_term_the_balance_is_the_air_temperature(f_sky, eps):
    e = _entry(air_c=12.5, sky_c=-40.0, f_sky=f_sky, eps=eps, t_self_c=30.0, h_c=7.0)
    assert env_balance_c(e) == pytest.approx(12.5, abs=1e-9)


@pytest.mark.parametrize("where,key", [
    ("inputs", "air_c"), ("inputs", "sky_c"), ("inputs", "f_sky"), ("inputs", "eps"),
    ("inputs", "t_self_c"), ("provenance", "h_c_w_per_m2k"),
])
def test_a_null_input_gives_none(where, key):
    """The server writes a non-finite number as JSON null (schema 2026-11-01.1: get_thermal_inputs'
    numbers are number-or-null, because it reports bad inputs). A null is not a number to
    balance: the function returns None rather than raise a TypeError on the arithmetic."""
    e = _entry(air_c=26.85, sky_c=6.85, f_sky=1.0, eps=1.0, t_self_c=26.85, h_c=10.0)
    e[where][key] = None
    assert env_balance_c(e) is None
