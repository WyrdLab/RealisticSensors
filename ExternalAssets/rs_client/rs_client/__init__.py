"""rs_client — Python client for the RealisticSensors HTTP+JSON-RPC API.

Layers (2026-07-07 restructure):
  - core:    RsClient transport + generic scene/sensor/recording RPCs.
  - thermal: rs.thermal.* domain ops + presets.
  - testing: general session helpers (wait for a world, open a map and prove the new world, a session's viewport).

``import rs_client`` loads the stdlib only (Phase 1 review 1.3-F03): no layer imports cv2 or numpy, so importing
the client neither costs their import time nor changes the caller's process. ``testing`` is a submodule, imported
by name (``from rs_client.testing import wait_for_world_ready``). The showcase-staircase harness (StageRunner) is
not here: it lives with the stages, in the testbed's ``stages/rs_stages`` (testbed plan 2.2a).
"""
from __future__ import annotations

# The one version: pyproject.toml reads it from here.
__version__ = "0.1.0"

from .core import (
    RsClient, RsError, RsApiError, RsTransportError, RsSchemaMismatch, RsPoseError, RsCaptureError, RsTargetLostError,
    RsExportsSkippedError,
    ActorHandle, SensorHandle, RefusedSensor, ActorNamesReport, actor_names_of, RecordingSession, RecordingStatus,
    ControllerHandle,
    Pose, MovementState, PayloadRef, CaptureRecord, CaptureResult, lerp_poses, ContextEntry,
    default_endpoint, wslpath_from_windows, method_timeout_s,
)
from .presets import HADRON_640, PRESETS
from .thermal import ThermalOps, RsThermalSolveError

__all__ = [
    "RsClient", "RsError", "RsApiError", "RsTransportError", "RsSchemaMismatch", "RsPoseError", "RsCaptureError", "RsTargetLostError",
    "RsExportsSkippedError",
    "ActorHandle", "SensorHandle", "RefusedSensor", "ActorNamesReport", "actor_names_of", "RecordingSession",
    "RecordingStatus", "ControllerHandle",
    "Pose", "MovementState", "PayloadRef", "CaptureRecord", "CaptureResult", "lerp_poses", "ContextEntry",
    "default_endpoint", "wslpath_from_windows", "method_timeout_s",
    "ThermalOps", "RsThermalSolveError", "HADRON_640", "PRESETS",
]
