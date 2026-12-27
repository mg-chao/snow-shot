"""Offscreen timing checks for animation_benchmark fixtures."""

import io
import unittest
from argparse import Namespace
from contextlib import redirect_stdout

from PIL import Image

from check_animation import check, paint


class AnimationTimingTests(unittest.TestCase):
    def check_gif(self, delays, slots, *, width=32, scene="idle", bar=True):
        # Give each frame a distinct marker in the overlay rows so Pillow
        # preserves the explicit delays independently of the timing model.
        images = []
        for index in range(len(delays)):
            image = Image.new("RGB", (width, 44), (40, 70, 100))
            image.paste((22, 119, 255), (0, 40, index, 44))
            images.append(image)
        stream = io.BytesIO()
        images[0].save(
            stream,
            format="GIF",
            save_all=True,
            append_images=images[1:],
            duration=delays,
            loop=0,
        )
        args = Namespace(scene=scene, width=width, height=44, frames=slots, fps=10, bar=bar)
        with redirect_stdout(io.StringIO()):
            check(stream, args)

    def test_corner_updates_are_sparse_after_a_scene_change(self):
        first, second, third = (paint("corners", 137, 71, i) for i in range(3))
        self.assertTrue((first == [40, 70, 100]).all())
        changed = (second != third).any(axis=2)
        self.assertEqual(changed.sum(), 2 * 14 * 14)
        self.assertTrue(changed[0, 0] and changed[-1, -1])
        self.assertTrue((second[0, 0] == third[-1, -1]).all())

    def test_sparse64_rotates_only_a_single_row_of_existing_colors(self):
        background, first, second = (paint("sparse64", 640, 360, i) for i in range(1, 4))
        colors = set(map(tuple, background[::8, ::8].reshape(-1, 3)))
        self.assertEqual(len(colors), 135)
        for old, new in [(background, first), (first, second)]:
            changed = (old != new).any(axis=2)
            self.assertEqual(changed.sum(), 64)
            self.assertTrue(changed[0, :64].all())
            row = set(map(tuple, new[0, :64]))
            self.assertEqual(len(row), 64)
            self.assertTrue(row <= colors)

    def test_idle_bar_holds_until_the_next_pixel_change(self):
        self.check_gif([200] * 31 + [100, 100], 64)

    def test_idle_bar_alternates_between_two_slots_and_one(self):
        self.check_gif([200, 100] * 16 + [100], 49)

    def test_idle_bar_preserves_rounding_at_pixel_boundaries(self):
        # At slot 29, (29 / 50) * 50 rounds just below 29 in the renderer.
        self.check_gif([100] * 28 + [200] + [100] * 21, 51, width=50)

    def test_idle_bar_rejects_shifted_boundary_at_the_correct_total_duration(self):
        with self.assertRaisesRegex(ValueError, "frame 1 starts"):
            self.check_gif([100, 300] + [200] * 29 + [100, 100], 64)

    def test_idle_bar_rejects_missing_change(self):
        with self.assertRaisesRegex(ValueError, "expected 33"):
            self.check_gif([200] * 32, 64)

    def test_short_and_single_slot_bars(self):
        self.check_gif([100] * 4, 4)
        self.check_gif([100], 1)

    def test_moving_background_still_requires_every_slot(self):
        with self.assertRaisesRegex(ValueError, "expected 64"):
            self.check_gif([200] * 31 + [100, 100], 64, scene="ui")

    def test_plain_idle_can_hold_one_frame(self):
        self.check_gif([6400], 64, bar=False)


if __name__ == "__main__":
    unittest.main()
