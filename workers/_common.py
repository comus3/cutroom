"""Shared helpers for the cutroom workers.

Contract every worker follows (see README.md):
  * progress as `@progress <done> <total>` lines on stderr, at most ~5 per second
  * human messages on stderr; on success the last stdout line is `done <path>`
  * failure: `error: <reason>` on stderr and a non-zero exit, no traceback
  * outputs are written to `<stem>.part<ext>` and renamed on success
  * heavy modules (torch, cv2, onnxruntime, ...) are imported lazily through need()

Only the standard library is imported at module level, so --help and argument errors are instant
and work without any runtime installed.
"""

from __future__ import annotations

import argparse
import contextlib
import importlib
import itertools
import json
import os
import shutil
import subprocess
import sys
import time
from collections.abc import Callable, Iterator, Sequence
from dataclasses import dataclass
from types import TracebackType
from typing import Any, NoReturn, Self

Frame = Any  # a numpy array; numpy is not imported at module level

VRAM_FRACTION_MAX = 0.8
PROGRESS_INTERVAL = 0.2  # seconds: at most 5 progress lines per second
README_HINT = "see workers/README.md"


class WorkerError(Exception):
    """An expected failure: reported as `error: <message>` without a traceback."""


def say(message: str) -> None:
    """Human message on stderr."""
    print(message, file=sys.stderr, flush=True)


def warn(message: str) -> None:
    say(f"warning: {message}")


# ----------------------------------------------------------------------------- argparse


class WorkerParser(argparse.ArgumentParser):
    """ArgumentParser whose errors read `error: <reason>` (exit status 2)."""

    def error(self, message: str) -> NoReturn:
        print(f"error: {message}", file=sys.stderr, flush=True)
        raise SystemExit(2)


def make_parser(prog: str, description: str) -> WorkerParser:
    return WorkerParser(
        prog=prog,
        description=description,
        epilog=(
            "Progress is reported as '@progress DONE TOTAL' lines on stderr. On success the last "
            "stdout line is 'done PATH' and the exit status is 0; on failure 'error: REASON' is "
            "printed on stderr and the exit status is non-zero."
        ),
        formatter_class=argparse.ArgumentDefaultsHelpFormatter,
    )


def parse_args(parser: argparse.ArgumentParser, argv: Sequence[str] | None) -> argparse.Namespace:
    """Parse argv; with --check the positional arguments become optional (a check needs none)."""
    args = list(sys.argv[1:] if argv is None else argv)
    if "--check" in args:
        for action in parser._actions:
            if not action.option_strings:
                action.nargs = "?"
                action.required = False
    return parser.parse_args(args)


def add_force(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--force", action="store_true", help="overwrite an existing output")


def add_check(parser: argparse.ArgumentParser) -> None:
    parser.add_argument(
        "--check",
        action="store_true",
        help="only verify that the model files exist and report what would be loaded; no input needed",
    )


def vram_fraction(text: str) -> float:
    try:
        value = float(text)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"not a number: {text!r}") from exc
    if not 0.0 < value <= VRAM_FRACTION_MAX:
        raise argparse.ArgumentTypeError(
            f"must be above 0 and at most {VRAM_FRACTION_MAX} (the desktop needs the rest of the card)"
        )
    return value


def add_vram(parser: argparse.ArgumentParser, default: float) -> None:
    parser.add_argument(
        "--vram-fraction",
        type=vram_fraction,
        default=default,
        help=f"hard ceiling on this process's share of GPU memory (0 to {VRAM_FRACTION_MAX})",
    )


def add_device(parser: argparse.ArgumentParser) -> None:
    parser.add_argument(
        "--device", choices=["cpu", "cuda"], default="cuda", help="where to run the model"
    )


def positive_int(text: str) -> int:
    try:
        value = int(text)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"not an integer: {text!r}") from exc
    if value < 1:
        raise argparse.ArgumentTypeError("must be at least 1")
    return value


# ----------------------------------------------------------------------------- lazy imports


def need(module: str) -> Any:
    """Import a heavy module on demand, with a clear error when it is missing."""
    try:
        return importlib.import_module(module)
    except ModuleNotFoundError as exc:
        top = module.split(".")[0]
        if exc.name is not None and exc.name.split(".")[0] != top:
            top = exc.name.split(".")[0]
        raise WorkerError(f"this worker needs {top} ({README_HINT})") from exc


