"""inpaint: re-generate a region of a video with a Stable Diffusion inpainting model.

The region is a rectangle (--region) or a mask (--mask: an image, or a video with one mask frame per
video frame). Each frame is cropped around the region, inpainted from --prompt, and pasted back with
a feathered edge. The previous result is blended in so the generated detail holds together over time.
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
    resolve_model,
    run_worker,
    say,
)

ENV_MODEL = "CUTROOM_INPAINT_MODEL"
VIDEO_EXTS = {".mp4", ".mov", ".mkv", ".webm", ".avi", ".m4v"}


def parse_region(text: str) -> tuple[int, int, int, int]:
    parts = text.replace(" ", "").split(",")
    try:
        x, y, w, h = (int(float(v)) for v in parts)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("expected X,Y,W,H in pixels") from exc
    if len(parts) != 4 or w < 8 or h < 8 or x < 0 or y < 0:
        raise argparse.ArgumentTypeError("expected X,Y,W,H in pixels, W and H at least 8, X and Y not negative")
    return x, y, w, h


def unit_float(text: str) -> float:
    try:
        value = float(text)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"not a number: {text!r}") from exc
    if not 0.0 <= value <= 1.0:
        raise argparse.ArgumentTypeError("must be between 0 and 1")
    return value


def build_parser() -> argparse.ArgumentParser:
    p = make_parser("inpaint", "Re-generate a rectangle or mask of a video frame by frame with Stable Diffusion inpainting, blended over time.")
    p.add_argument("input", metavar="IN", help="input video")
    p.add_argument("output", metavar="OUT", help="output video (audio kept)")
    p.add_argument("--model", help=f"Stable Diffusion 1.x inpainting checkpoint (.safetensors single file); default: ${ENV_MODEL}")
    p.add_argument("--prompt", default="", help="what the region should become")
    p.add_argument("--negative", default="", help="what to avoid")
    p.add_argument("--region", type=parse_region, help="rectangle to re-generate as X,Y,W,H in pixels (use this or --mask)")
    p.add_argument("--mask", help="mask image, or mask video with one frame per video frame (white = re-generate)")
    p.add_argument("--strength", type=unit_float, default=0.74, help="how far the model may move away from the original (0-1)")
    p.add_argument("--steps", type=positive_int, default=22, help="denoising steps")
    p.add_argument("--cfg", type=float, default=8.5, help="guidance scale")
    p.add_argument("--seed", type=int, default=7, help="random seed (the same for every frame, which keeps frames alike)")
    p.add_argument("--size", type=positive_int, default=512, help="square size the crop is generated at, multiple of 8")
    p.add_argument("--margin", type=float, default=0.25, help="context added around the region, as a fraction of its size")
    p.add_argument("--dilate", type=positive_int, default=27, help="grow the mask by this many pixels (odd kernel size)")
    p.add_argument("--feather", type=float, default=6.0, help="blur sigma of the paste-back edge in pixels")
    p.add_argument("--temporal", type=unit_float, default=0.45, help="weight of the previous frame's result in the new one (0 = none)")
    p.add_argument("--start", type=float, default=0.0, help="first second to change (earlier frames are copied)")
    p.add_argument("--end", type=float, default=0.0, help="last second to change, 0 = to the end")
    p.add_argument("--crf", type=positive_int, default=16, help="x264 quality of the output (lower = better)")
    add_device(p)
    add_vram(p, 0.45)
    add_force(p)
    add_check(p)
    return p


def mask_source(cv2: Any, path: str, width: int, height: int) -> tuple[Frame | None, Any]:
    """(static mask, None) for an image or (None, capture) for a mask video."""
    if os.path.splitext(path)[1].lower() in VIDEO_EXTS:
        return None, open_capture(cv2, path)
    image = cv2.imread(path, cv2.IMREAD_GRAYSCALE)
    if image is None:
        raise WorkerError(f"cannot read mask image: {path}")
    return cv2.resize(image, (width, height), interpolation=cv2.INTER_NEAREST), None


def main(argv: Sequence[str] | None = None) -> int:
    a = parse_args(build_parser(), argv)
    model_path = resolve_model(a.model, ENV_MODEL, "inpainting checkpoint")
    if a.check:
        report_model("inpainting checkpoint", model_path)
        say(f"would load StableDiffusionInpaintPipeline (fp16) on {a.device}, VRAM ceiling {a.vram_fraction}")
        return finish("check")
    src = require_file(a.input)
    if (a.region is None) == (a.mask is None):
        raise WorkerError("give exactly one of --region and --mask")
    if a.mask:
        require_file(a.mask, "mask")
    if a.size % 8:
        raise WorkerError("--size must be a multiple of 8")
    if a.margin < 0 or a.feather < 0:
        raise WorkerError("--margin and --feather must not be negative")
    if not a.prompt:
        raise WorkerError("--prompt is required")
    info = probe_video(src)
    out = Output(a.output, a.force)

    torch = need("torch")
    cv2 = need("cv2")
    np = need("numpy")
    diffusers = need("diffusers")
    pil = need("PIL.Image")
    device = pick_device(torch, a.device)
    cap_vram(torch, a.vram_fraction, device)
    dtype = torch.float16 if device == "cuda" else torch.float32
    pipe = diffusers.StableDiffusionInpaintPipeline.from_single_file(model_path, torch_dtype=dtype, safety_checker=None).to(device)
    pipe.set_progress_bar_config(disable=True)

    cap = open_capture(cv2, src)
    static_mask: Frame | None = None
    mask_cap: Any = None
    if a.region is not None:
        static_mask = np.zeros((info.height, info.width), np.uint8)
        x, y, w, h = a.region
        static_mask[y : y + h, x : x + w] = 255
    else:
        static_mask, mask_cap = mask_source(cv2, a.mask, info.width, info.height)
    kernel = np.ones((a.dilate, a.dilate), np.uint8)
    first_frame = int(a.start * info.fps)
    last_frame = int(a.end * info.fps) if a.end > 0 else 10**12

    writer = VideoWriter(out.part, info.fps, audio_from=src if info.has_audio else None, crf=a.crf)
    progress = Progress(info.frames)
    previous: Frame | None = None
    box_smooth: Frame | None = None
    done = changed = 0
    with out:
        try:
            while True:
                ok, frame = cap.read()
                if not ok:
                    break
                height, width = frame.shape[:2]
                mask: Frame | None = static_mask
                if mask_cap is not None:
                    got, mframe = mask_cap.read()
                    mask = (mframe[..., 0] if got else None)
                if mask is not None and mask.shape != (height, width):
                    mask = cv2.resize(mask, (width, height), interpolation=cv2.INTER_NEAREST)
                active = first_frame <= done <= last_frame and mask is not None and bool((mask > 127).any())
                if not active:
                    previous = None
                    writer.write(frame)
                    done += 1
                    progress.update(done)
                    continue
                assert mask is not None
                grown = cv2.dilate((mask > 127).astype(np.uint8) * 255, kernel)
                ys, xs = np.nonzero(grown)
                x0, x1, y0, y1 = float(xs.min()), float(xs.max()) + 1, float(ys.min()), float(ys.max()) + 1
                cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
                half = max(x1 - x0, y1 - y0) / 2 * (1 + 2 * a.margin)
                box = np.array([cx - half, cy - half, cx + half, cy + half])
                box_smooth = box if box_smooth is None else box_smooth * 0.8 + box * 0.2  # the crop follows smoothly
                bx0, by0 = max(0, int(box_smooth[0])), max(0, int(box_smooth[1]))
                bx1, by1 = min(width, int(box_smooth[2])), min(height, int(box_smooth[3]))
                if bx1 - bx0 < 16 or by1 - by0 < 16:
                    writer.write(frame)
                    done += 1
                    progress.update(done)
                    continue
                crop = cv2.resize(frame[by0:by1, bx0:bx1], (a.size, a.size), interpolation=cv2.INTER_CUBIC)
                mcrop = cv2.resize(grown[by0:by1, bx0:bx1], (a.size, a.size), interpolation=cv2.INTER_LINEAR)
                gen = torch.Generator(device).manual_seed(a.seed)
                result = pipe(
                    prompt=a.prompt,
                    negative_prompt=a.negative or None,
                    image=pil.fromarray(cv2.cvtColor(crop, cv2.COLOR_BGR2RGB)),
                    mask_image=pil.fromarray(mcrop),
                    strength=a.strength,
                    guidance_scale=a.cfg,
                    num_inference_steps=a.steps,
                    height=a.size,
                    width=a.size,
                    generator=gen,
                ).images[0]
                new = cv2.cvtColor(np.array(result), cv2.COLOR_RGB2BGR).astype(np.float32)
                if previous is not None and a.temporal > 0:
                    new = previous * a.temporal + new * (1 - a.temporal)  # hold it together from frame to frame
                previous = new
                back = cv2.resize(new, (bx1 - bx0, by1 - by0), interpolation=cv2.INTER_AREA)
                alpha = cv2.resize(grown[by0:by1, bx0:bx1], (bx1 - bx0, by1 - by0)).astype(np.float32)
                if a.feather > 0:
                    alpha = cv2.GaussianBlur(alpha, (0, 0), a.feather)
                alpha = alpha[..., None] / 255.0
                frame[by0:by1, bx0:bx1] = np.clip(back * alpha + frame[by0:by1, bx0:bx1] * (1 - alpha), 0, 255).astype(np.uint8)
                writer.write(frame)
                changed += 1
                done += 1
                progress.update(done)
            writer.close()
        except BaseException:
            writer.abort()
            raise
    progress.finish()
    say(f"inpaint: {changed} of {done} frames re-generated")
    return finish(a.output)


if __name__ == "__main__":
    run_worker(main)
