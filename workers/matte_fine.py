"""matte-fine: high quality person/foreground matte with BiRefNet (ONNX Runtime, GPU).

Slower and much cleaner than `matte`. Needs a BiRefNet ONNX export (see README.md).
"""

from __future__ import annotations

import argparse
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
    finish,
    gpu_total_bytes,
    make_parser,
    need,
    open_capture,
    parse_args,
    positive_int,
    probe_video,
    read_frames,
    report_model,
    require_file,
    resolve_model,
    run_worker,
    say,
    warn,
)

ENV_MODEL = "CUTROOM_BIREFNET_ONNX"
MEAN = (0.485, 0.456, 0.406)
STD = (0.229, 0.224, 0.225)
FALLBACK_LIMIT = 6 * 1024**3  # bytes, when the GPU size is unknown


def build_parser() -> argparse.ArgumentParser:
    p = make_parser("matte-fine", "Fine matte of a video with BiRefNet through ONNX Runtime. Output is a gray video.")
    p.add_argument("input", metavar="IN", help="input video")
    p.add_argument("output", metavar="OUT", help="output matte video (gray, white = foreground)")
    p.add_argument("--model", help=f"BiRefNet ONNX file; default: ${ENV_MODEL}")
    p.add_argument("--size", type=positive_int, default=1024, help="square input size the network expects")
    p.add_argument("--crf", type=positive_int, default=12, help="x264 quality of the output (lower = better)")
    add_device(p)
    add_vram(p, 0.45)
    add_force(p)
    add_check(p)
    return p


def make_session(ort: Any, model: str, device: str, fraction: float) -> Any:
    """ONNX session with a hard GPU memory limit and an arena that grows only as requested."""
    if hasattr(ort, "preload_dlls"):
        ort.preload_dlls()
    if device == "cuda":
        total = gpu_total_bytes()
        limit = int(total * fraction) if total else FALLBACK_LIMIT
        providers: list[Any] = [
            ("CUDAExecutionProvider", {"gpu_mem_limit": limit, "arena_extend_strategy": "kSameAsRequested"}),
            "CPUExecutionProvider",
        ]
    else:
        providers = ["CPUExecutionProvider"]
    opts = ort.SessionOptions()
    opts.log_severity_level = 3
    session = ort.InferenceSession(model, sess_options=opts, providers=providers)
    if device == "cuda" and "CUDAExecutionProvider" not in session.get_providers():
        warn("CUDA provider not available, running on the CPU (slow)")
    return session


def matte_frame(session: Any, name: str, frame: Frame, size: int, cv2: Any, np: Any) -> Frame:
    """Foreground probability of one BGR frame as a uint8 image of the frame's size."""
    height, width = frame.shape[:2]
    rgb = cv2.cvtColor(frame, cv2.COLOR_BGR2RGB)
    small = cv2.resize(rgb, (size, size), interpolation=cv2.INTER_LANCZOS4).astype(np.float32)
    small = small / max(float(small.max()), 1e-6)
    small = (small - np.array(MEAN, np.float32)) / np.array(STD, np.float32)
    x = np.ascontiguousarray(small.transpose(2, 0, 1)[None]).astype(np.float32)
    raw = session.run(None, {name: x})[0][0, 0]
    prob = 1.0 / (1.0 + np.exp(-raw))
    low, high = float(prob.min()), float(prob.max())
    prob = (prob - low) / (high - low) if high > low else np.zeros_like(prob)
    mask = cv2.resize((prob * 255).astype(np.uint8), (width, height), interpolation=cv2.INTER_LANCZOS4)
    return mask


def main(argv: Sequence[str] | None = None) -> int:
    a = parse_args(build_parser(), argv)
    model = resolve_model(a.model, ENV_MODEL, "BiRefNet ONNX model")
    if a.check:
        report_model("BiRefNet ONNX model", model)
        say(f"would run it with onnxruntime on {a.device}, GPU memory limit {a.vram_fraction} of the card, arena kSameAsRequested")
        return finish("check")
    src = require_file(a.input)
    info = probe_video(src)
    out = Output(a.output, a.force)

    ort = need("onnxruntime")
    cv2 = need("cv2")
    np = need("numpy")
    session = make_session(ort, model, a.device, a.vram_fraction)
    name = session.get_inputs()[0].name
    shape = session.get_inputs()[0].shape
    if isinstance(shape[2], int) and shape[2] != a.size:
        raise WorkerError(f"this model expects {shape[2]}x{shape[3]} input: use --size {shape[2]}")

    cap = open_capture(cv2, src)
    writer = VideoWriter(out.part, info.fps, crf=a.crf, gop=1)
    progress = Progress(info.frames)
    done = 0
    with out:
        try:
            for frames in read_frames(cap, 1):
                writer.write(matte_frame(session, name, frames[0], a.size, cv2, np))
                done += 1
                progress.update(done)
            writer.close()
        except BaseException:
            writer.abort()
            raise
    progress.finish()
    say(f"matte-fine: {done} frames")
    return finish(a.output)


if __name__ == "__main__":
    run_worker(main)
