"""pose: COCO-17 body keypoints of the main person in a video (torchvision Keypoint R-CNN).

Writes an .npz with kp [n,17,3] (x, y, score), box [n,5] (x1, y1, x2, y2, score), step, fps,
frames, width, height. Row i describes video frame i*step; frames without a person are zeros.
"""

from __future__ import annotations

import argparse
from collections.abc import Sequence

from _common import (
    Output,
    Progress,
    add_check,
    add_device,
    add_force,
    add_vram,
    cap_vram,
    finish,
    make_parser,
    need,
    open_capture,
    parse_args,
    pick_device,
    positive_int,
    probe_video,
    report_model,
    require_file,
    resolve_torchvision_weights,
    run_worker,
    say,
)

ENV_WEIGHTS = "CUTROOM_KEYPOINT_WEIGHTS"
CACHE_NAME = "keypointrcnn_resnet50_fpn_coco-fc266e95.pth"


def build_parser() -> argparse.ArgumentParser:
    p = make_parser("pose", "Body keypoints (COCO-17) per video frame with torchvision Keypoint R-CNN, saved as .npz.")
    p.add_argument("input", metavar="IN", help="input video")
    p.add_argument("output", metavar="OUT", help="output .npz file")
    p.add_argument(
        "--model",
        help=f"Keypoint R-CNN weights (.pth state dict); default: ${ENV_WEIGHTS}, then the torch cache ({CACHE_NAME})",
    )
    p.add_argument("--step", type=positive_int, default=3, help="analyse every Nth frame")
    p.add_argument("--min-score", type=float, default=0.5, help="detections below this score count as no person")
    p.add_argument("--min-size", type=positive_int, default=640, help="model input short side")
    p.add_argument("--max-size", type=positive_int, default=960, help="model input long side")
    add_device(p)
    add_vram(p, 0.25)
    add_force(p)
    add_check(p)
    return p


def main(argv: Sequence[str] | None = None) -> int:
    a = parse_args(build_parser(), argv)
    weights = resolve_torchvision_weights(a.model, ENV_WEIGHTS, CACHE_NAME, "Keypoint R-CNN weights")
    if a.check:
        report_model("Keypoint R-CNN weights", weights)
        say(f"would load torchvision keypointrcnn_resnet50_fpn on {a.device}, VRAM ceiling {a.vram_fraction}")
        return finish("check")
    src = require_file(a.input)
    info = probe_video(src)
    out = Output(a.output, a.force)

    torch = need("torch")
    cv2 = need("cv2")
    np = need("numpy")
    det = need("torchvision.models.detection")
    device = pick_device(torch, a.device)
    cap_vram(torch, a.vram_fraction, device)
    model = det.keypointrcnn_resnet50_fpn(
        weights=None, weights_backbone=None, min_size=a.min_size, max_size=a.max_size
    )
    model.load_state_dict(torch.load(weights, map_location="cpu", weights_only=True))
    model = model.to(device).eval()

    cap = open_capture(cv2, src)
    progress = Progress(info.frames)
    keypoints: list[object] = []
    boxes: list[object] = []
    index = 0
    with out:
        with torch.no_grad():
            while True:
                ok, frame = cap.read()
                if not ok:
                    break
                if index % a.step == 0:
                    x = torch.from_numpy(cv2.cvtColor(frame, cv2.COLOR_BGR2RGB)).to(device).permute(2, 0, 1).float() / 255
                    res = model([x])[0]
                    if len(res["scores"]) and float(res["scores"][0]) > a.min_score:
                        kp = res["keypoints"][0].cpu().numpy()
                        kp[:, 2] = res["keypoints_scores"][0].cpu().numpy()
                        keypoints.append(kp)
                        boxes.append(np.r_[res["boxes"][0].cpu().numpy(), float(res["scores"][0])])
                    else:
                        keypoints.append(np.zeros((17, 3), np.float32))
                        boxes.append(np.zeros(5, np.float32))
                index += 1
                progress.update(index)
        with open(out.part, "wb") as handle:
            np.savez_compressed(
                handle,
                kp=np.array(keypoints, np.float32),
                box=np.array(boxes, np.float32),
                step=a.step,
                fps=info.fps,
                frames=index,
                width=info.width,
                height=info.height,
            )
    progress.finish()
    say(f"pose: {len(keypoints)} samples from {index} frames")
    return finish(a.output)


if __name__ == "__main__":
    run_worker(main)
