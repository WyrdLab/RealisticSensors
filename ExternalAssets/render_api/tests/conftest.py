"""Installs a fake 'unreal' module so engine-side modules (keyframes.py) can be
IMPORTED by pure-Python tests. Engine behavior is NOT simulated: only pure
helpers are unit-tested here; live editor runs (tests/manual/) cover the rest.
The fake must be installed before any test imports keyframes.py — conftest.py
import order guarantees that."""
import sys
from unittest.mock import MagicMock

if 'unreal' not in sys.modules:
    sys.modules['unreal'] = MagicMock(name='unreal-fake')
