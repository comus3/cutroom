"""look: apply a machine-vision look to a whole video, keeping the audio.

Looks show how a computer "sees" a frame: contour traces, a vector mesh, motion arrows, tone
regions, feature points, false colour, glyphs. Every overlay label states what was really computed.
"""

from __future__ import annotations

import argparse
import math
from collections.abc import Callable, Sequence
from typing import Any

from _common import (
    Frame,
    Output,
    Progress,
    VideoWriter,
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
)

cv2: Any = None  # set by load_libs() in main(), after argument parsing
np: Any = None

State = dict[str, Any]
Colour = tuple[int, int, int]  # BGR

CYAN: Colour = (255, 230, 60)
MAGENTA: Colour = (255, 80, 230)
GREEN: Colour = (120, 255, 120)
AMBER: Colour = (80, 200, 255)
WHITE: Colour = (255, 255, 255)


def load_libs() -> None:
    global cv2, np
    cv2 = need("cv2")
    np = need("numpy")


def label(img: Frame, text: str, colour: Colour = CYAN) -> Frame:
    cv2.rectangle(img, (0, 0), (10 + 9 * len(text), 20), (0, 0, 0), -1)
    cv2.putText(img, text, (5, 15), cv2.FONT_HERSHEY_PLAIN, 1.0, colour, 1, cv2.LINE_AA)
    return img


def edges(img: Frame, st: State, tag: bool) -> Frame:
    """Contour trace: the picture reduced to its edges, drawn as glowing lines over a dimmed original."""
    grey = cv2.GaussianBlur(cv2.cvtColor(img, cv2.COLOR_BGR2GRAY), (0, 0), 1.2)
    found = cv2.Canny(grey, 40, 110)
    contours, _ = cv2.findContours(found, cv2.RETR_LIST, cv2.CHAIN_APPROX_SIMPLE)
    contours = [cv2.approxPolyDP(c, 1.5, False) for c in contours if cv2.arcLength(c, False) > 28]
    out = (img * 0.22).astype(np.uint8)
    layer = np.zeros_like(img)
    cv2.polylines(layer, contours, False, CYAN, 1, cv2.LINE_AA)
    out = cv2.add(out, cv2.addWeighted(layer, 1.0, cv2.GaussianBlur(layer, (0, 0), 3), 1.2, 0))
    return label(out, f"contours {len(contours)}", CYAN) if tag else out


