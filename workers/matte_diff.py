"""matte-diff: add what differs from an empty plate to a person matte.

Pixels that differ from a clean background plate are kept when they touch the existing matte, so
objects the person model misses (a prop, a box on the head) join the matte while distant noise does not.
"""

from __future__ import annotations

import argparse
import os
from collections.abc import Sequence
from typing import Any

from _common import (
    Frame,
    Output,
    Progress,
    VideoWriter,
    WorkerError,
    add_force,
    finish,
    make_parser,
    need,
    open_capture,
    parse_args,
    positive_int,
    probe_video,
    require_file,
    run_worker,
    say,
    warn,
)

IMAGE_EXTS = {".png", ".jpg", ".jpeg", ".bmp", ".webp", ".tif", ".tiff"}


def build_parser() -> argparse.ArgumentParser:
    p = make_parser("matte-diff", "Join a difference key against an empty background plate to an existing person matte.")
    p.add_argument("input", metavar="IN", help="input video (the footage the matte belongs to)")
    p.add_argument("output", metavar="OUT", help="output matte video (gray)")
    p.add_argument("--matte", required=True, help="existing matte video for IN (for example from `matte`)")
    p.add_argument("--plate", required=True, help="empty background plate: an image, or a video (see --plate-time)")
    p.add_argument("--plate-time", type=float, default=0.0, help="time in seconds in the plate video (ignored for an image)")
    p.add_argument("--plate-frames", type=positive_int, default=5, help="frames averaged from a plate video")
    p.add_argument("--align", action="store_true", help="align the plate to the footage first (ORB features on the background + homography)")
    p.add_argument("--threshold", type=positive_int, default=34, help="colour difference (0-255) that counts as changed")
    p.add_argument("--crf", type=positive_int, default=14, help="x264 quality of the output (lower = better)")
    add_force(p)
    return p


def load_plate(cv2: Any, np: Any, path: str, t: float, count: int) -> Frame:
    if os.path.splitext(path)[1].lower() in IMAGE_EXTS:
        image = cv2.imread(path)
        if image is None:
            raise WorkerError(f"cannot read plate image: {path}")
        return image
    info = probe_video(path)
    cap = open_capture(cv2, path)
    cap.set(cv2.CAP_PROP_POS_FRAMES, int(t * info.fps))
    got = []
    for _ in range(count):
        ok, frame = cap.read()
        if not ok:
            break
        got.append(frame.astype(np.float32))
    cap.release()
    if not got:
        raise WorkerError(f"no frame at {t}s in the plate video")
    return np.mean(got, 0).astype(np.uint8)


def align_plate(cv2: Any, np: Any, plate: Frame, ref: Frame, ref_matte: Frame) -> Frame:
    """Warp the plate onto the footage using features that lie away from the person."""
    orb = cv2.ORB_create(4000)
    background = (cv2.dilate(ref_matte, np.ones((90, 90), np.uint8)) < 40).astype(np.uint8) * 255
    k1, d1 = orb.detectAndCompute(cv2.cvtColor(plate, cv2.COLOR_BGR2GRAY), None)
    k2, d2 = orb.detectAndCompute(cv2.cvtColor(ref, cv2.COLOR_BGR2GRAY), background)
    if d1 is None or d2 is None:
        raise WorkerError("alignment failed: no features found")
    matches = sorted(cv2.BFMatcher(cv2.NORM_HAMMING, crossCheck=True).match(d1, d2), key=lambda m: m.distance)[:600]
    if len(matches) < 12:
        raise WorkerError("alignment failed: too few matching features")
    src = np.float32([k1[m.queryIdx].pt for m in matches])
    dst = np.float32([k2[m.trainIdx].pt for m in matches])
    homography, inliers = cv2.findHomography(src, dst, cv2.RANSAC, 3.0)
    if homography is None:
        raise WorkerError("alignment failed: no homography")
    if int(inliers.sum()) < 20:
        warn(f"only {int(inliers.sum())} matching features: the plate may not show the same scene")
    say(f"align: {int(inliers.sum())} inliers, shift {homography[0, 2]:.1f},{homography[1, 2]:.1f} px")
    height, width = ref.shape[:2]
    return cv2.warpPerspective(plate, homography, (width, height), borderMode=cv2.BORDER_REPLICATE)


