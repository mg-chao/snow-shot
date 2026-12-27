"""Decode the animation_benchmark fixtures with Pillow and compare displayed RGB."""

import argparse
import hashlib
import math
from pathlib import Path

import numpy as np
from PIL import Image


def paint(scene, width, height, index):
    """Reconstruct the uncompressed source without using the Rust renderer."""
    y, x = np.ogrid[:height, :width]
    if scene in ("corners", "sparse64") and index == 0:
        return np.full((height, width, 3), [40, 70, 100], dtype=np.uint8)
    if scene == "sparse64":
        colors = (x // 8 + y // 8 * 11) % 135
        if index >= 2:
            colors[0, :64] = 64 + (x[0, :64] + index) % 64
        channels = [colors % 6 * 40, colors // 6 % 5 * 48, colors // 30 * 60]
        return np.stack(channels, axis=-1).astype(np.uint8)
    if scene == "corners":
        rgb = np.empty((height, width, 3), dtype=np.uint8)
        rgb[:, :, 0] = (x // 8 % 8) * 32
        rgb[:, :, 1] = (y // 8 % 8) * 32
        rgb[:, :, 2] = 128
        rgb[:14, :14] = 255 * (index % 2)
        rgb[-14:, -14:] = 255 * (1 - index % 2)
        return rgb
    if scene == "gradient":
        channels = [x + y + index * 3, 2 * x + y // 2 + index * 5, x // 2 + 3 * y + index * 2]
        return np.stack(channels, axis=-1).astype(np.uint8)
    tile = ((x // 48 + y // 48) % 2) * 24
    rgb = np.stack([tile + 40, tile + 70, tile + 100], axis=-1).astype(np.uint8)
    left = index * 13 % (width // 2)
    if scene == "ui":
        rgb[height // 4 : 3 * height // 4, left : left + width // 4] = [220, 110, 40]
    if scene == "cursor":
        rgb[20:44, left : left + 16] = 255
    return rgb


def expected_frame_slots(args):
    """Map decoded frames to output slots, or return None for a plain still."""
    if args.scene != "idle":
        return range(args.frames)
    if not args.bar:
        # Direct encoding and MP4 replay can represent a still with different
        # numbers of holds. Only the endpoint is fixed.
        return None

    # Idle replay has one source picture. Keep the first slot of each filled
    # width, matching FinalizedTimeline::frame and progress_bar_width. Divide
    # before multiplying so floating-point rounding agrees at pixel boundaries.
    slots = []
    previous_width = None
    for slot in range(args.frames):
        progress = slot / (args.frames - 1) if args.frames > 1 else 1.0
        filled = math.floor(args.width * progress)
        if filled != previous_width:
            slots.append(slot)
            previous_width = filled
    return slots


def check(path, args):
    digest = hashlib.sha256()
    elapsed = 0.0
    weighted_error = 0.0
    peak = 0
    with Image.open(path) as image:
        if image.size != (args.width, args.height) or image.info.get("loop") != 0:
            raise ValueError(f"{path} has incorrect dimensions or loop count")
        slots = expected_frame_slots(args)
        if slots is not None and image.n_frames != len(slots):
            raise ValueError(f"{path} contains {image.n_frames} frames, expected {len(slots)}")
        for index in range(image.n_frames):
            image.seek(index)
            image.load()
            duration = image.info.get("duration", 0)
            if duration <= 0:
                raise ValueError(f"{path} frame {index} has no positive duration")
            slot = slots[index] if slots is not None else index
            if slots is not None:
                start_ms = slot * 1000 / args.fps
                if abs(elapsed - start_ms) > 10.01:
                    raise ValueError(
                        f"{path} frame {index} starts at {elapsed} ms, expected {start_ms:.3f} ms"
                    )
            rgba = np.asarray(image.convert("RGBA"))
            if rgba[:, :, 3].min() != 255:
                raise ValueError(f"{path} frame {index} lost opacity")
            digest.update(rgba.tobytes())
            expected = paint(args.scene, *image.size, slot)
            # The four-row overlay is intentionally absent from the reference.
            # Compare the full decoded hash separately for replay regressions.
            bottom = args.height - (4 if args.bar else 0)
            diff = np.subtract(rgba[:bottom, :, :3], expected[:bottom], dtype=np.int32)
            weighted_error += np.mean(diff**2) * duration
            peak = max(peak, int(np.abs(diff).max()))
            elapsed += duration
        if abs(elapsed - args.frames * 1000 / args.fps) > 10.01:
            raise ValueError(f"{path} ends at {elapsed} ms")
        psnr = 10 * math.log10(255**2 * elapsed / weighted_error) if weighted_error else math.inf
        print(f"{path} frames={image.n_frames} ms={elapsed:.3f} RGB_PSNR={psnr:.3f} "
              f"max_error={peak} RGBA_SHA256={digest.hexdigest()}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scene", choices=["ui", "cursor", "corners", "sparse64", "gradient", "idle"])
    for field in ("width", "height", "frames", "fps"):
        parser.add_argument(field, type=int)
    parser.add_argument("files", type=Path, nargs="+")
    parser.add_argument(
        "--bar",
        action="store_true",
        help="check progress-bar replay timing and exclude the bar from PSNR",
    )
    options = parser.parse_args()
    for filename in options.files:
        check(filename, options)
