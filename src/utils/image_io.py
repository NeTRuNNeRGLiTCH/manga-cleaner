"""Read and write RGB images using filesystem APIs on every platform."""

import os
import tempfile
from pathlib import Path

import cv2
import numpy as np


def read_rgb_image(path):
    """Decode an image as RGB or RGBA, returning None for invalid files."""
    try:
        data = Path(path).read_bytes()
        if not data:
            return None
        image = cv2.imdecode(np.frombuffer(data, dtype=np.uint8), cv2.IMREAD_UNCHANGED)
        if image is None:
            return None
        # The canvas and AI pipeline use 8-bit channels. Scale 16-bit PNGs
        # before passing them to Qt or the image processing code.
        if image.dtype == np.uint16:
            image = ((image.astype(np.uint32) + 128) // 257).astype(np.uint8)
        if image.dtype != np.uint8:
            return None
        if image.ndim == 2:
            return cv2.cvtColor(image, cv2.COLOR_GRAY2RGB)
        if image.shape[2] == 4:
            return cv2.cvtColor(image, cv2.COLOR_BGRA2RGBA)
        if image.shape[2] == 3:
            return cv2.cvtColor(image, cv2.COLOR_BGR2RGB)
        return None
    except (OSError, ValueError, cv2.error):
        return None


def write_rgb_image(path, image, params=()):
    """Encode RGB/RGBA and replace the destination only after a successful write."""
    destination = Path(path)
    extension = destination.suffix.lower()
    if extension in (".jpg", ".jpeg"):
        conversion = cv2.COLOR_RGBA2BGR if image.shape[2] == 4 else cv2.COLOR_RGB2BGR
    else:
        conversion = cv2.COLOR_RGBA2BGRA if image.shape[2] == 4 else cv2.COLOR_RGB2BGR
    try:
        encoded, buffer = cv2.imencode(extension, cv2.cvtColor(image, conversion), list(params))
    except cv2.error as exc:
        raise OSError(f"Could not encode image as {extension}: {exc}") from exc
    if not encoded:
        raise OSError(f"Could not encode image as {extension}")

    temporary_path = None
    try:
        with tempfile.NamedTemporaryFile(dir=destination.parent, delete=False) as temporary:
            temporary_path = temporary.name
            temporary.write(buffer.tobytes())
        os.replace(temporary_path, destination)
    finally:
        if temporary_path and os.path.exists(temporary_path):
            os.unlink(temporary_path)
