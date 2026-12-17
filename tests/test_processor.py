"""Regression tests for tiled mask processing without loading an AI model."""

import unittest
from unittest.mock import patch

import numpy as np

from src.backend.processor import ImageProcessor


class ConstantEngine:
    def run(self, inputs):
        image = inputs["image"]
        return [np.ones_like(image)]


class ProcessorTests(unittest.TestCase):
    @patch("src.backend.processor.AIManager.get_lama", return_value=ConstantEngine())
    def test_large_mask_is_covered_without_changing_unmasked_pixels(self, _engine):
        image = np.zeros((24, 32, 4), dtype=np.uint8)
        image[:, :, 3] = 50
        mask = np.zeros(image.shape[:2], dtype=np.uint8)
        mask[2:22, 3:29] = 255
        progress = []
        result, history = ImageProcessor.run_clean_logic(image, mask, 8, progress.append)
        selected = mask > 127
        self.assertTrue(np.all(result[selected] == 255))
        np.testing.assert_array_equal(result[~selected], image[~selected])
        self.assertGreater(len(history), 1)
        self.assertEqual(progress[-1], 100)

    @patch("src.backend.processor.AIManager.get_lama", return_value=ConstantEngine())
    def test_low_opacity_mask_does_not_trigger_inference(self, _engine):
        image = np.zeros((8, 8, 3), dtype=np.uint8)
        mask = np.full((8, 8), 100, dtype=np.uint8)
        result, history = ImageProcessor.run_clean_logic(image, mask, 8)
        np.testing.assert_array_equal(result, image)
        self.assertEqual(history, [])


if __name__ == "__main__":
    unittest.main()