def run_worker(main: Callable[[], int]) -> NoReturn:
    """Run main() and turn expected failures into `error:` lines and exit codes."""
    try:
        code = main()
    except WorkerError as exc:
        say(f"error: {exc}")
        code = 1
    except KeyboardInterrupt:
        say("error: interrupted")
        code = 130
    except BrokenPipeError:
        say("error: a pipe closed early (ffmpeg stopped?)")
        code = 1
    except FileNotFoundError as exc:
        say(f"error: file not found: {exc.filename or exc}")
        code = 1
    except PermissionError as exc:
        say(f"error: permission denied: {exc.filename or exc}")
        code = 1
    except Exception as exc:
        if type(exc).__name__ == "OutOfMemoryError":
            say(
                "error: out of GPU memory under the VRAM cap; lower the batch size or the "
                "resolution, or raise --vram-fraction (at most 0.8)"
            )
            code = 1
        else:
            raise
    sys.stdout.flush()
    sys.exit(code)


def finish(path: str) -> int:
    print(f"done {path}", flush=True)
    return 0


# ----------------------------------------------------------------------------- progress


class Progress:
    """`@progress <done> <total>` on stderr, rate limited, the last line always goes out."""

    def __init__(self, total: int, interval: float = PROGRESS_INTERVAL) -> None:
        self.total = max(0, total)
        self.interval = interval
        self.last = 0.0
        self.done = 0
        self.sent = -1

    def update(self, done: int) -> None:
        self.done = done
        self.total = max(self.total, done)
        now = time.monotonic()
        if now - self.last >= self.interval and done != self.sent:
            self._emit()

    def finish(self) -> None:
        self.total = max(self.total, self.done)
        if self.sent != self.done:
            self._emit()

    def _emit(self) -> None:
        self.last = time.monotonic()
        self.sent = self.done
        print(f"@progress {self.done} {self.total}", file=sys.stderr, flush=True)


# ----------------------------------------------------------------------------- output files


def part_path(path: str) -> str:
    """`dir/name.ext` -> `dir/name.part.ext`."""
    stem, ext = os.path.splitext(path)
    return f"{stem}.part{ext}"


class Output:
    """A pending output file: written as <stem>.part<ext>, renamed on success, removed on failure."""

    def __init__(self, path: str, force: bool = False) -> None:
        if os.path.isdir(path):
            raise WorkerError(f"output is a directory: {path}")
        if os.path.exists(path) and not force:
            raise WorkerError(f"output exists (use --force to overwrite): {path}")
        parent = os.path.dirname(os.path.abspath(path))
        os.makedirs(parent, exist_ok=True)
        self.path = path
        self.part = part_path(path)

    def __enter__(self) -> Self:
        return self

    def __exit__(
        self,
        exc_type: type[BaseException] | None,
        exc: BaseException | None,
        tb: TracebackType | None,
    ) -> None:
        if exc_type is None and os.path.exists(self.part):
            os.replace(self.part, self.path)
        else:
            self.discard()

    def discard(self) -> None:
        with contextlib.suppress(FileNotFoundError):
            os.remove(self.part)


def require_file(path: str | None, what: str = "input") -> str:
    if not path:
        raise WorkerError(f"{what} is required")
    if not os.path.isfile(path):
        raise WorkerError(f"{what} not found: {path}")
    return path


def resolve_model(arg: str | None, env_name: str, what: str) -> str:
    """Model file from the argument, else from the environment variable; it must exist."""
    path = arg or os.environ.get(env_name)
    if not path:
        raise WorkerError(f"no {what}: pass --model FILE or set {env_name}")
    if not os.path.isfile(path):
        raise WorkerError(f"{what} not found: {path}")
    return path


def torch_hub_dir() -> str:
    home = os.environ.get("TORCH_HOME") or os.path.join(
        os.environ.get("XDG_CACHE_HOME") or os.path.expanduser("~/.cache"), "torch"
    )
    return os.path.join(home, "hub", "checkpoints")


def resolve_torchvision_weights(arg: str | None, env_name: str, cache_name: str, what: str) -> str:
    """Weights file for a torchvision model: --model, the env variable, or the torch cache.

    Never downloads anything: a missing file is an error that says where to put it.
    """
    path = arg or os.environ.get(env_name)
    if path:
        if not os.path.isfile(path):
            raise WorkerError(f"{what} not found: {path}")
        return path
    cached = os.path.join(torch_hub_dir(), cache_name)
    if os.path.isfile(cached):
        return cached
    raise WorkerError(
        f"{what} not found: pass --model FILE, set {env_name}, or place {cache_name} in {torch_hub_dir()}"
    )


