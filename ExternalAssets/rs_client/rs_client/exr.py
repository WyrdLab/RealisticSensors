"""EXR reading for rs_client: the one function every capture EXR read goes through.

opencv-python-headless 5.0 is built without OpenEXR, so ``cv2.imread`` of a capture EXR fails on it.
Every EXR read in rs_client — the stage harness, the stage tests, the scripts — goes
through :func:`read_exr_channel`, on the ``OpenEXR`` package, as rsforge reads them (its
``common.capture_reader.load_exr_channel``): one named channel, as float32. cv2 stays for PNG.

Every RS capture EXR is RGBA FLOAT. cv2 returns it as BGRA, so ``img[..., 2]`` there is
``read_exr_channel(path, "R")`` here, bit for bit (``tests/test_exr_reader.py``, on frames of the recorded
goldens). The no-hit values pass through unchanged (testbed mind 19): depth saturates at 65504 cm, thermal is
NaN.

This module is not imported by ``import rs_client``; it loads numpy, and OpenEXR when installed.
"""
from __future__ import annotations

import os
from typing import Union

import numpy as np

try:
    import Imath
    import OpenEXR
except ImportError:   # the `sampling` extra; read_exr_channel says what is missing
    Imath = None
    OpenEXR = None


def read_exr_channel(path: Union[str, "os.PathLike[str]"], channel: str = "R") -> np.ndarray:
    """Read one channel of an EXR file as a 2-D float32 array.

    Parameters
    ----------
    path : Union[str, os.PathLike[str]]
        The EXR file.
    channel : str
        The channel name, as the file names it. Default ``"R"``: °C in every thermal EXR, centimetres of
        planar optical-z in a depth EXR.

    Returns
    -------
    np.ndarray
        ``(height, width)`` float32 of the data window, in the file's own units, writable (a copy, as
        cv2 returns). A HALF channel is widened to float32, as cv2 widens it.

    Raises
    ------
    RuntimeError
        If the OpenEXR package is not installed.
    OSError
        If the file cannot be opened or read, or is incomplete: missing, empty, not an EXR, or still
        being written by the exporter. A caller that reads a file the exporter may still be writing
        retries on this.
    ValueError
        If the file has no channel ``channel``.
    """
    if OpenEXR is None:
        raise RuntimeError("reading an EXR needs the OpenEXR package: pip install OpenEXR "
                           "(rs_client's `sampling` extra)")
    exr = OpenEXR.InputFile(os.fspath(path))
    try:
        if not exr.isComplete():
            raise OSError(f"{os.fspath(path)} is incomplete (still being written?)")
        header = exr.header()
        if channel not in header["channels"]:
            raise ValueError(f"{os.fspath(path)} has no channel {channel!r}; "
                             f"it has {sorted(header['channels'])}")
        dw = header["dataWindow"]
        width = dw.max.x - dw.min.x + 1
        height = dw.max.y - dw.min.y + 1
        buf = exr.channel(channel, Imath.PixelType(Imath.PixelType.FLOAT))
    finally:
        exr.close()
    return np.frombuffer(buf, dtype=np.float32).reshape(height, width).copy()
