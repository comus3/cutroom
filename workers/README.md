# cutroom workers

The Python half of cutroom: everything that needs a torch, OpenCV or model runtime. Each worker is
one script, `workers/<name>.py` (a dash in the name becomes an underscore: `matte-fine` is
`matte_fine.py`), run as `python workers/<file>.py ARGS`. `manifest.json` describes them all for the
terminal UI. Licence: GPL-3.0-or-later.

| worker | what it does | environment | GPU |
| --- | --- | --- | --- |
| `matte` | person matte of a video with torchvision DeepLabV3 (fast, rough) | vision | yes |
| `matte-fine` | foreground matte with BiRefNet through ONNX Runtime (slow, clean) | vision | yes |
| `matte-diff` | add what differs from an empty background plate to an existing matte | vision | no |
| `pose` | COCO-17 body keypoints per frame (Keypoint R-CNN), saved as `.npz` | vision | yes |
| `hands` | 21-point hand landmarks, up to 2 hands per frame (MediaPipe), saved as `.npz` | vision | no |
| `look` | one machine-vision look (edges, lowpoly, flow, posterize, points, thermal, ascii) on a whole video, audio kept | vision | no |
| `remake` | re-make frames with an upscaling model, mixed with the original by a strength curve over time | gen | yes |
| `flf2v` | first-frame / last-frame video generation with Wan2.1 FLF2V (GGUF) | gen | yes |
| `inpaint` | re-generate a rectangle or mask of a video with Stable Diffusion inpainting, blended over time | gen | yes |
| `stock` | polite Wikimedia Commons / URL fetch with licence and credits bookkeeping | none | no |
| `dropbox` | LAN drop box so a phone browser can send rushes into a folder | none | no |

`python workers/<file>.py --help` documents every argument. `env: none` workers need only the
standard library of Python 3.11 or newer.

## Contract

- Progress is reported as `@progress <done> <total>` lines on stderr, at most about five per second;
  the last line always carries the final count. Human messages go to stderr as well.
- On success the last stdout line is `done <output path>` and the exit status is 0. On failure the
  worker prints `error: <reason>` on stderr and exits non-zero (2 for a bad command line, 1 for
  anything else). Expected failures (missing file, missing model, bad argument) print no traceback.
- Outputs are written to `<stem>.part<ext>` (`out.part.mp4`) and renamed when complete, so an
  interrupted run never leaves a half file that looks finished. An existing output is refused unless
  `--force` is given.
- Every model worker has `--check`: it verifies that the model files exist, prints what would be
  loaded, and prints `done check`. No input file is needed.
- Heavy modules are imported only after the arguments are parsed, so `--help` and argument errors
  are instant and work without the environment installed. A missing module gives
  `error: this worker needs <module> (see workers/README.md)`.
- Frame size and frame rate are read from the input, nothing is hard-coded.
- `stock` and `dropbox` are not one-in-one-out tools: `stock` prints its results on stdout and ends
  with `done search`, `done <file>` or `done <credits.json>`; `dropbox` serves until it is stopped
  (Ctrl-C or SIGTERM) and then prints `done <dir>`.

## Safety caps

These were added after an uncapped job exhausted the RAM and VRAM of a desktop machine.

- torch workers call `set_per_process_memory_fraction` from `--vram-fraction`. The default is the
  value the worker was developed with and the command line refuses anything above 0.8, so the
  desktop compositor always keeps part of the card.
- ONNX Runtime (`matte-fine`) runs the CUDA provider with `gpu_mem_limit` set to `--vram-fraction`
  of the card (read through `nvidia-smi`, 6 GiB when that is unavailable) and
  `arena_extend_strategy=kSameAsRequested`.
- OpenCV captures are opened with `cv2.CAP_FFMPEG, [cv2.CAP_PROP_N_THREADS, 1]` and
  `cv2.setNumThreads(2)`; a default capture starts a 16-thread decoder pool per file.
- Batches are small (`matte --batch 4`, everything else one frame at a time) and `matte` shrinks very
  large frames for inference (`--max-side`).
- `--device cpu` works for `matte`, `matte-fine`, `pose`, `remake` and `inpaint`; `hands` is CPU only.
- A worker cannot cap the system RAM it uses itself. `manifest.json` carries a `mem_cap` for each
  worker; the caller should run it under a kernel limit, for example
  `systemd-run --user --scope -q -p MemoryMax=6G -p MemorySwapMax=0 -p CPUWeight=20 nice <command>`.
- Run one GPU job at a time.

## Environments

Two Python environments with uv; the package lists are `requirements-vision.txt` and
`requirements-gen.txt` (torch comes from the CUDA 12.8 index, see the comment in each file).

```
uv venv .venv-vision
uv pip install --python .venv-vision/bin/python --index-url https://download.pytorch.org/whl/cu128 torch torchvision
uv pip install --python .venv-vision/bin/python -r workers/requirements-vision.txt

uv venv .venv-gen
uv pip install --python .venv-gen/bin/python --index-url https://download.pytorch.org/whl/cu128 torch torchvision
uv pip install --python .venv-gen/bin/python -r workers/requirements-gen.txt
```

Run a worker with the interpreter of its environment, for example
`.venv-vision/bin/python workers/matte.py in.mp4 matte.mp4`. `ffmpeg` and `ffprobe` must be on PATH.
For `matte-fine` on the GPU, `onnxruntime-gpu` needs matching CUDA and cuDNN runtime libraries.

