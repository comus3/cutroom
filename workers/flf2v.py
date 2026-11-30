"""flf2v: first-frame / last-frame video generation with Wan2.1 FLF2V (GGUF) through diffusers.

One command, two stages inside it so the card never holds both models: (1) the prompt is encoded on
the CPU with the text encoder, which is then freed; (2) the quantized video transformer runs on the GPU
with CPU offload. Embeddings can be cached with --emb-cache so a new seed does not re-encode.
"""

from __future__ import annotations

import argparse
import gc
import hashlib
import os
from collections.abc import Sequence
from typing import Any

from _common import (
    Output,
    Progress,
    WorkerError,
    add_check,
    add_force,
    add_vram,
    cap_vram,
    finish,
    make_parser,
    need,
    parse_args,
    pick_device,
    positive_int,
    report_model,
    require_file,
    run_worker,
    say,
)

ENV_MODELS = "CUTROOM_WAN_DIR"
ENV_GGUF = "CUTROOM_WAN_GGUF"
SUBDIRS = ("tokenizer", "text_encoder", "image_encoder", "vae", "transformer", "scheduler")


def build_parser() -> argparse.ArgumentParser:
    p = make_parser("flf2v", "Generate a short video between a first and a last image with Wan2.1 FLF2V (GGUF) via diffusers.")
    p.add_argument("first", metavar="FIRST", help="first frame image")
    p.add_argument("last", metavar="LAST", help="last frame image")
    p.add_argument("output", metavar="OUT", help="output video (.mp4)")
    p.add_argument("--prompt", default="", help="what happens between the two frames")
    p.add_argument("--negative", default="", help="what to avoid")
    p.add_argument("--models", help=f"diffusers-format Wan2.1 FLF2V directory (tokenizer, text_encoder, image_encoder, vae, transformer config); default: ${ENV_MODELS}")
    p.add_argument("--gguf", help=f"quantized transformer .gguf file; default: ${ENV_GGUF}")
    p.add_argument("--frames", type=positive_int, default=33, help="number of frames, must be 4k+1")
    p.add_argument("--width", type=positive_int, default=832, help="width in pixels, multiple of 16")
    p.add_argument("--height", type=positive_int, default=480, help="height in pixels, multiple of 16")
    p.add_argument("--steps", type=positive_int, default=20, help="denoising steps")
    p.add_argument("--cfg", type=float, default=5.0, help="guidance scale")
    p.add_argument("--seed", type=int, default=1, help="random seed")
    p.add_argument("--fps", type=positive_int, default=16, help="frame rate of the output video")
    p.add_argument("--emb-cache", help="directory where prompt embeddings are cached (skips the text encoder next time)")
    add_vram(p, 0.8)
    add_force(p)
    add_check(p)
    return p


def locate(args: argparse.Namespace) -> tuple[str, str]:
    models = args.models or os.environ.get(ENV_MODELS)
    gguf = args.gguf or os.environ.get(ENV_GGUF)
    if not models:
        raise WorkerError(f"no model directory: pass --models DIR or set {ENV_MODELS}")
    if not gguf:
        raise WorkerError(f"no GGUF transformer: pass --gguf FILE or set {ENV_GGUF}")
    if not os.path.isdir(models):
        raise WorkerError(f"model directory not found: {models}")
    missing = [d for d in SUBDIRS if not os.path.isdir(os.path.join(models, d))]
    if not os.path.isfile(os.path.join(models, "model_index.json")):
        missing.append("model_index.json")
    if missing:
        raise WorkerError(f"model directory {models} lacks: {', '.join(missing)}")
    if not os.path.isfile(gguf):
        raise WorkerError(f"GGUF file not found: {gguf}")
    return models, gguf


