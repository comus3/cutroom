"""remake: re-make every frame with an upscaling model and mix it with the original.

Each frame is shrunk and blown back up by a super-resolution model (loaded through spandrel), so
the model invents the detail, then mixed with the original by a strength that can change over time.
"""

from __future__ import annotations

import argparse
from collections.abc import Sequence

from _common import (
    Output,
    Progress,
    VideoWriter,
    WorkerError,
    add_check,
    add_device,
    add_force,
    add_vram,
    cap_vram,
    curve_value,
    finish,
    make_parser,
    need,
    open_capture,
    parse_args,
    parse_curve,
    pick_device,
    positive_int,
    probe_video,
    report_model,
    require_file,
    resolve_model,
    run_worker,
    say,
)

ENV_MODEL = "CUTROOM_REMAKE_MODEL"
SKIP_BELOW = 0.01  # strengths under this leave the frame untouched (no model call)


def build_parser() -> argparse.ArgumentParser:
    p = make_parser("remake", "Re-make video frames with a super-resolution model and mix them with the original.")
    p.add_argument("input", metavar="IN", help="input video")
    p.add_argument("output", metavar="OUT", help="output video (same size and frame rate, audio kept)")
    p.add_argument("--model", help=f"upscaler weights file loadable by spandrel (for example RealESRGAN x4plus); default: ${ENV_MODEL}")
    p.add_argument(
        "--strength",
        default="1",
        help='mix of the re-made frame, 0 = original, 1 = fully re-made: a number, or "t:v,t:v,..." with t in seconds '
        '(linear in between, held before the first and after the last point), for example "0:0,10:0,20:1"',
    )
    p.add_argument(
        "--detail",
        type=float,
        default=1.3,
        help="how much smaller the model's starting picture gets as the strength rises (shrink factor 2 + detail * strength): more means more invented detail",
    )
    p.add_argument(
        "--sharpen",
        type=float,
        default=1.2,
        help="past a strength of 0.5 the result is pushed over-sharp on purpose by this amount, 0 = off",
    )
    p.add_argument("--keep-top", type=int, default=0, help="number of rows at the top of the frame that are never changed (for example a timecode strip)")
    p.add_argument("--crf", type=positive_int, default=18, help="x264 quality of the output (lower = better)")
    add_device(p)
    add_vram(p, 0.4)
    add_force(p)
    add_check(p)
    return p


def main(argv: Sequence[str] | None = None) -> int:
    a = parse_args(build_parser(), argv)
    model_path = resolve_model(a.model, ENV_MODEL, "upscaler model")
    curve = parse_curve(a.strength)
    if any(not 0.0 <= v <= 1.0 for _, v in curve):
        raise WorkerError("strength values must be between 0 and 1")
    if a.keep_top < 0:
        raise WorkerError("--keep-top must not be negative")
    if a.check:
        report_model("upscaler model", model_path)
        say(f"strength curve: {len(curve)} point(s); would load it with spandrel on {a.device}, VRAM ceiling {a.vram_fraction}")
        return finish("check")
    src = require_file(a.input)
    info = probe_video(src)
    out = Output(a.output, a.force)

    torch = need("torch")
    cv2 = need("cv2")
    np = need("numpy")
    spandrel = need("spandrel")
    device = pick_device(torch, a.device)
    cap_vram(torch, a.vram_fraction, device)
    model = spandrel.ModelLoader().load_from_file(model_path).to(device).eval()
    if device == "cuda":
        model = model.half()
    dtype = torch.float16 if device == "cuda" else torch.float32

    cap = open_capture(cv2, src)
    writer = VideoWriter(out.part, info.fps, audio_from=src if info.has_audio else None, crf=a.crf)
    progress = Progress(info.frames)
    done = 0
    with out:
        try:
            with torch.no_grad():
                while True:
                    ok, frame = cap.read()
                    if not ok:
                        break
                    s = curve_value(curve, done / info.fps)
                    if s > SKIP_BELOW:
                        height, width = frame.shape[:2]
                        k = 2.0 + a.detail * s
                        small = cv2.resize(
                            frame, (max(8, int(width / k) // 2 * 2), max(8, int(height / k) // 2 * 2)), interpolation=cv2.INTER_AREA
                        )
                        x = torch.from_numpy(cv2.cvtColor(small, cv2.COLOR_BGR2RGB)).to(device).permute(2, 0, 1).unsqueeze(0).to(dtype) / 255
                        y = model(x).clamp(0, 1)[0].permute(1, 2, 0).float().cpu().numpy()
                        up = cv2.resize(cv2.cvtColor((y * 255).astype(np.uint8), cv2.COLOR_RGB2BGR), (width, height), interpolation=cv2.INTER_AREA)
                        if a.sharpen > 0 and s > 0.5:
                            push = a.sharpen * (s - 0.5)
                            up = cv2.addWeighted(up, 1 + push, cv2.GaussianBlur(up, (0, 0), 2.0), -push, 0)
                        mix = min(1.0, s * 1.25)
                        top = frame[: a.keep_top].copy()
                        frame = cv2.addWeighted(frame, 1 - mix, up, mix, 0)
                        if a.keep_top:
                            frame[: a.keep_top] = top
                    writer.write(np.ascontiguousarray(frame))
                    done += 1
                    progress.update(done)
            writer.close()
        except BaseException:
            writer.abort()
            raise
    progress.finish()
    say(f"remake: {done} frames")
    return finish(a.output)


if __name__ == "__main__":
    run_worker(main)