def report_model(label: str, path: str) -> None:
    say(f"ok: {label}: {path} ({os.path.getsize(path) / 1e6:.1f} MB)")


# ----------------------------------------------------------------------------- GPU safety


def pick_device(torch: Any, wanted: str) -> str:
    if wanted == "cuda" and not torch.cuda.is_available():
        raise WorkerError("no CUDA device available (use --device cpu)")
    return wanted


def cap_vram(torch: Any, fraction: float, device: str) -> None:
    """Hard per-process ceiling: beyond it torch raises instead of starving the compositor."""
    if device != "cuda":
        return
    if not 0.0 < fraction <= VRAM_FRACTION_MAX:
        raise WorkerError(f"--vram-fraction must be above 0 and at most {VRAM_FRACTION_MAX}")
    torch.cuda.set_per_process_memory_fraction(fraction)


def gpu_total_bytes() -> int | None:
    """Total memory of the first GPU through nvidia-smi, or None."""
    exe = shutil.which("nvidia-smi")
    if exe is None:
        return None
    try:
        out = subprocess.run(
            [exe, "--query-gpu=memory.total", "--format=csv,noheader,nounits"],
            capture_output=True,
            text=True,
            timeout=10,
            check=True,
        ).stdout
        return int(float(out.strip().splitlines()[0])) * 1024 * 1024
    except (subprocess.SubprocessError, ValueError, IndexError, OSError):
        return None


# ----------------------------------------------------------------------------- video


@dataclass
class VideoInfo:
    width: int
    height: int
    fps: float
    frames: int
    duration: float
    has_audio: bool


def _rate(text: str) -> float:
    if "/" in text:
        num, _, den = text.partition("/")
        try:
            return float(num) / float(den) if float(den) else 0.0
        except ValueError:
            return 0.0
    try:
        return float(text)
    except ValueError:
        return 0.0