def main(argv: Sequence[str] | None = None) -> int:
    a = parse_args(build_parser(), argv)
    src = require_file(a.input)
    matte_path = require_file(a.matte, "matte")
    plate_path = require_file(a.plate, "plate")
    info = probe_video(src)
    out = Output(a.output, a.force)

    cv2 = need("cv2")
    np = need("numpy")
    plate = load_plate(cv2, np, plate_path, a.plate_time, a.plate_frames)
    cap = open_capture(cv2, src)
    mcap = open_capture(cv2, matte_path)

    ok, first = cap.read()
    ok2, first_matte = mcap.read()
    if not ok or not ok2:
        raise WorkerError("input or matte has no frames")
    height, width = first.shape[:2]
    if plate.shape[:2] != (height, width):
        warn(f"plate is {plate.shape[1]}x{plate.shape[0]}, scaling it to {width}x{height}")
        plate = cv2.resize(plate, (width, height), interpolation=cv2.INTER_AREA)
    if a.align:
        mid = max(0, info.frames // 2)
        cap.set(cv2.CAP_PROP_POS_FRAMES, mid)
        mcap.set(cv2.CAP_PROP_POS_FRAMES, mid)
        ok, ref = cap.read()
        ok2, ref_matte = mcap.read()
        if not ok or not ok2:
            raise WorkerError("cannot read the middle frame for alignment")
        ref_gray = cv2.resize(ref_matte[..., 0], (width, height)) if ref_matte.shape[:2] != (height, width) else ref_matte[..., 0]
        plate = align_plate(cv2, np, plate, ref, ref_gray)
        cap.set(cv2.CAP_PROP_POS_FRAMES, 0)
        mcap.set(cv2.CAP_PROP_POS_FRAMES, 0)
        ok, first = cap.read()
        ok2, first_matte = mcap.read()
    blurred_plate = cv2.GaussianBlur(plate, (0, 0), 2).astype(np.int16)
    k_open = np.ones((5, 5), np.uint8)
    k_close = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (15, 15))

    def process(frame: Frame, matte_frame: Frame) -> Frame:
        alpha = matte_frame[..., 0]
        if alpha.shape != (height, width):
            alpha = cv2.resize(alpha, (width, height))
        diff = np.abs(cv2.GaussianBlur(frame, (0, 0), 2).astype(np.int16) - blurred_plate).max(2)
        changed = cv2.morphologyEx((diff > a.threshold).astype(np.uint8) * 255, cv2.MORPH_OPEN, k_open)
        changed = cv2.morphologyEx(changed, cv2.MORPH_CLOSE, k_close)
        seed = (alpha > 128).astype(np.uint8)
        if seed.sum() > 500:  # keep only blobs that touch the person; fill their holes
            _, labels = cv2.connectedComponents(cv2.bitwise_or(changed, seed * 255))
            keep = np.unique(labels[seed > 0])
            joined = np.isin(labels, keep[keep > 0]).astype(np.uint8) * 255
            contours, _ = cv2.findContours(joined, cv2.RETR_EXTERNAL, cv2.CHAIN_APPROX_SIMPLE)
            joined[:] = 0
            cv2.drawContours(joined, contours, -1, 255, -1)
        else:
            joined = np.zeros_like(alpha)
        return np.maximum(cv2.GaussianBlur(joined, (0, 0), 1.5), alpha)

    writer = VideoWriter(out.part, info.fps, crf=a.crf, gop=10)
    progress = Progress(info.frames)
    done = 0
    with out:
        try:
            frame, matte_frame = first, first_matte
            while True:
                writer.write(process(frame, matte_frame))
                done += 1
                progress.update(done)
                ok, frame = cap.read()
                if not ok:
                    break
                ok2, matte_frame = mcap.read()
                if not ok2:
                    warn(f"the matte video ends at frame {done}, output stops there")
                    break
            writer.close()
        except BaseException:
            writer.abort()
            raise
    progress.finish()
    say(f"matte-diff: {done} frames")
    return finish(a.output)


if __name__ == "__main__":
    run_worker(main)
