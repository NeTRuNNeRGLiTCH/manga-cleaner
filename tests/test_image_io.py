"""Regression tests for image I/O and safe output replacement."""

import tempfile
import unittest
from pathlib import Path

import cv2
import numpy as np

from src.utils.image_io import read_rgb_image, write_rgb_image


class ImageIOTests(unittest.TestCase):
    def test_unicode_png_preserves_rgba(self):
        image = np.array([[[255, 0, 25, 128], [0, 120, 255, 255]]], dtype=np.uint8)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "漫画_한글_á.png"
            write_rgb_image(path, image)
            np.testing.assert_array_equal(read_rgb_image(path), image)

    def test_jpeg_drops_alpha(self):
        image = np.full((8, 8, 4), 128, dtype=np.uint8)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "é.jpg"
            write_rgb_image(path, image)
            self.assertEqual(read_rgb_image(path).shape, (8, 8, 3))

    def test_invalid_input_and_failed_write(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "broken.png"
            path.write_bytes(b"invalid")
            self.assertIsNone(read_rgb_image(path))
            self.assertIsNone(read_rgb_image(Path(directory) / "missing.png"))
            with self.assertRaises(OSError):
                write_rgb_image(Path(directory) / "broken.unsupported", np.zeros((2, 2, 3), dtype=np.uint8))
            self.assertEqual(path.read_bytes(), b"invalid")

    def test_16bit_grayscale_is_scaled_to_rgb(self):
        image = np.array([[0, 32768, 65535]], dtype=np.uint16)
        ok, encoded = cv2.imencode(".png", image)
        self.assertTrue(ok)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "gray.png"
            path.write_bytes(encoded.tobytes())
            decoded = read_rgb_image(path)
            self.assertEqual(decoded.shape, (1, 3, 3))
            np.testing.assert_array_equal(decoded[0, :, 0], [0, 128, 255])


if __name__ == "__main__":
    unittest.main()
