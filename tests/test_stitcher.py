"""Regression tests for stitching layout and output planning."""

import unittest

import numpy as np

from src.backend.stitcher import StitchEngine, StitcherPanel


class StitcherTests(unittest.TestCase):
    def test_scaled_heights_determine_parts(self):
        pages = [("a", 10, 5, 3), ("b", 10, 10, 4), ("c", 10, 10, 3)]
        self.assertEqual(StitchEngine.plan_parts(pages, 10, 25), [[("a", 20)], [("b", 10), ("c", 10)]])
        self.assertEqual(len(StitchEngine.plan_parts(pages, 10, 0)), 1)

    def test_align_adds_alpha_and_preserves_width(self):
        image = np.zeros((4, 5, 3), dtype=np.uint8)
        aligned = StitchEngine.align_image(image, 10, 4)
        self.assertEqual(aligned.shape, (8, 10, 4))
        self.assertTrue(np.all(aligned[:, :, 3] == 255))

    def test_default_name_reuses_only_free_names(self):
        panel = type("Panel", (), {"stitch_blocks": [{"name": "stitched_001"}, {"name": "stitched_003"}]})()
        self.assertEqual(StitcherPanel._next_default_block_name(panel), "stitched_002")


if __name__ == "__main__":
    unittest.main()
