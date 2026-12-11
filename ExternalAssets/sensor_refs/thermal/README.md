# sensor_refs/thermal — engine-free reference models pinning the thermal C++/Content math

Moved verbatim from the retired original thermal repo's `scripts/` (2026-07-10, the extraction plan's
slice 2). Each is a self-contained offline model of math that ships in this plugin; run it
before touching the code it mirrors. **All five re-run green from this directory on the
move date** (python3 + numpy; the .cpp via `g++ -std=c++17 -O2`).

| file | mirrors | run |
|---|---|---|
| `verify_inband_planck.py` | Widger-Woodall in-band Planck integral behind the R-band rung (`ThermalRadiancePipeline.h`) | `python3 verify_inband_planck.py` |
| `verify_hadron640.py` | Hadron-640 detector preset knob values, anchored to the published datasheet (provenance in-file) | `python3 verify_hadron640.py` |
| `verify_sun_math.py` | BP_ThermalSun day-arc math (reproduces the 2026-05-22 bug AND proves the fix) | `python3 verify_sun_math.py` |
| `verify_detector_pattern.cpp` | VERBATIM copy of `FThermalDetectorStack` PatternHash / PatternUniform01 + dead-pixel threshold — pins the fixed-pattern contract cross-language | `g++ -std=c++17 -O2 verify_detector_pattern.cpp -o /tmp/vdp && /tmp/vdp` |

`verify_car_apparent_t.py` (apparent-T per slot, R-grey rung, for stage S13's car) moved to the testbed's
`stages/scripts/` with the stages (testbed plan 2.2a).

The in-UE halves that close these loops are stage S12's slices
(the testbed's `stages/S12_Radiometry/test.py`: band, MTF, FPN, NETD, dead pixels) and
`stages/scripts/verify_detector_smoke.py` (both moved to the testbed with the stages, testbed plan 2.2a).