def embed_texts(models: str, texts: list[str]) -> list[Any]:
    """Run the text encoder on the CPU; it is freed when this function returns."""
    torch = need("torch")
    tf = need("transformers")
    torch.set_num_threads(max(1, (os.cpu_count() or 2) // 2))
    say("encoding the prompt on the CPU (loads the text encoder, then frees it)")
    tok = tf.AutoTokenizer.from_pretrained(os.path.join(models, "tokenizer"))
    enc = tf.UMT5EncoderModel.from_pretrained(
        os.path.join(models, "text_encoder"), torch_dtype=torch.bfloat16, low_cpu_mem_usage=True
    ).eval()
    results: list[Any] = []
    for text in texts:
        t = tok([text], padding="max_length", max_length=512, truncation=True, add_special_tokens=True, return_attention_mask=True, return_tensors="pt")
        with torch.no_grad():
            h = enc(t.input_ids, t.attention_mask).last_hidden_state
        n = int(t.attention_mask.sum())
        out = torch.zeros_like(h)
        out[:, :n] = h[:, :n]  # same zero padding as the pipeline does
        results.append(out.float())
    return results


def encode(models: str, prompt: str, negative: str, cache: str | None) -> dict[str, Any]:
    """Stage 1 (CPU): text embeddings, from the cache when possible."""
    torch = need("torch")
    path = ""
    if cache:
        key = hashlib.sha256(f"{models}\0{prompt}\0{negative}".encode()).hexdigest()[:24]
        path = os.path.join(cache, f"emb-{key}.pt")
        if os.path.isfile(path):
            say(f"prompt embeddings from cache: {path}")
            loaded: dict[str, Any] = torch.load(path, map_location="cpu", weights_only=True)
            return loaded
    texts = embed_texts(models, [prompt, negative])
    result = {"prompt_embeds": texts[0], "negative_prompt_embeds": texts[1]}
    gc.collect()
    if cache:
        os.makedirs(cache, exist_ok=True)
        torch.save(result, path + ".part")
        os.replace(path + ".part", path)
    return result


def patch_single_file_loader() -> None:
    """This diffusers version does not rename the FLF2V image position embedding when converting a single file."""
    loaders = need("diffusers.loaders.single_file_model")
    entry = loaders.SINGLE_FILE_LOADABLE_CLASSES["WanTransformer3DModel"]
    original = entry["checkpoint_mapping_fn"]

    def fixed(checkpoint: Any, **kw: Any) -> Any:
        out = original(checkpoint, **kw)
        if "img_emb.emb_pos" in out:
            out["condition_embedder.image_embedder.pos_embed"] = out.pop("img_emb.emb_pos")
        return out

    entry["checkpoint_mapping_fn"] = fixed


def main(argv: Sequence[str] | None = None) -> int:
    a = parse_args(build_parser(), argv)
    models, gguf = locate(a)
    if a.check:
        report_model("GGUF transformer", gguf)
        say(f"ok: diffusers directory {models} has {', '.join(SUBDIRS)}")
        say("would load: UMT5 text encoder on the CPU (stage 1, then freed); image encoder + VAE (fp32) + GGUF transformer (bf16) "
            f"with model CPU offload (stage 2), VRAM ceiling {a.vram_fraction}")
        return finish("check")
    first = require_file(a.first, "first frame")
    last = require_file(a.last, "last frame")
    if (a.frames - 1) % 4 != 0:
        raise WorkerError("--frames must be 4k+1 (for example 17, 33, 49, 81)")
    if a.width % 16 or a.height % 16:
        raise WorkerError("--width and --height must be multiples of 16")
    if not a.output.lower().endswith(".mp4"):
        raise WorkerError("the output must be an .mp4 file")
    out = Output(a.output, a.force)

    torch = need("torch")
    device = pick_device(torch, "cuda")
    cap_vram(torch, a.vram_fraction, device)
    emb = encode(models, a.prompt, a.negative, a.emb_cache)

    diffusers = need("diffusers")
    utils = need("diffusers.utils")
    tf = need("transformers")
    patch_single_file_loader()
    say("loading the video model (GGUF transformer, VAE, image encoder)")
    transformer = diffusers.WanTransformer3DModel.from_single_file(
        gguf,
        quantization_config=diffusers.GGUFQuantizationConfig(compute_dtype=torch.bfloat16),
        config=models,
        subfolder="transformer",
        torch_dtype=torch.bfloat16,
    )
    vae = diffusers.AutoencoderKLWan.from_pretrained(os.path.join(models, "vae"), torch_dtype=torch.float32)
    image_encoder = tf.CLIPVisionModel.from_pretrained(os.path.join(models, "image_encoder"), torch_dtype=torch.float32)
    pipe = diffusers.WanImageToVideoPipeline.from_pretrained(
        models, transformer=transformer, vae=vae, image_encoder=image_encoder, text_encoder=None, tokenizer=None, torch_dtype=torch.bfloat16
    )
    pipe.enable_model_cpu_offload()
    vae.enable_tiling()
    first_image = utils.load_image(first).resize((a.width, a.height))
    last_image = utils.load_image(last).resize((a.width, a.height))
    progress = Progress(a.steps)

    def on_step(_pipe: Any, step: int, _timestep: Any, kwargs: dict[str, Any]) -> dict[str, Any]:
        progress.update(step + 1)
        return kwargs

    with out:
        frames = pipe(
            image=first_image,
            last_image=last_image,
            prompt_embeds=emb["prompt_embeds"].to("cuda", torch.bfloat16),
            negative_prompt_embeds=emb["negative_prompt_embeds"].to("cuda", torch.bfloat16),
            height=a.height,
            width=a.width,
            num_frames=a.frames,
            num_inference_steps=a.steps,
            guidance_scale=a.cfg,
            generator=torch.Generator("cpu").manual_seed(a.seed),
            callback_on_step_end=on_step,
        ).frames[0]
        utils.export_to_video(frames, out.part, fps=a.fps)
    progress.finish()
    say(f"flf2v: {len(frames)} frames, peak VRAM {torch.cuda.max_memory_allocated() / 1e9:.1f} GB")
    return finish(a.output)


if __name__ == "__main__":
    run_worker(main)
