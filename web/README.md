# roomtone studio (web app)

Upload a recording, choose repairs, compare before and after, download the WAV or MP3.
Only people on an invite list can sign in, with their Google account.

Each finished file has three tools:

- **Review edits**: every pause, breath, click, filler word and repeat that was found, on
  the waveform and in a list. Listen to each, keep or cut it, or set a whole kind at once
  (pauses are shortened, not removed). Applying runs the polish again from the original
  upload with those cuts. The before/after player follows the cuts.
- **Transcript** (when "Transcribe" was ticked): the words with times that match the edited
  audio; select a line to jump there. Captions as SRT or VTT, and plain text.
- **Publish**: a new MP3 with title, show, host, year, chapters and cover art.

It is a small Node 24 server with no npm dependencies. It runs `audio_tool_cli` (the same
engine as the desktop app) in two queues, each one file at a time, oldest first:
transcriptions, which take about as long as the recording or more, and everything else, so
a long transcription never holds up a polish. Engine processes run at low CPU priority
(nice 19 for transcription, 10 otherwise), so the other sites on the machine come first.

## Try it locally

```
docker compose -f web/compose.local.yml up --build
```

Open <http://localhost:8480/app/>. The sign-in button skips Google here (`DEV_LOGIN_EMAIL`);
the server refuses to start with that setting anywhere but localhost.

Tests, on Linux or in a container: `cd web && npm test`.

## Settings

| Variable | Default | |
|---|---|---|
| `PUBLIC_URL` | `http://localhost:8080` | Must be https anywhere but localhost |
| `GOOGLE_CLIENT_ID`, `GOOGLE_CLIENT_SECRET` | none | OAuth client of type "Web application". Redirect address: `<PUBLIC_URL>/auth/google/callback` |
| `ADMIN_EMAILS` | none | Comma-separated owners. They can always sign in, and invite or remove people on the studio's People panel. Removing someone signs them out |
| `ALLOWED_EMAILS_FILE` | `<DATA_DIR>/allowed-emails.txt` | Optional extra invite list, one address per line, `#` for comments. Read again when it changes |
| `DATA_DIR` | `/data` in the image | Uploads, results, sessions, temporary audio |
| `MAX_MINUTES`, `MAX_UPLOAD_MB` | 60, 1200 | Per file |
| `RETENTION_HOURS` | 24 | Finished files are deleted after this |
| `MAX_WAITING_PER_USER`, `MAX_JOBS_PER_USER` | 3, 10 | |
| `SCRATCH_GB` | 5 | Most disk one job may use for temporary audio |
| `MIN_FREE_GB` | 3 | Disk always left free for the rest of the machine |
| `JOB_TIMEOUT_MINUTES` | 60 | Polish and publish |
| `WHISPER_MODEL` | `/models/ggml-base.en.bin` in the image | Transcription is offered only when this file exists |
| `TRANSCRIBE_TIMEOUT_MINUTES` | 240 | |
| `ASR_THREADS` | CPUs, at most 4 | Threads for transcription. Match the container's CPU limit |

## Why an hour of stereo fits in 1.5 GB

The engine works on whole recordings in memory, and an hour of stereo needs about 4 GB of
buffers. With `AUDIO_TOOL_SCRATCH_DIR` set, the Linux CLI keeps large buffers in temporary
files (`src/cli/SpillAlloc.cpp`), so the kernel holds only what fits. The output is identical.

Measured in the container at 1 CPU, 1.5 GB and no swap, on a Ryzen 9 3900X core: 60 minutes
of 44.1 kHz stereo, every step on, about 5 minutes.
