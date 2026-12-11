#!/usr/bin/env python3
"""diurnal_reference_curves.py — published diurnal surface-temperature anchors.
Data module for verify_tier1_diurnal.py; the full
research record with per-source context is
docs/references/RESEARCH_diurnal_surface_curves.md in the thermal host project.

ANCHOR PROVENANCE (per source; extraction methods: (b) explicit in text,
(c) figure-read with stated precision, (d) open data fetched + processed by the
committed script surfrad_skin_temp.py):

[LI2013]   Li, Harvey, Holland & Kayhanian 2013, Environ. Res. Lett. 8 015023
           (open access, doi:10.1088/1748-9326/8/1/015023). Dense-graded asphalt,
           albedo 0.09, Davis CA, 9 Jul 2012, contact thermocouple AT the
           surface; air at 2 m. Method (c): figure 7 read +/-2 C (+/-3 evening),
           timing +/-0.5-1 h; the 15:00 peak is text-explicit (b). Local solar
           noon ~= 13.17 PDT.
           Trust: purpose-built pavement-thermal experiment, open sky.
           Wrong if: aged asphalt (albedo 0.15-0.2 -> cooler peak); contact vs
           radiometric skin ~1-2 C.

[FPK2023]  NOAA SURFRAD Fort Peck MT, 14 Aug 2023 (grassland; semi-arid,
           senescent prairie). File:
           https://gml.noaa.gov/aftp/data/radiation/surfrad/Fort_Peck_MT/2023/fpk23226.dat
           Method (d): skin T from radiometric closure with EPS=0.98 assumed
           (eps=1.00 -> -0.5 C at peak; 0.95 -> +0.9 C); air at 10 m (NOT 2 m);
           hours local mean solar. Hours 17-23 cloud-contaminated (excluded from
           any assertion window).
           Trust: the standard satellite-LST ground-truth network (Augustine et
           al. 2000, BAMS 81:2341; Liu et al. 2022, Remote Sens. 14:2863).
           Wrong if: irrigated lush lawn; eps != 0.98.

[DRA2023]  NOAA SURFRAD Desert Rock NV, 12 Jul 2023 (bare gravelly desert soil,
           fully clear). File:
           https://gml.noaa.gov/aftp/data/radiation/surfrad/Desert_Rock_NV/2023/dra23193.dat
           Method (d) as above. Desert broadband eps < 0.98 in truth -> daytime
           values ~1-1.5 C low here. Hyper-arid; a moist temperate bare field
           peaks lower / tracks air closer at night.

[HENDEL15] Hendel et al. 2015 (arXiv:1412.2165, Urban Climate): Paris street
           CANYON asphalt — band checks only (amplitude 27-30 C; pre-dawn +5-6 C
           above min air). NEVER use for open-sky shape/lag (shading-driven).

[LTPP]     Yavuzturk & Ksaibati 2002, report MPC-02-136 (LTPP Seasonal
           Monitoring): in-service asphalt annual surface max 53.6 C (AL) /
           51.1 C (VA) — the aged-albedo band.

Tables: {local_hour: (surface_C, air_C)}. Air heights differ across sources
(2 m / 10 m) — surface-minus-air gaps are not height-consistent to ~1-2 C.
"""

# [LI2013] method (c) +/-2 C (evening +/-3), (b) for the 15:00 peak.
ASPHALT_DAVIS = {
    0: (26.0, 17.5), 2: (23.5, 15.0), 4: (21.5, 13.5), 5: (21.0, 13.5),
    6: (22.0, 14.5), 8: (33.0, 19.0), 10: (47.0, 25.0), 12: (57.0, 30.0),
    14: (63.5, 33.5), 15: (64.0, 34.5), 16: (62.0, 35.0), 18: (53.0, 32.5),
    20: (40.0, 27.0), 22: (31.0, 23.0),
}
ASPHALT_SOLAR_NOON_H = 13.17     # Davis, 9 Jul 2012 (PDT)
ASPHALT_DAYLIGHT_H = 14.8

# [FPK2023] method (d); hours 17-23 cloud-contaminated (kept for completeness,
# excluded from assertion windows).
GRASS_FORTPECK = {
    0: (10.2, 11.2), 1: (9.7, 11.2), 2: (9.0, 10.4), 3: (8.1, 9.9),
    4: (7.4, 9.6), 5: (9.1, 9.6), 6: (13.2, 11.9), 7: (18.6, 15.2),
    8: (27.5, 22.5), 9: (33.4, 25.2), 10: (37.5, 26.6), 11: (39.9, 27.6),
    12: (41.5, 28.2), 13: (41.7, 29.0), 14: (40.7, 29.8), 15: (38.2, 30.0),
    16: (34.9, 30.4), 17: (25.1, 23.4), 18: (21.6, 22.6), 19: (16.9, 20.7),
    20: (14.6, 18.5), 21: (13.1, 16.4), 22: (11.9, 14.7), 23: (11.3, 12.9),
}
GRASS_SOLAR_NOON_H = 12.0        # table already in local solar hours
GRASS_DAYLIGHT_H = 14.0
GRASS_CLOUDY_HOURS = set(range(17, 24))

# [DRA2023] method (d).
SOIL_DESERTROCK = {
    0: (26.6, 30.5), 2: (26.8, 30.3), 4: (26.3, 29.5), 5: (27.0, 29.6),
    6: (30.3, 30.1), 8: (38.7, 31.2), 10: (46.8, 32.7), 12: (52.6, 35.1),
    13: (52.6, 35.9), 14: (51.4, 36.4), 16: (45.8, 36.7), 18: (36.7, 36.0),
    20: (30.6, 33.1), 22: (28.4, 31.6),
}
SOIL_SOLAR_NOON_H = 12.0
SOIL_DAYLIGHT_H = 14.3

# ---------------------------------------------------------------------------
# Assertion bands — FIXED BEFORE the model first ran (soul rule: the checklist
# is authored before the scene). Each cites what supports it. Anything the
# literature supports only by cross-source synthesis is PRINTED, not asserted.
# ---------------------------------------------------------------------------
BAND_ASPHALT_LAG_H = (0.25, 3.5)          # [LI2013]: 1.5-2 h; generous, sign-fixed
BAND_LAG_ASPHALT_GT_GRASS = True          # [LI2013] vs [FPK2023]: ~1 h more lag
BAND_PREDAWN_ASPHALT_ABOVE_AIR_MIN_C = 1.0   # [LI2013] +7-8, [HENDEL15] +5-6; assert >= +1
BAND_PREDAWN_GRASS_BELOW_AIR = True       # [FPK2023]: -1.5..-2.2 C (sign only)
BAND_AMPLITUDE_RATIO = (0.5, 1.6)         # model/measured, per material at its own site
BAND_SURF_AMP_GT_AIR_AMP = True           # all three sources
BAND_AFTERNOON_GAP_ORDER = ("asphalt", "soil", "grass")   # surface-minus-air ordering,
                                          # the portable anchor (all three sources)
PREDAWN_WINDOW_H = (3, 5)
AFTERNOON_WINDOW_H = (13, 16)