def probe_video(path: str) -> VideoInfo:
    """Size, frame rate, frame count and audio presence from ffprobe."""
    exe = shutil.which("ffprobe")
    if exe is None:
        raise WorkerError("ffprobe not found (install ffmpeg)")
    proc = subprocess.run(
        [
            exe,
            "-v",
            "error",
            "-show_entries",
            "stream=codec_type,width,height,avg_frame_rate,r_frame_rate,nb_frames,duration:format=duration",
            "-of",
            "json",
            path,
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        raise WorkerError(f"cannot read video: {path}")
    data = json.loads(proc.stdout or "{}")
    streams = data.get("streams", [])
    video = next((s for s in streams if s.get("codec_type") == "video"), None)
    if video is None:
        raise WorkerError(f"no video stream in {path}")
    fps = _rate(str(video.get("avg_frame_rate", ""))) or _rate(str(video.get("r_frame_rate", "")))
    if fps <= 0:
        warn("frame rate unknown, assuming 30")
        fps = 30.0
    duration = 0.0
    for text in (video.get("duration"), data.get("format", {}).get("duration")):
        try:
            duration = float(text)
            break
        except (TypeError, ValueError):
            continue
    try:
        frames = int(video.get("nb_frames", 0))
    except (TypeError, ValueError):
        frames = 0
    if frames <= 0:
        frames = round(duration * fps)
    return VideoInfo(
        width=int(video.get("width", 0)),
        height=int(video.get("height", 0)),
        fps=fps,
        frames=frames,
        duration=duration,
        has_audio=any(s.get("codec_type") == "audio" for s in streams),
    )


def open_capture(cv2: Any, path: str) -> Any:
    """OpenCV capture with one decoder thread (a 16-thread pool per file once exhausted the RAM)."""
    cv2.setNumThreads(2)
    cap = cv2.VideoCapture(path, cv2.CAP_FFMPEG, [cv2.CAP_PROP_N_THREADS, 1])
    if not cap.isOpened():
        raise WorkerError(f"cannot open video: {path}")
    return cap


def read_frames(cap: Any, batch: int) -> Iterator[list[Frame]]:
    """Yield lists of up to `batch` frames until the video ends."""
    while True:
        frames: list[Frame] = []
        for _ in range(batch):
            ok, frame = cap.read()
            if not ok:
                break
            frames.append(frame)
        if not frames:
            return
        yield frames
        if len(frames) < batch:
            return


class VideoWriter:
    """Pipe raw frames (BGR or gray uint8) into ffmpeg; audio is copied from `audio_from`.

    ffmpeg is started on the first frame so the output size is the size really decoded.
    """

    def __init__(
        self,
        path: str,
        fps: float,
        audio_from: str | None = None,
        crf: int = 18,
        gop: int | None = None,
        preset: str = "veryfast",
    ) -> None:
        self.path = path
        self.fps = fps
        self.audio_from = audio_from
        self.crf = crf
        self.gop = gop
        self.preset = preset
        self.proc: subprocess.Popen[bytes] | None = None
        self.count = 0
        self.shape: tuple[int, ...] = ()

    def _start(self, frame: Frame) -> None:
        exe = shutil.which("ffmpeg")
        if exe is None:
            raise WorkerError("ffmpeg not found (install ffmpeg)")
        self.shape = tuple(frame.shape)
        height, width = self.shape[0], self.shape[1]
        gray = len(self.shape) == 2
        cmd = [
            exe,
            "-v",
            "error",
            "-y",
            "-f",
            "rawvideo",
            "-pix_fmt",
            "gray" if gray else "bgr24",
            "-s",
            f"{width}x{height}",
            "-r",
            f"{self.fps:.6f}",
            "-i",
            "-",
        ]
        if self.audio_from:
            cmd += ["-i", self.audio_from, "-map", "0:v", "-map", "1:a?", "-c:a", "copy", "-shortest"]
        cmd += [
            "-vf",
            "crop=trunc(iw/2)*2:trunc(ih/2)*2",
            "-c:v",
            "libx264",
            "-preset",
            self.preset,
            "-crf",
            str(self.crf),
            "-pix_fmt",
            "yuv420p",
        ]
        if self.gop:
            cmd += ["-g", str(self.gop)]
        cmd.append(self.path)
        self.proc = subprocess.Popen(cmd, stdin=subprocess.PIPE)

    def write(self, frame: Frame) -> None:
        if self.proc is None:
            self._start(frame)
        elif tuple(frame.shape) != self.shape:
            raise WorkerError("frame size changed during processing")
        assert self.proc is not None and self.proc.stdin is not None
        self.proc.stdin.write(frame.tobytes())
        self.count += 1

    def close(self) -> None:
        if self.proc is None:
            raise WorkerError("no frames could be decoded from the input")
        assert self.proc.stdin is not None
        with contextlib.suppress(BrokenPipeError):
            self.proc.stdin.close()
        code = self.proc.wait()
        if code != 0:
            raise WorkerError(f"ffmpeg failed (exit {code}) while writing {self.path}")

    def abort(self) -> None:
        if self.proc is not None and self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait()


# ----------------------------------------------------------------------------- curves


def parse_curve(spec: str) -> list[tuple[float, float]]:
    """Parse "t:v,t:v,..." (seconds : value) or a single number (a constant)."""
    spec = spec.strip()
    if not spec:
        raise WorkerError("empty strength curve")
    if ":" not in spec and "," not in spec:
        try:
            return [(0.0, float(spec))]
        except ValueError as exc:
            raise WorkerError(f"bad strength curve: {spec!r}") from exc
    points: list[tuple[float, float]] = []
    for item in spec.split(","):
        left, sep, right = item.strip().partition(":")
        if not sep:
            raise WorkerError(f"bad strength point {item.strip()!r}: expected time:value")
        try:
            points.append((float(left), float(right)))
        except ValueError as exc:
            raise WorkerError(f"bad strength point {item.strip()!r}: not numbers") from exc
    for (t0, _), (t1, _) in itertools.pairwise(points):
        if t1 <= t0:
            raise WorkerError("strength curve times must increase")
    return points


def curve_value(points: Sequence[tuple[float, float]], t: float) -> float:
    """Piecewise linear value at time t, held constant before the first and after the last point."""
    if t <= points[0][0]:
        return points[0][1]
    if t >= points[-1][0]:
        return points[-1][1]
    for (t0, v0), (t1, v1) in itertools.pairwise(points):
        if t0 <= t <= t1:
            return v0 + (v1 - v0) * (t - t0) / (t1 - t0)
    return points[-1][1]
