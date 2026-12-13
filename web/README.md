# roomtone studio (web app)

Upload a recording, choose repairs, compare before and after, download the WAV or MP3.
Only people on an invite list can sign in, with their Google account.

It is a small Node 24 server with no npm dependencies. It runs `audio_tool_cli` (the same
engine as the desktop app) one file at a time, oldest first.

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
| `JOB_TIMEOUT_MINUTES` | 60 | |

## Why an hour of stereo fits in 1.5 GB

The engine works on whole recordings in memory, and an hour of stereo needs about 4 GB of
buffers. With `AUDIO_TOOL_SCRATCH_DIR` set, the Linux CLI keeps large buffers in temporary
files (`src/cli/SpillAlloc.cpp`), so the kernel holds only what fits. The output is identical.

Measured in the container at 1 CPU, 1.5 GB and no swap, on a Ryzen 9 3900X core: 60 minutes
of 44.1 kHz stereo, every step on, about 5 minutes.
