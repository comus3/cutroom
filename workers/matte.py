"""matte: person matte of a video with torchvision DeepLabV3 (fast and rough on purpose).

Writes a gray video (white = person) the same size and frame rate as the input.
"""

from __future__ import annotations

import argparse
import os
from collections.abc import Sequence

from _common import (
    Output,
    Progress,
    VideoWriter,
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
    read_frames,
    report_model,
    require_file,
    resolve_torchvision_weights,
    run_worker,
    say,
)

ENV_WEIGHTS = "CUTROOM_DEEPLAB_WEIGHTS"
CACHE_NAME = "deeplabv3_resnet101_coco-586e9e4e.pth"
PERSON_CLASS = 15  # Pascal VOC label set used by the torchvision weights


def build_parser() -> argparse.ArgumentParser:
    p = make_parser("matte", "Person matte of a video with torchvision DeepLabV3. Output is a gray video.")
    p.add_argument("input", metavar="IN", help="input video")
    p.add_argument("output", metavar="OUT", help="output matte video (gray, white = person)")
    p.add_argument(
        "--model",
        help=f"DeepLabV3-ResNet101 weights (.pth state dict); default: ${ENV_WEIGHTS}, then the torch cache ({CACHE_NAME})",
    )
    p.add_argument("--batch", type=positive_int, default=4, help="frames per model call")
    p.add_argument(
        "--max-side",
        type=positive_int,
        default=1280,
        help="longest side the model sees; larger frames are shrunk for inference and the matte is scaled back",
    )
    p.add_argument("--blur", type=float, default=1.2, help="Gaussian blur sigma on the matte, 0 = none")
    p.add_argument("--crf", type=positive_int, default=14, help="x264 quality of the output (lower = better)")
    add_device(p)
    add_vram(p, 0.25)
    add_force(p)
    add_check(p)
    return p


def main(argv: Sequence[str] | None = None) -> int:
    a = parse_args(build_parser(), argv)
    weights = resolve_torchvision_weights(a.model, ENV_WEIGHTS, CACHE_NAME, "DeepLabV3 weights")
    if a.check:
        report_model("DeepLabV3-ResNet101 weights", weights)
        say(f"would load torchvision deeplabv3_resnet101 on {a.device}, VRAM ceiling {a.vram_fraction}")
        return finish("check")
    src = require_file(a.input)
    info = probe_video(src)
    out = Output(a.output, a.force)

    torch = need("torch")
    cv2 = need("cv2")
    np = need("numpy")
    seg = need("torchvision.models.segmentation")
    device = pick_device(torch, a.device)
    cap_vram(torch, a.vram_fraction, device)
    half = device == "cuda"

    model = seg.deeplabv3_resnet101(weights=None, weights_backbone=None, num_classes=21, aux_loss=True)
    model.load_state_dict(torch.load(weights, map_location="cpu", weights_only=True))
    model = model.to(device).eval()
    dtype = torch.float16 if half else torch.float32
    model = model.to(dtype)
    mean = torch.tensor([0.485, 0.456, 0.406], device=device, dtype=dtype).view(1, 3, 1, 1)
    std = torch.tensor([0.229, 0.224, 0.225], device=device, dtype=dtype).view(1, 3, 1, 1)

    cap = open_capture(cv2, src)
    writer = VideoWriter(out.part, info.fps, crf=a.crf, gop=10)
    progress = Progress(info.frames)
    done = 0
    with out:
        try:
            with torch.no_grad():
                for frames in read_frames(cap, a.batch):
                    height, width = frames[0].shape[:2]
                    scale = min(1.0, a.max_side / max(height, width))
                    size = (max(8, int(width * scale)), max(8, int(height * scale)))
                    rgb = [
                        cv2.cvtColor(cv2.resize(f, size, interpolation=cv2.INTER_AREA) if scale < 1.0 else f, cv2.COLOR_BGR2RGB)
                        for f in frames
                    ]
                    x = torch.from_numpy(np.stack(rgb)).to(device).permute(0, 3, 1, 2).to(dtype) / 255
                    prob = model((x - mean) / std)["out"].float().softmax(1)[:, PERSON_CLASS]
                    alpha = (prob.clamp(0, 1) * 255).byte().cpu().numpy()
                    for m in alpha:
                        if scale < 1.0:
                            m = cv2.resize(m, (width, height), interpolation=cv2.INTER_LINEAR)
                        if a.blur > 0:
                            m = cv2.GaussianBlur(m, (0, 0), a.blur)
                        writer.write(m)
                        done += 1
                    progress.update(done)
            writer.close()
        except BaseException:
            writer.abort()
            raise
    progress.finish()
    say(f"matte: {done} frames, {os.path.basename(a.output)}")
    return finish(a.output)


if __name__ == "__main__":
    run_worker(main)
