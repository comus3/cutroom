"""hands: hand and finger landmarks per video frame (MediaPipe HandLandmarker, CPU).

Writes an .npz with lm [frames,2,21,3] (x and y in pixels of the input video, z as MediaPipe gives it),
ok [frames,2] (bool) plus fps, width and height. Slot 0 is the hand on the left half of the picture,
slot 1 the hand on the right half.
"""

from __future__ import annotations

import argparse
from collections.abc import Sequence
from typing import Any

from _common import (
    Output,
    Progress,
    add_check,
    add_force,
    finish,
    make_parser,
    need,
    open_capture,
    parse_args,
    positive_int,
    probe_video,
    report_model,
    require_file,
    resolve_model,
    run_worker,
    say,
)

ENV_MODEL = "CUTROOM_HAND_LANDMARKER"


def build_parser() -> argparse.ArgumentParser:
    p = make_parser("hands", "Hand landmarks (21 points per hand, up to 2 hands) per video frame with MediaPipe, saved as .npz.")
    p.add_argument("input", metavar="IN", help="input video")
    p.add_argument("output", metavar="OUT", help="output .npz file")
    p.add_argument("--model", help=f"hand_landmarker.task file; default: ${ENV_MODEL}")
    p.add_argument("--confidence", type=float, default=0.35, help="minimum detection, presence and tracking confidence")
    p.add_argument("--max-height", type=positive_int, default=1920, help="frames taller than this are shrunk before detection")
    add_force(p)
    add_check(p)
    return p


def main(argv: Sequence[str] | None = None) -> int:
    a = parse_args(build_parser(), argv)
    model = resolve_model(a.model, ENV_MODEL, "hand landmarker model")
    if a.check:
        report_model("hand landmarker model", model)
        say("would run MediaPipe HandLandmarker on the CPU (VIDEO mode, 2 hands)")
        return finish("check")
    src = require_file(a.input)
    info = probe_video(src)
    out = Output(a.output, a.force)

    cv2 = need("cv2")
    np = need("numpy")
    mp = need("mediapipe")
    vision = need("mediapipe.tasks.python.vision")
    base = need("mediapipe.tasks.python.core.base_options")
    options = vision.HandLandmarkerOptions(
        base_options=base.BaseOptions(model_asset_path=model, delegate=base.BaseOptions.Delegate.CPU),
        running_mode=vision.RunningMode.VIDEO,
        num_hands=2,
        min_hand_detection_confidence=a.confidence,
        min_hand_presence_confidence=a.confidence,
        min_tracking_confidence=a.confidence,
    )
    detector = vision.HandLandmarker.create_from_options(options)
    cap = open_capture(cv2, src)
    progress = Progress(info.frames)
    landmarks: list[object] = []
    present: list[Any] = []
    index = 0
    with out:
        try:
            while True:
                ok, frame = cap.read()
                if not ok:
                    break
                height, width = frame.shape[:2]
                small = frame
                if height > a.max_height:
                    k = a.max_height / height
                    small = cv2.resize(frame, None, fx=k, fy=k, interpolation=cv2.INTER_AREA)
                image = mp.Image(
                    image_format=mp.ImageFormat.SRGB,
                    data=np.ascontiguousarray(cv2.cvtColor(small, cv2.COLOR_BGR2RGB)),
                )
                result = detector.detect_for_video(image, int(index / info.fps * 1000))
                found = [
                    np.array([[p.x * width, p.y * height, p.z] for p in hand], np.float32)
                    for hand in result.hand_landmarks
                ]
                found.sort(key=lambda h: float(h[:, 0].mean()))
                lm = np.zeros((2, 21, 3), np.float32)
                flags = np.zeros(2, bool)
                if len(found) == 1:
                    slot = 0 if float(found[0][:, 0].mean()) < width / 2 else 1
                    lm[slot] = found[0]
                    flags[slot] = True
                elif len(found) >= 2:
                    lm[0], lm[1] = found[0], found[-1]
                    flags[:] = True
                landmarks.append(lm)
                present.append(flags)
                index += 1
                progress.update(index)
        finally:
            detector.close()
        with open(out.part, "wb") as handle:
            np.savez_compressed(
                handle,
                lm=np.array(landmarks, np.float32).reshape(index, 2, 21, 3),
                ok=np.array(present, bool).reshape(index, 2),
                fps=info.fps,
                width=info.width,
                height=info.height,
            )
    progress.finish()
    both = sum(1 for f in present if bool(f.all()))
    say(f"hands: {index} frames, both hands in {both}")
    return finish(a.output)


if __name__ == "__main__":
    run_worker(main)
