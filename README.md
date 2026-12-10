# cutroom

A video-making toolbox for the terminal: a text UI over a set of small tools for cutting film to
music, preparing footage, and breaking pictures the way real codecs break them.

    cutroom                 the terminal UI, in the current directory (= the project)
    cutroom TOOL [args]     one tool, directly
    cutroom TOOL --help     its arguments
    cutroom list            every tool

One C program on top of ffmpeg (no Python, no GUI toolkit). The tools that need a model runtime
(matting, pose, upscaling, generation) are optional Python workers the same UI drives. Personal
tooling published as it is: patches are welcome, there is no support promise.

## The terminal UI

Tools on the left, the selected tool's arguments as a form, the job queue below.

- Up/Down, Enter, Tab move around. Enter edits a field (Tab completes paths), Space toggles a flag
  or cycles a choice, `r` queues the tool with what the form says.
- Jobs run **one at a time, in order**: heavy tools never pile up on the machine. Each job shows a
  progress bar and its last line; Enter on a job opens its log (`build/logs/`), `x` stops it (and
  everything it started).
- Every job is the exact command shown when it is queued, so anything done in the UI can be
  repeated in a script.

## Tools

| | tool | what it does |
|---|---|---|
| Music | `beat` | fit a constant beat grid to a song: tempo, beat times, bars, energy per beat |
| Footage | `ingest` | copy new clips from a mounted card into dated folders, verified byte for byte |
| | `scan` | find the clips, write `clips.json`, measure every clip (cached) |
| | `clipinfo` | measure one clip: brightness, motion, sharpness, which song's beats are heard in it |
| | `proxy` | light working copies with a short GOP (HDR to SDR when needed) |
| | `intra` | all-intra copies in place, so reverse and random playback are cheap |
| | `sheet` | contact sheets: numbered grid, timestamped log pages, frames side by side |
| Edit | `plan` | a random beat-synced fast-cut edit over the looping song |
| | `render` | render the edit: every shot once (cached), joined without re-encoding |
| | `extras` | chapters and thumbnail candidates for publishing |
| Effects | `mosh` | datamosh between two videos, or at cuts inside one, by dropping a keyframe |
| | `rot` | the film goes through a bad stream: starved bitrate, lost bytes |
| Output | `chunks` | run any renderer in parallel chunks with a cache, then join |
| | `master` | the delivery file: scaled, H.264 high profile, AAC, faststart |

### A beat-synced edit, start to finish

    mkdir film && cd film
    cutroom beat ~/Music/song.mp3            # song.json: 125.009 bpm, 450 beats, bars, energy
    echo '["~/Music/song.mp3"]' > refs.json  # songs that may be heard in the footage
    cutroom scan ~/Videos/rushes             # clips.json + measurements in build/clipinfo
    cutroom plan --length 216 --seed 7       # plan.json: the same seed gives the same edit
    cutroom render --preview 30              # out/cutroom.mp4, first 30 s
    cutroom render                           # everything (unchanged shots are not rendered again)

How it cuts: cut points fall on beats (short shots where the music is loud, half-beat stutters,
long holds on bar starts, flash cuts on punchy beats). When the song was playing while you
filmed, `scan` finds it in the clip's sound and knows where its beats are in the clip; `plan`
then starts shots on a clip beat with the same position in the bar and nudges the speed to the
song's tempo, so movement stays on the beat for the whole shot. Candidates are scored on motion,
sharpness, contrast with the previous shot and reuse.

`beat` is for music with one steady tempo. Its period comes from the song's repetition eight
beats apart and is corrected until the grid does not drift over the song (a beat tracker that
follows the music beat by beat is off by a bpm or two on such material). Very fast music is read
at half speed unless you say otherwise: `--bpm-min 140`.

### Breaking the picture

    cutroom mosh first.mp4 result.mp4 --then second.mp4   # the second video moves the first one's picture
    cutroom mosh film.mp4 result.mp4 --at 12.5            # a cut inside one film

`mosh` and `rot` paint nothing. `mosh` encodes two shots as MPEG-4, throws the new shot's
keyframe away and lets its motion frames move the old picture (`--bloom` repeats one motion frame
so the picture keeps flowing). `rot` runs the film through a starved H.264 encode and flips a few
bytes inside motion frames of an MPEG-4 pass; what shows is what the decoders make of it. The
same `--seed` gives the same result.

## Python workers (optional)

`cutroom worker NAME [args]` (and the UI's Models / Video / Sources groups) run the scripts of
`workers/`, described by `workers/manifest.json`: person mattes (DeepLabV3, BiRefNet), difference
keying, body and hand landmarks, machine-vision looks, frames re-made by an upscaling model,
first/last-frame video generation, inpainting, a polite stock fetcher with credits, and a LAN drop
box for phone footage. `workers/README.md` has the environments, the model files and the safety
caps. The two generation workers (`flf2v`, `inpaint`) are experimental: ported and tested with
stand-in models, not yet run on real ones through cutroom. Tell cutroom which Python to use:

    # ~/.config/cutroom/python
    vision = ~/venvs/cutroom-vision/bin/python
    gen = ~/venvs/cutroom-gen/bin/python

(or `CUTROOM_PYTHON_VISION` / `CUTROOM_PYTHON_GEN`). Without workers every built-in tool works.

## Not freezing the machine

Heavy tools re-run themselves inside a systemd scope with a hard memory ceiling
(`MemoryMax`, no swap, low CPU weight): if a job grows past it, the kernel ends that job and the
desktop is untouched. `cutroom TOOL --help` shows a tool's ceiling; `CUTROOM_MEM_CAP=12G`
changes it, `CUTROOM_NO_CAP=1` removes it. Parallel jobs are capped at 16 whatever is typed.
Outputs are written under a temporary name and renamed when complete.

## Build and install

Needs gcc, make, pkg-config, jansson, ncurses; at run time ffmpeg (with ffprobe).

    make                 # strict build: every warning is an error (strict.mk)
    make check           # tests under ASan + UBSan (they make their own tiny media with ffmpeg)
    sudo make install PREFIX=/usr        # or: make install-flat DEST=~/.local/lib/cutroom

Arch Linux: `packaging/PKGBUILD`.

## Project files

    song.json    the beat grid of the edit's song            (cutroom beat)
    refs.json    ["song a.mp3", ...] songs that may be heard in the footage (by hand)
    clips.json   [{"path", "size", "duration"}, ...]         (cutroom scan)
    plan.json    the edit: shots with clip, start, frames, speed   (cutroom plan)
    build/       caches: clip measurements, rendered shots, job logs      out/   results

All JSON, all readable by other programs: a renderer of your own can take `song.json` for its
timeline and hand its chunks to `cutroom chunks`.

## Source layout

`src/tools.h` is what a tool is: one description serves the command line and the UI's form.
`src/tool_*.c` the tools; `src/beat.c`, `src/dsp.c`, `src/fft.c` the audio analysis;
`src/clipinfo.c` clip measurements and song sync; `src/plan.c` the editor (pure: seed in, edit
out); `src/bitstream.c`, `src/curve.c` the codec effects' pure parts; `src/jobs.c`, `src/form.c`,
`src/tui.c` the UI; `src/workers.c` the bridge to the Python tools; `src/proc.c`, `src/media.c`
running ffmpeg. Tests in `tests/`.

## License

Copyright (C) 2026 Côme Plantin-Carrenard

GPL-3.0-or-later. See LICENSE.
