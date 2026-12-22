# roomtone

**Podcast audio repair and mastering.** Find every breath, click and pause. Then fix the take.

[![Release](https://img.shields.io/github/v/release/Dilogoat/audio-tool?style=flat-square)](https://github.com/Dilogoat/audio-tool/releases)
[![CI](https://img.shields.io/github/actions/workflow/status/Dilogoat/audio-tool/ci.yml?branch=main&style=flat-square)](https://github.com/Dilogoat/audio-tool/actions)
[![Site](https://img.shields.io/badge/site-audio--tool.sytes.net-4FD1E0?style=flat-square)](https://audio-tool.sytes.net/)

roomtone is a native C++ desktop application and CLI for Windows that detects non-speech artifacts in long-form voice recordings — breaths, mouth clicks, and long pauses — with waveform visualization, batch processing, and surgical editing, then repairs and masters the take to −16 LUFS / −1 dBTP. The binaries keep their current names: `audio_tool.exe` (GUI) and `audio_tool_cli.exe` (CLI).

**Website:** <https://audio-tool.sytes.net/> — source in [`docs/`](docs/), hosting kit and deploy scripts in [`deploy/`](deploy/README.md).

**Web app:** [web/](web/README.md) runs the same engine behind Google sign-in for invited users.

## Features

| Area | What you get |
|------|----------------|
| **Detection** | Pause (RMS), click/plosive (transient), breath (spectral HF) |
| **Visualization** | Waveform, RMS envelope, composite heatmap, spectrogram (ImGui + ImPlot) |
| **Remediation** | Attenuation of breaths/clicks (`--clean`) or physical cut + crossfade (`--cut`), pause shortening (`--pause-keep`) |
| **Repair & mastering** | Polish chain: declipping, 50/60 Hz hum removal, high-pass + plosive suppression, click repair by interpolation, noise reduction, de-essing, breaths → room tone, speech leveler, BS.1770 loudness normalization with true-peak limiting |
| **Metering** | Integrated LUFS, loudness range, sample + true peak, and clipping in every report |
| **Publishing** | MP3 with ID3v2.3 tags, cover art and chapters (CHAP/CTOC) from a text or Podlove JSON file |
| **Double-ender sync** | Aligns separately recorded tracks to the call recording: GCC-PHAT offset + clock-drift correction, rendered onto the reference timeline |
| **Transcript** | Local speech-to-text (whisper.cpp, no cloud): word-timed transcript JSON, SRT + WebVTT captions, plain text |
| **Disfluencies** | Filler words (um, uh, hmm, "you know", optional discourse "like") and repeated words / stutters as reviewable markers; cut them like pauses |
| **Export** | JSON markers, pro-editor sidecars (CSV, EDL, FCP XML, Reaper, Audition, Audacity), cleaned/edited WAV |
| **Batch** | Headless CLI with presets, logging, JSON reports, recursive folders |
| **Safety** | Source files are never modified — all outputs go to a separate folder |

## Supported formats

**Import** (via libsndfile + vcpkg codecs):

`WAV` · `MP3` · `FLAC` · `OGG` · `Opus` · `AIFF` · `CAF` · `W64` / `RF64`

**Export** (analysis outputs): mono 16-bit PCM `WAV` (cleaned / edited / polished) at the source sample rate, CBR `MP3` with ID3 tags (`--mp3`, 8–48 kHz sources), plus JSON and label sidecars. Multi-channel sources are mixed down to mono for analysis and for these audio outputs.

> MP3 and Opus decoding require the `mpeg` and `external-libs` libsndfile features — already enabled in `vcpkg.json`.

## Download (no build required)

Grab the latest portable Windows x64 zip from [**Releases**](https://github.com/Dilogoat/audio-tool/releases), or use the tracked build in [`dist/`](dist/). Keep all files together and run `audio_tool.exe` (GUI) or `audio_tool_cli.exe help` (CLI). See [`dist/README.txt`](dist/README.txt).

## Quick start (GUI)

1. Open a voice recording (`WAV`, `MP3`, `FLAC`, etc.)
2. Click **Analyze**
3. Review markers on the waveform and heatmap
4. Preview each marker with Original / Cleaned / Edited playback
5. Accept or reject markers
6. Save a `.audiotool.json` session or export DAW/NLE marker sidecars, cleaned WAV, or edited (cut) WAV
7. Reopen a saved session later with **Load Session** to restore the source audio, detector settings, markers, and your accept/reject decisions

Rejected markers are excluded from every export — marker sidecars, cleaned WAV, and edited (cut) WAV — in both the GUI and the CLI. Shift+Click any graph to seek; all plots stay time-synced.

## Command-line interface

`audio_tool_cli` shares the exact same DSP pipeline as the GUI.

```powershell
# Analyze a single file (outputs to <input_dir>/audio-tool-out)
audio_tool_cli analyze "D:\recordings\episode.mp3"

# Bulk-process a folder, also writing cleaned WAVs
audio_tool_cli batch "D:\recordings" --out-dir "D:\out" --clean --recursive

# Use a saved preset
audio_tool_cli batch "D:\recordings" --config presets\podcast.json

# Physically cut pauses + breaths and re-stitch
audio_tool_cli batch "D:\recordings" --out-dir "D:\out" --cut pauses,breaths

# Export Audacity labels for manual editing in a DAW
audio_tool_cli analyze "D:\recordings\episode.flac" --labels

# Export all pro-editor marker sidecars (CSV, EDL, FCP XML, Reaper, Audition, Audacity)
audio_tool_cli analyze "D:\recordings\episode.wav" --export-markers all

# Watch an ingest folder; writes sessions, reports, and pro-editor markers automatically
audio_tool_cli watch "D:\recordings\inbox" --out-dir "D:\recordings\prepared" --export-markers all

# Scan once and exit (useful for Task Scheduler)
audio_tool_cli watch "D:\recordings\inbox" --once --settle-ms 0

# QA pass over a folder of real recordings
python scripts\qa_batch.py "D:\recordings" --out qa-out

# Repair + master an episode: -16 LUFS, -1 dBTP, breaths replaced by room tone
audio_tool_cli analyze "D:\recordings\episode.wav" --polish-all --breaths room_tone

# Same, from a preset, with pauses shortened to 0.4 s and a tagged MP3 with chapters
audio_tool_cli analyze "D:\recordings\episode.wav" --config presets\podcast-polish.json --polish `
  --cut pauses --pause-keep 0.4 --mp3 --title "Ep 12" --artist "My Show" --cover art.jpg --chapters ep12.txt

# Transcribe (captions + transcript) and mark filler words / repeats for review
audio_tool_cli analyze "D:\recordings\episode.wav" --transcribe --model C:\models\ggml-base.en.bin --fillers

# Remove the fillers and stutters as well as long pauses (reuses the transcript from the run above)
audio_tool_cli analyze "D:\recordings\episode.wav" --fillers --cut pauses,fillers,repeats --pause-keep 0.4

# Line up each guest's local recording with the call recording (offset + clock drift)
audio_tool_cli sync "D:\recordings\call.wav" "D:\recordings\guest1.wav" "D:\recordings\guest2.wav" --out-dir "D:\aligned"

# Write a default config you can edit
audio_tool_cli init-config mypreset.json

audio_tool_cli help
```

### Per-file outputs

For input `<name>.<ext>` (written to the output folder, never over the source):

| File | When |
|------|------|
| `<name>.markers.json` | Always |
| `<name>.report.json` | Always |
| `<name>.audiotool.json` | Always; session (markers + review decisions + config), reopen via the GUI **Load Session** button. Re-runs carry over prior accept/reject decisions to markers that still overlap (same type, at least 50% overlap) |
| `<name>.audiotool.<timestamp>.bak.json` | Written before a re-run overwrites a session whose reviewed markers no longer all match a detection, so no review work is lost |
| `<name>.cleaned.wav` | `--clean` |
| `<name>.edited.wav` | `--cut` |
| `<name>.labels.txt` | `--labels` |
| `<name>.polished.wav` | `--polish`, `--polish-all` or any polish stage flag |
| `<name>.polished.mp3` | `--mp3` |
| `<name>.markers.csv` | `--export-markers` (includes `csv`) |
| `<name>.markers.edl` | `--export-markers` (includes `edl`) |
| `<name>.markers.fcpxml` | `--export-markers` (includes `fcpxml`) |
| `<name>.reaper-markers.csv` | `--export-markers` (includes `reaper`) |
| `<name>.audition-markers.csv` | `--export-markers` (includes `audition`) |
| `<name>.transcript.json` | `--transcribe`; segments with word timings + confidence (reused by later runs unless `--force`) |
| `<name>.srt` / `<name>.vtt` | `--transcribe`; captions, ≤ 42 chars × 2 lines, ≤ 7 s per cue, split on word timings |
| `<name>.transcript.txt` | `--transcribe`; plain text, one segment per line |
| `batch-summary.json` | Batch mode |
| `watch-state.json` | Watch mode dedupe/resume state |

### Polish chain

`--polish` renders `<name>.polished.wav` with the stages enabled in the preset's `polish` block (see [`presets/podcast-polish.json`](presets/podcast-polish.json)); `--polish-all` switches on the recommended chain. Individual stage flags switch on one stage each (and imply `--polish`):

| Flag | Stage |
|------|-------|
| `--declip` | Rebuild clipped peaks with constrained AR (LSAR) interpolation |
| `--dehum` | Auto-detect 50/60 Hz mains hum and notch its harmonics (no-op when none is found) |
| `--highpass` | 80 Hz Butterworth high-pass + dynamic low-band plosive suppression |
| `--repair-clicks` | Re-synthesize detected clicks from surrounding audio instead of ducking them |
| `--denoise [dB]` | Spectral-gating noise reduction; noise profile learned from detected pauses (default 12 dB) |
| `--deess` | Split-band de-esser (5–9 kHz) |
| `--breaths keep\|attenuate\|room_tone` | How breaths are treated; `room_tone` fills them with room tone captured from the recording |
| `--level` | Speech auto-leveler so quiet and loud speakers sit together |
| `--normalize [LUFS]` | BS.1770-4 loudness normalization (default -16) with a true-peak look-ahead limiter (`--true-peak`, default -1 dBTP) |

Stages always run in this order: declip → dehum → high-pass → click repair → denoise → de-ess → breaths → cuts → leveler → normalize. Everything before the cuts keeps the file length, so marker times stay valid. Rejected markers are excluded here too. The report's `polish` section records what each stage did (hum frequency, clipped regions, noise floor before and after, loudness before and after).

`--mp3` also writes `<name>.polished.mp3` (CBR, `--bitrate`, default 96 kbps) with ID3v2.3 `--title`, `--artist`, `--album`, `--year`, `--cover` (JPEG/PNG) and `--chapters`. A chapters file is either one `HH:MM:SS(.mmm) Title` per line, or Podlove Simple Chapters JSON. Chapter times refer to the final (polished, cut) audio.

### Transcript, captions and filler words

`--transcribe --model <file>` runs [whisper.cpp](https://github.com/ggml-org/whisper.cpp) in-process (CPU, no network). Models are **not** bundled — download a ggml model once from [huggingface.co/ggerganov/whisper.cpp](https://huggingface.co/ggerganov/whisper.cpp/tree/main):

| Model | Size | Notes |
|-------|------|-------|
| `ggml-base.en.bin` | 148 MB | Recommended English default; filler boundaries within ~20 ms in tests |
| `ggml-tiny.en.bin` | 78 MB | Fastest; word times can lag by ~0.3 s, so review cuts |
| `ggml-small.bin` / `ggml-medium.bin` | 488 MB / 1.5 GB | Multilingual (`--language de`, `--language auto`), more accurate |

Set `AUDIO_TOOL_WHISPER_MODEL` to skip `--model`. Audio is resampled to 16 kHz internally; word start times come from whisper's DTW alignment (`--no-dtw` falls back to token timestamps).

Whisper normally writes a "clean" transcript and drops disfluencies. The decoder is primed with a verbatim prompt containing "um", "uh" and a stutter on every 30 s window, which keeps them; override with `--asr-prompt "<text>"` (`--asr-prompt ""` for whisper's clean style).

`--fillers` adds markers from the transcript (it needs `--transcribe` or an existing `<name>.transcript.json`):

- **`filler`** — um, uh, er, erm, ah, hmm, mm and variants (`Umm,` `UHH...`), the phrases *you know*, *I mean*, *sort of*, *kind of* when not grammatically bound ("what kind of car" and "do you know" are skipped), and with `--fillers-like` a conservative discourse *like* (set off by commas/pauses or repeated; never "I like", "looks like").
- **`repeat`** — repeated words and stutters ("I I think", "the the", "I think I think"); the last copy is kept. Emphasis doubles ("very very", "no no") are ignored.

Marker edges are padded into the neighbouring silence (keeping at least half of each gap) and moved to quiet points, walking past the end of a drawn-out "ummm", so cuts are clean. Filler markers flow through the normal review workflow: session accept/reject, every marker export (labelled e.g. `filler_3: um`, purple in Resolve), `--cut fillers,repeats`, and the polished render. The report gets a `transcript` section: word count, words per minute, filler and repeat counts, fillers per minute and a per-word breakdown.

### Double-ender sync

`sync <reference> <track...>` aligns each track to the reference, usually the call/backup recording that contains everyone. Each track becomes `<track>.synced.wav` at the reference's sample rate and length, so all files drop into a DAW at 0:00. `sync-report.json` lists the offset, drift and every measurement point.

How it works:
1. Envelope cross-correlation proposes up to 5 candidate offsets (±60 s).
2. GCC-PHAT (80 Hz–5 kHz, at 16 kHz) checks each candidate, so repeated phrases or regular turn-taking can't lock onto a wrong match.
3. Measurements every 30 s are fitted to a line with outlier rejection. This gives the start offset and the recorder clock drift (in ppm).
4. The track is resampled onto the reference timeline with a Kaiser-windowed sinc interpolator.

Tracks with a different sample rate are converted automatically. `--no-drift` estimates only the offset. A track that can't be matched with confidence is still rendered, but a warning is logged.

### Key CLI flags

`--out-dir` · `--config` · `--clean` · `--cut <pauses,clicks,breaths,fillers,repeats>` · `--transcribe` · `--model` · `--language` · `--fillers` · `--fillers-like` · `--crossfade-ms` · `--pause-keep` · `--polish` · `--polish-all` · `--mp3` · `--mono` · `--preview` · `--progress` · `--max-minutes` · `--labels` · `--export-markers <all|csv,edl,...>` · `--once` · `--poll-ms` · `--settle-ms` · `-r/--recursive` · `--force` · `--dry-run` · `--no-pauses/--no-clicks/--no-breaths` · `--log-level` · `--log-file`

`--clean` attenuates breath and click regions in place (same length) by `clean.attenuation`, with `clean.ramp_ms` fades just outside each region. `--cut` removes flagged regions and crossfades joins (shorter file).

With `-r/--recursive`, outputs mirror the input subfolders under the output folder (`in/a/ep.wav` -> `out/a/ep.*`). Inputs that would still share a name in one output folder (`ep.wav` + `ep.mp3`) get the extension appended: `ep_wav.*`, `ep_mp3.*`. Scans never descend into the output folder, so rendered WAVs are not picked up as new inputs.

Marker timecodes default to 29.97 fps non-drop-frame (FCP XML declares timebase 30 + NTSC). The EDL includes DaVinci Resolve `|C: |M: |D:` marker lines; the Audition list is tab-separated as Audition expects.

`watch` is the service-mode foundation: run it in a terminal, Task Scheduler, or a service wrapper. It waits for files to settle before processing and writes a state file so unchanged recordings are not processed twice.

**Exit codes:** `0` ok · `1` partial failure · `2` bad args · `3` fatal

## Build from source

**Requirements:** Windows 10/11, Visual Studio 2026 Build Tools (C++, MSVC 14.50+), CMake 3.24+, Ninja, Python 3 (fixtures)

```powershell
cd C:\Users\jonat\CODE\audio-tool
if (-not (Test-Path external\vcpkg\vcpkg.exe)) {
  git clone --depth 1 https://github.com/microsoft/vcpkg.git external\vcpkg
  .\external\vcpkg\bootstrap-vcpkg.bat -disableMetrics
}
python scripts\gen_fixtures.py
cmake --preset default
cmake --build --preset default
ctest --preset default
```

Run: `.\build\audio_tool.exe` · `.\build\audio_tool_cli.exe help`

## GitHub Pages

The project site lives in [`docs/`](docs/) and is ready to deploy via [`.github/workflows/pages.yml`](.github/workflows/pages.yml).

**First-time setup:** Repo → Settings → Pages → Build and deployment → Source: **GitHub Actions**. The site auto-deploys on pushes to `main` that touch `docs/`.

**Branch safety:** Only you have admin access on the repo. To harden `main` further, enable branch protection in GitHub Settings → Branches (require the `build-test` CI check, block force pushes). A starter rules file lives in [`.github/branch-protection.json`](.github/branch-protection.json).

## Project layout

| Path | Purpose |
|------|---------|
| `src/core/` | DSP engine, detectors, pipeline, editor |
| `src/app/` | Desktop GUI |
| `src/cli/` | Headless batch CLI |
| `docs/` | GitHub Pages site |
| `tests/unit/` | Catch2 unit tests |
| `presets/` | Example JSON presets (`podcast.json` detection, `podcast-polish.json` full repair + mastering chain) |
| `dist/` | Portable Windows build |
| `ml/` | Future ML training / ONNX export |
| `scripts/` | Synthetic fixtures, QA batch runner, release packaging |

## License note

FFTW3 is GPL. libsndfile is LGPL. MP3 encode/decode pulls in LAME (LGPL). whisper.cpp and ggml are MIT (shipped as `whisper.dll`, `ggml*.dll`). Whisper model weights are not included — they are downloaded separately by the user (OpenAI Whisper weights, MIT). Suitable for private development; evaluate license implications before commercial distribution.