def lowpoly(img: Frame, st: State, tag: bool) -> Frame:
    """Image rebuilt in vectors: feature points triangulated, each triangle filled with the colour under it."""
    height, width = img.shape[:2]
    grey = cv2.cvtColor(img, cv2.COLOR_BGR2GRAY)
    found = cv2.goodFeaturesToTrack(grey, 170, 0.01, max(6, min(height, width) // 22))
    pts: list[tuple[float, float]] = [] if found is None else [(float(p[0]), float(p[1])) for p in found.reshape(-1, 2)]
    for x in np.linspace(0, width - 1, 7):
        pts += [(float(x), 0.0), (float(x), float(height - 1))]
    for y in np.linspace(0, height - 1, 6)[1:-1]:
        pts += [(0.0, float(y)), (float(width - 1), float(y))]
    sub = cv2.Subdiv2D((0, 0, width, height))
    for px, py in pts:
        try:
            sub.insert((min(max(px, 0.0), width - 1.0), min(max(py, 0.0), height - 1.0)))
        except cv2.error:
            pass
    out = np.zeros_like(img)
    soft = cv2.blur(img, (5, 5))
    count = 0
    for tri in sub.getTriangleList().reshape(-1, 3, 2):
        if (tri[:, 0] < 0).any() or (tri[:, 0] > width - 1).any() or (tri[:, 1] < 0).any() or (tri[:, 1] > height - 1).any():
            continue
        centre = tri.mean(0)
        c = soft[int(centre[1]), int(centre[0])]
        poly = tri.astype(np.int32)
        cv2.fillConvexPoly(out, poly, (int(c[0]), int(c[1]), int(c[2])))
        cv2.polylines(out, [poly], True, (int(c[0] * 0.6), int(c[1] * 0.6), int(c[2] * 0.6)), 1, cv2.LINE_AA)
        count += 1
    return label(out, f"mesh {count} tris", GREEN) if tag else out


def flow(img: Frame, st: State, tag: bool) -> Frame:
    """Motion vectors: where every part of the picture is going, as arrows (uses the previous frame)."""
    step = 22
    small = cv2.resize(img, (max(1, img.shape[1] // 2), max(1, img.shape[0] // 2)))
    grey = cv2.cvtColor(small, cv2.COLOR_BGR2GRAY)
    out = (img * 0.35).astype(np.uint8)
    prev = st.get("grey")
    count = 0
    if prev is not None and prev.shape == grey.shape:
        field = cv2.calcOpticalFlowFarneback(prev, grey, None, 0.5, 2, 15, 2, 5, 1.1, 0) * 2
        for y in range(step // 2, img.shape[0], step):
            for x in range(step // 2, img.shape[1], step):
                dx, dy = field[min(y // 2, field.shape[0] - 1), min(x // 2, field.shape[1] - 1)]
                mag = math.hypot(float(dx), float(dy))
                if mag > 0.8:
                    k = min(4.0, 18.0 / mag)
                    cv2.arrowedLine(out, (x, y), (int(x + dx * k), int(y + dy * k)), MAGENTA, 1, cv2.LINE_AA, tipLength=0.35)
                    count += 1
                else:
                    out[y, x] = (90, 90, 90)
    st["grey"] = grey
    return label(out, f"motion {count} vectors", MAGENTA) if tag else out


def posterize(img: Frame, st: State, tag: bool) -> Frame:
    """Vector tracing by tone: a few flat tones, each outlined."""
    levels = 4
    soft = cv2.GaussianBlur(img, (0, 0), 2.2)
    width = 256 // levels
    out = ((soft // width) * width + width // 2).astype(np.uint8)
    grey = cv2.cvtColor(out, cv2.COLOR_BGR2GRAY)
    count = 0
    for level in np.unique(grey)[1:]:
        contours, _ = cv2.findContours((grey >= level).astype(np.uint8), cv2.RETR_LIST, cv2.CHAIN_APPROX_TC89_L1)
        contours = [c for c in contours if cv2.contourArea(c) > 60]
        count += len(contours)
        cv2.drawContours(out, contours, -1, (20, 20, 20), 1, cv2.LINE_AA)
    return label(out, f"regions {count}", AMBER) if tag else out


def points(img: Frame, st: State, tag: bool) -> Frame:
    """Feature points and the links between neighbours: what a tracker holds on to."""
    grey = cv2.cvtColor(img, cv2.COLOR_BGR2GRAY)
    found = cv2.goodFeaturesToTrack(grey, 220, 0.01, 9)
    out = (img * 0.28).astype(np.uint8)
    if found is None:
        return label(out, "features 0", GREEN) if tag else out
    kp = found.reshape(-1, 2)
    layer = np.zeros_like(img)
    if len(kp) > 3:
        dist = np.linalg.norm(kp[:, None] - kp[None], axis=2)
        np.fill_diagonal(dist, 1e9)
        for i, near in enumerate(np.argsort(dist, 1)[:, :2]):
            for q in near:
                if dist[i, q] < 70:
                    cv2.line(layer, tuple(kp[i].astype(int)), tuple(kp[q].astype(int)), GREEN, 1, cv2.LINE_AA)
    for p in kp:
        cv2.drawMarker(layer, tuple(p.astype(int)), WHITE, cv2.MARKER_CROSS, 6, 1)
    out = cv2.add(out, cv2.addWeighted(layer, 1.0, cv2.GaussianBlur(layer, (0, 0), 2.5), 1.0, 0))
    return label(out, f"features {len(kp)}", GREEN) if tag else out


def thermal(img: Frame, st: State, tag: bool) -> Frame:
    """False colour by brightness, like a heat or depth map."""
    grey = cv2.GaussianBlur(cv2.cvtColor(img, cv2.COLOR_BGR2GRAY), (0, 0), 1.5)
    out = cv2.applyColorMap(grey, cv2.COLORMAP_INFERNO)
    return label(out, "intensity map", WHITE) if tag else out


def glyphs(img: Frame, st: State, tag: bool) -> Frame:
    """The frame as characters: brighter areas get denser glyphs, each tinted with the colour under it."""
    chars = " .:-=+*#%@"
    cell = 9
    height, width = img.shape[:2]
    rows, cols = max(1, height // (cell * 2)), max(1, width // cell)
    small = cv2.resize(img, (cols, rows), interpolation=cv2.INTER_AREA)
    grey = cv2.cvtColor(small, cv2.COLOR_BGR2GRAY)
    out = np.zeros_like(img)
    for r in range(rows):
        for c in range(cols):
            ch = chars[int(grey[r, c]) * (len(chars) - 1) // 255]
            if ch != " ":
                col = small[r, c]
                tint = (int(col[0]) // 2 + 120, int(col[1]) // 2 + 120, int(col[2]) // 2 + 120)
                cv2.putText(out, ch, (c * cell, r * cell * 2 + cell * 2 - 4), cv2.FONT_HERSHEY_PLAIN, 0.9, tint, 1)
    return label(out, f"{cols}x{rows} glyphs", WHITE) if tag else out


LOOKS: dict[str, Callable[[Frame, State, bool], Frame]] = {
    "edges": edges,
    "lowpoly": lowpoly,
    "flow": flow,
    "posterize": posterize,
    "points": points,
    "thermal": thermal,
    "ascii": glyphs,
}


def build_parser() -> argparse.ArgumentParser:
    p = make_parser("look", "Apply one machine-vision look to a whole video, keeping the audio.")
    p.add_argument("input", metavar="IN", help="input video")
    p.add_argument("output", metavar="OUT", help="output video")
    p.add_argument(
        "--look",
        required=True,
        choices=sorted(LOOKS),
        help="edges: contour trace; lowpoly: triangle mesh; flow: motion arrows; posterize: flat tones; "
        "points: tracked features; thermal: false colour; ascii: glyphs",
    )
    p.add_argument("--no-label", action="store_true", help="do not draw the small caption that names what was computed")
    p.add_argument("--crf", type=positive_int, default=18, help="x264 quality of the output (lower = better)")
    add_force(p)
    return p


def main(argv: Sequence[str] | None = None) -> int:
    a = parse_args(build_parser(), argv)
    src = require_file(a.input)
    info = probe_video(src)
    out = Output(a.output, a.force)
    load_libs()
    cap = open_capture(cv2, src)
    func = LOOKS[a.look]
    state: State = {}
    writer = VideoWriter(out.part, info.fps, audio_from=src if info.has_audio else None, crf=a.crf)
    progress = Progress(info.frames)
    done = 0
    with out:
        try:
            while True:
                ok, frame = cap.read()
                if not ok:
                    break
                writer.write(func(frame, state, not a.no_label))
                done += 1
                progress.update(done)
            writer.close()
        except BaseException:
            writer.abort()
            raise
    progress.finish()
    say(f"look {a.look}: {done} frames")
    return finish(a.output)


if __name__ == "__main__":
    run_worker(main)