## Models

Nothing is downloaded or shipped by the workers: models come from a command line argument or an
environment variable, and a missing file is an error that says where it was looked for. Check the
licence of each model before you use its output.

| worker | file | argument / variable | where it comes from | licence |
| --- | --- | --- | --- | --- |
| `matte` | DeepLabV3-ResNet101 COCO/VOC weights `deeplabv3_resnet101_coco-586e9e4e.pth` | `--model`, `CUTROOM_DEEPLAB_WEIGHTS`, else the torch cache (`$TORCH_HOME/hub/checkpoints`) | https://download.pytorch.org/models/deeplabv3_resnet101_coco-586e9e4e.pth (torchvision) | BSD-3-Clause (code); see torchvision for the weights |
| `matte-fine` | BiRefNet ONNX export, for example BiRefNet-general-lite | `--model`, `CUTROOM_BIREFNET_ONNX` | model: https://github.com/ZhengPeng7/BiRefNet ; ONNX exports: https://github.com/danielgatis/rembg/releases/tag/v0.0.0 | MIT |
| `pose` | Keypoint R-CNN ResNet50-FPN `keypointrcnn_resnet50_fpn_coco-fc266e95.pth` | `--model`, `CUTROOM_KEYPOINT_WEIGHTS`, else the torch cache | https://download.pytorch.org/models/keypointrcnn_resnet50_fpn_coco-fc266e95.pth (torchvision) | BSD-3-Clause (code); see torchvision for the weights |
| `hands` | MediaPipe `hand_landmarker.task` | `--model`, `CUTROOM_HAND_LANDMARKER` | https://ai.google.dev/edge/mediapipe/solutions/vision/hand_landmarker | Apache-2.0 |
| `remake` | any super-resolution weights that spandrel can load, for example RealESRGAN x4plus | `--model`, `CUTROOM_REMAKE_MODEL` | https://github.com/xinntao/Real-ESRGAN (release v0.1.0) | BSD-3-Clause |
| `flf2v` | Wan2.1 FLF2V 14B 720P in diffusers layout (`model_index.json`, `tokenizer`, `text_encoder`, `image_encoder`, `vae`, `transformer` config, `scheduler`) plus one quantized transformer `.gguf` | `--models`, `CUTROOM_WAN_DIR`; `--gguf`, `CUTROOM_WAN_GGUF` | https://github.com/Wan-Video/Wan2.1 and the Hugging Face `Wan-AI` organisation (diffusers layout); GGUF conversions are published by community uploaders on Hugging Face | Apache-2.0 |
| `inpaint` | a Stable Diffusion 1.x inpainting checkpoint as one `.safetensors` file | `--model`, `CUTROOM_INPAINT_MODEL` | for example the Stable Diffusion inpainting release on Hugging Face | depends on the checkpoint (SD 1.x is CreativeML Open RAIL-M) |

`flf2v` needs about 11 GB of RAM for the text encoder (stage 1, on the CPU) and the card's offload
space for stage 2; give it a `mem_cap` of 22G. `--emb-cache DIR` stores the prompt embeddings so a
second run with another seed skips stage 1.

## Notes per worker

- `matte` and `matte-fine` write a gray video (white = foreground), x264 yuv420p; `matte-fine` writes
  every frame as a keyframe. `matte-diff` takes such a matte (`--matte`) and a clean background plate
  (`--plate`, an image or a video plus `--plate-time`); `--align` registers the plate to the footage
  first with ORB features on the background and a homography.
- `pose` samples every `--step`th frame; row i of `kp` and `box` is video frame `i * step`. A frame
  without a detection above `--min-score` is all zeros.
- `hands` stores pixel coordinates of the input video. Slot 0 is the hand in the left half of the
  picture, slot 1 the right half.
- `remake --strength "0:0,10:0,20:1"` is linear in seconds between the points, held at the first
  value before the first point and at the last value after the last; a single number is a constant.
- `look` draws a small caption naming what was computed (counts are real); `--no-label` removes it.
- `inpaint` crops around the region or mask (`--margin`), generates at `--size`, and pastes back with
  a feathered edge. The previous frame's result is mixed in by `--temporal`. The same seed is used for
  every frame, which keeps neighbouring frames alike.
- `stock` waits `--delay` seconds before every request (three times as long before a download),
  sends one request at a time, backs off on HTTP 429, and identifies itself with a generic
  User-Agent. Set `CUTROOM_STOCK_CONTACT` to append a contact address if you want to. Keys may only
  contain letters, digits, `_`, `-` and `.`. A licence that is not public domain or CC0 produces a
  warning: you must still credit the author, and `credits.json` has what you need.
- `dropbox` binds 0.0.0.0 by default (the whole local network, so a phone can reach it); use
  `--host 127.0.0.1` for this machine only. There is no authentication. File names must match a
  strict pattern and a media extension, an existing file is never overwritten (409), and uploads
  appear only when complete.

## Tests

```
uv run -q --no-project --python /usr/bin/python3 --with pytest python -m pytest -q -p no:cacheprovider workers/tests
```

The tests need no torch: manifest against argparse, the shared helpers, the strength curve, the
stock bookkeeping with an injected fetch function (no network), the dropbox filename rules, and an
upload against a server on 127.0.0.1. Type and lint gate: `ruff check workers` and
`mypy --strict --scripts-are-modules workers/*.py`.
