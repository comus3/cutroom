"""Run every worker as a script: --help is complete and instant, expected failures are clean."""

import json
import os
import subprocess
import sys
import time

import pytest

WORKERS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
with open(os.path.join(WORKERS, "manifest.json"), encoding="utf-8") as handle:
    MANIFEST = json.load(handle)
WAN_DIRS = ("tokenizer", "text_encoder", "image_encoder", "vae", "transformer", "scheduler")


def run(script, *args, env=None):
    full_env = dict(os.environ, **(env or {}))
    full_env.pop("TORCH_HOME", None)
    return subprocess.run(
        [sys.executable, os.path.join(WORKERS, script), *args],
        capture_output=True,
        text=True,
        timeout=60,
        env=full_env,
        check=False,
    )


@pytest.mark.parametrize("entry", MANIFEST, ids=lambda e: e["name"])
def test_help_lists_every_argument_quickly(entry):
    t0 = time.monotonic()
    proc = run(entry["script"], "--help")
    assert proc.returncode == 0, proc.stderr
    assert time.monotonic() - t0 < 5
    for p in entry["params"]:
        flag = p["name"] if p["positional"] else "--" + p["name"]
        assert flag in proc.stdout or p["name"].upper() in proc.stdout, f"{flag} missing from --help"
    assert "@progress" in proc.stdout


@pytest.mark.parametrize("entry", MANIFEST, ids=lambda e: e["name"])
def test_help_works_without_the_runtime(entry, tmp_path):
    """Heavy modules are imported after parsing: block them and --help must still work."""
    (tmp_path / "sitecustomize.py").write_text(
        "import sys\n"
        "class Block:\n"
        "    def find_spec(self, name, path=None, target=None):\n"
        "        if name.split('.')[0] in {'torch','cv2','numpy','onnxruntime','mediapipe','diffusers',"
        "'transformers','spandrel','PIL'}:\n"
        "            raise ImportError('blocked ' + name)\n"
        "sys.meta_path.insert(0, Block())\n"
    )
    proc = run(entry["script"], "--help", env={"PYTHONPATH": str(tmp_path)})
    assert proc.returncode == 0, proc.stderr


def test_bad_argument_is_a_clean_error():
    proc = run("matte.py", "a.mp4", "b.mp4", "--vram-fraction", "0.95")
    assert proc.returncode == 2
    assert proc.stderr.startswith("error: ")
    assert "Traceback" not in proc.stderr


def test_missing_input_and_model_are_clean_errors(tmp_path):
    model = tmp_path / "m.bin"
    model.write_text("x")
    proc = run("remake.py", str(tmp_path / "nope.mp4"), str(tmp_path / "o.mp4"), "--model", str(model))
    assert proc.returncode == 1
    assert proc.stderr.strip().startswith("error: input not found")
    assert "Traceback" not in proc.stderr
    proc = run("remake.py", "a.mp4", "b.mp4", "--model", str(tmp_path / "missing"))
    assert proc.returncode == 1
    assert "error: upscaler model not found" in proc.stderr
    proc = run("remake.py", "a.mp4", "b.mp4", "--model", str(model), "--strength", "0:0,0:1")
    assert proc.returncode == 1
    assert "error: strength curve times must increase" in proc.stderr


def test_missing_runtime_module_is_a_clean_error(tmp_path):
    model = tmp_path / "m.bin"
    model.write_text("x")
    video = tmp_path / "v.mp4"
    video.write_bytes(b"not a video")
    block = tmp_path / "block"
    block.mkdir()
    (block / "sitecustomize.py").write_text(
        "import sys\n"
        "class Block:\n"
        "    def find_spec(self, name, path=None, target=None):\n"
        "        if name.split('.')[0] == 'cv2':\n"
        "            raise ModuleNotFoundError('no cv2', name='cv2')\n"
        "sys.meta_path.insert(0, Block())\n"
    )
    proc = run("look.py", str(video), str(tmp_path / "o.mp4"), "--look", "edges", env={"PYTHONPATH": str(block)})
    assert proc.returncode == 1
    assert "error:" in proc.stderr
    assert "Traceback" not in proc.stderr


def test_check_mode_needs_no_input(tmp_path):
    model = tmp_path / "up.pth"
    model.write_bytes(b"0" * 10)
    proc = run("remake.py", "--check", "--model", str(model), "--strength", "0:0,5:1")
    assert proc.returncode == 0, proc.stderr
    assert proc.stdout.strip().splitlines()[-1] == "done check"
    assert "ok: upscaler model" in proc.stderr
    proc = run("hands.py", "--check", env={"CUTROOM_HAND_LANDMARKER": str(tmp_path / "absent.task")})
    assert proc.returncode == 1
    assert "error:" in proc.stderr
    assert "Traceback" not in proc.stderr


def make_wan_dir(path):
    path.mkdir()
    for sub in WAN_DIRS:
        (path / sub).mkdir()
    (path / "model_index.json").write_text("{}")


def test_flf2v_check_verifies_the_model_directory(tmp_path):
    models = tmp_path / "wan"
    models.mkdir()
    gguf = tmp_path / "w.gguf"
    gguf.write_bytes(b"0")
    proc = run("flf2v.py", "--check", "--models", str(models), "--gguf", str(gguf))
    assert proc.returncode == 1
    assert "lacks" in proc.stderr
    assert "tokenizer" in proc.stderr
    models.rmdir()
    make_wan_dir(models)
    proc = run("flf2v.py", "--check", "--models", str(models), "--gguf", str(gguf))
    assert proc.returncode == 0, proc.stderr
    assert "would load" in proc.stderr


def test_flf2v_validates_arguments_before_loading_anything(tmp_path):
    models = tmp_path / "wan"
    make_wan_dir(models)
    gguf = tmp_path / "w.gguf"
    gguf.write_bytes(b"0")
    img = tmp_path / "i.png"
    img.write_bytes(b"0")
    base = ["flf2v.py", str(img), str(img), str(tmp_path / "o.mp4"), "--models", str(models), "--gguf", str(gguf)]
    proc = run(*base, "--frames", "32")
    assert proc.returncode == 1
    assert "4k+1" in proc.stderr
    proc = run(*base, "--width", "833")
    assert proc.returncode == 1
    assert "multiples of 16" in proc.stderr


def test_inpaint_argument_validation(tmp_path):
    model = tmp_path / "m.safetensors"
    model.write_bytes(b"0")
    video = tmp_path / "v.mp4"
    video.write_bytes(b"0")
    proc = run("inpaint.py", str(video), str(tmp_path / "o.mp4"), "--model", str(model), "--prompt", "x")
    assert proc.returncode == 1
    assert "exactly one of --region and --mask" in proc.stderr
    proc = run("inpaint.py", str(video), str(tmp_path / "o.mp4"), "--model", str(model), "--region", "1,2,3")
    assert proc.returncode == 2
    assert "X,Y,W,H" in proc.stderr
    proc = run("inpaint.py", "--check", "--model", str(model))
    assert proc.returncode == 0
    assert proc.stdout.strip().endswith("done check")
