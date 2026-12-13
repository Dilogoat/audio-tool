# Hosting the roomtone website

The site in [`docs/`](../docs/) is published at **https://audio-tool.sytes.net/** on the
Hetzner server. That server already runs other sites behind a shared **front Caddy**
container, which owns ports 80/443 and the TLS certificates. Nothing here installs a web
server, opens firewall ports or binds 80/443.

```
Internet ──443──> front Caddy (existing; TLS + HSTS)
                    │  reverse_proxy roomtone-web:80   (docker network roomtone_edge)
                    ▼
                  roomtone-web  (caddy:2-alpine, no published ports, read-only)
                    │  root /srv/site/current
                    ▼
                  /opt/roomtone/site/current -> releases/<id>/
```

## Files

| File | Where it ends up | Purpose |
|------|------------------|---------|
| `docker-compose.yml` | `/opt/roomtone/docker-compose.yml` | Compose project `roomtone`: one service `roomtone-web`, network `roomtone_edge` (owned by this stack) |
| `Caddyfile.web` | `/opt/roomtone/Caddyfile.web` | Inner Caddy: static files, zstd/gzip, cache + security headers (CSP etc.), custom 404 |
| `frontproxy-snippet.caddy` | appended to the front Caddyfile **by hand** | `audio-tool.sytes.net` → `roomtone-web:80`, HSTS |
| `remote-deploy.sh` | `/opt/roomtone/remote-deploy.sh` | Server side: unpack release, atomic switch, health check, auto-rollback, prune, status |
| `deploy.ps1` | — (Windows) | Upload `docs/` + kit with built-in OpenSSH `ssh`/`scp`, run `remote-deploy.sh` |
| `deploy.sh` | — (Linux/macOS/WSL/CI) | Same as `deploy.ps1` |
| `../.github/workflows/deploy-site.yml` | — | Optional CI deploy with the same script; does nothing until secrets exist |

### Server layout and why releases live inside `site/`

```
/opt/roomtone/
  docker-compose.yml   Caddyfile.web   remote-deploy.sh   frontproxy-snippet.caddy
  site/                          bind-mounted read-only at /srv/site
    releases/20261205T132306Z/   one directory per deploy (last 5 kept)
    current -> releases/20261205T132306Z   relative symlink; Caddy serves /srv/site/current
```

A bind mount of a symlink is resolved once, when the container starts, so swapping a
symlink *that is itself the mount source* would never be seen. Here the mount source
(`site/`) is a plain directory and `current` is a **relative** symlink inside it, so it
resolves inside the container too and an atomic swap on the host (`ln -sfn` to a temp
name, then `mv -T`) takes effect on the next request, with no container restart.

## Prerequisites

* SSH access as `root`, or as a user with **passwordless sudo** (scripts use `sudo -n`, never prompt).
* Docker Engine with the Compose v2 plugin (`docker compose version`) on the server — already there.
* `curl` on the server for the public check (optional; skipped if missing).
* On Windows: the OpenSSH client (`ssh`, `scp`) and `tar`, both built into Windows 10/11.

## 1. Point the No-IP hostname at the server

`audio-tool.sytes.net` is a No-IP dynamic DNS hostname, so its A record must point at the
Hetzner server's public IPv4:

1. Find the server IP: Hetzner Cloud Console → server → *Networking*, or `curl -4 ifconfig.me` on the server.
2. Sign in at <https://www.noip.com> → **Dynamic DNS → No-IP Hostnames** → `audio-tool.sytes.net` → **Modify**.
3. Record type **A**, IPv4 address = the server IP → **Save**. (Add an AAAA record only if the
   front proxy also listens on IPv6.)
4. Make sure no No-IP *Dynamic Update Client* (DUC) or router DDNS setting is still updating
   this hostname from another network; it would overwrite the record with that network's IP.
5. Free No-IP hostnames must be confirmed every 30 days or they are deleted — watch for the
   confirmation e-mail (or use a paid plan).
6. Check: `nslookup audio-tool.sytes.net` (or `Resolve-DnsName audio-tool.sytes.net`) returns the server IP.

The front Caddy can only get a certificate for the hostname once this resolves to the server.

## 2. First deploy (creates `/opt/roomtone`, the container and the network)

From the repository root on Windows:

```powershell
.\deploy\deploy.ps1 -Host <server-ip> [-User root] [-KeyPath $HOME\.ssh\id_ed25519]
```

or on Linux/macOS/WSL:

```bash
deploy/deploy.sh --host <server-ip> [--user root] [--key ~/.ssh/id_ed25519]
```

What happens: `docs/` is packed with a `release.txt` stamp (`release=<UTC id>`,
`commit=<sha>`), uploaded with the kit to `/tmp/roomtone-deploy-<id>/`, and
`remote-deploy.sh activate` then

1. copies the kit into `/opt/roomtone` (only files that changed; a changed `Caddyfile.web` restarts `roomtone-web`),
2. unpacks the release to `site/releases/<id>/` (staging dir + rename, so never half-written),
3. `docker compose -p roomtone -f /opt/roomtone/docker-compose.yml up -d` (idempotent; only `roomtone-web`),
4. switches `site/current` atomically,
5. checks `http://roomtone-web/` from inside `roomtone_edge`
   (`docker run --rm --network roomtone_edge curlimages/curl …`) and that `/release.txt` shows the new id;
   **on failure it switches back to the previous release, restores the previous `Caddyfile.web`, deletes the failed release and exits 1,**
6. prunes to the newest 5 releases (never the live one),
7. checks `https://audio-tool.sytes.net/release.txt` from the server, and the local script checks it again from your machine.

Exit codes: `0` live and publicly reachable · `1` failed, previous release still live ·
`2` live behind the proxy but the public URL did not serve it.
**The very first deploy ends with `2`** because the front proxy does not know the site yet.

## 3. Connect the front proxy (lead, by hand, once)

Do this on the server. Replace `<front>` with the front Caddy container name
(`docker ps --format '{{.Names}}\t{{.Image}}\t{{.Ports}}'` — the one publishing 80/443) and
`<front-Caddyfile>` with the host path of its Caddyfile
(`docker inspect <front> --format '{{range .Mounts}}{{.Source}} -> {{.Destination}}{{"\n"}}{{end}}'`).

1. **Attach the front proxy to the network** (runtime, no restart):

   ```bash
   docker network connect roomtone_edge <front>
   ```

   To survive re-creation of the front container, also add the network to the front stack's
   compose file and leave it unapplied until its next planned restart:

   ```yaml
   services:
     <front-service>:
       networks: [<its existing networks...>, roomtone_edge]
   networks:
     roomtone_edge:
       external: true
   ```

   (The roomtone stack owns `roomtone_edge`, so it must be up before the front stack is
   re-created. Never run `docker compose -p roomtone down` while the front is attached; use `stop`.)

2. **Back up the front Caddyfile:**

   ```bash
   cp -p <front-Caddyfile> <front-Caddyfile>.bak.$(date +%Y%m%d-%H%M%S)
   ```

3. **Append the snippet in place** (preserves the inode, so a single-file bind mount keeps
   seeing it; do not use `sed -i` or an editor that writes a new file):

   ```bash
   grep -q 'roomtone site (managed by audio-tool/deploy)' <front-Caddyfile> \
     || cat /opt/roomtone/frontproxy-snippet.caddy >> <front-Caddyfile>
   ```

4. **Validate, then reload gracefully:**

   ```bash
   docker exec <front> caddy validate --config /etc/caddy/Caddyfile --adapter caddyfile
   docker exec -w /etc/caddy <front> caddy reload --config /etc/caddy/Caddyfile --adapter caddyfile
   ```

   If validation fails, restore the backup with `cat <backup> > <front-Caddyfile>` and do not reload.
   (`caddy reload` needs the front's admin API, which is on by default in the official image.
   If it is disabled there, a restart is required: schedule it, since it affects every site.)

5. Watch the certificate being issued: `docker logs --since 5m <front> 2>&1 | grep -i audio-tool`.

## 4. Verify

```bash
curl -sSI https://audio-tool.sytes.net/                # 200, HSTS, CSP, cache-control: no-cache
curl -sS  https://audio-tool.sytes.net/release.txt     # release=<id> of the last deploy
curl -sSI https://audio-tool.sytes.net/assets/style.css?v=1   # cache-control: ... immutable
curl -sSI https://audio-tool.sytes.net/does-not-exist  # 404 with the custom page
```

```powershell
.\deploy\deploy.ps1 -Host <server-ip> -Status        # releases, live one, container health
```

Then open the site, check the social card with any Open Graph previewer, and confirm the
other sites on the server still answer.

## Everyday deploys

Run step 2 again. Each deploy is a new release; the switch is atomic and verified.

CI alternative: add repository secrets `DEPLOY_HOST`, `DEPLOY_USER`, `DEPLOY_SSH_KEY`
(and ideally `DEPLOY_KNOWN_HOSTS` = `ssh-keyscan -t ed25519 <host>`, optionally `DEPLOY_PORT`).
`deploy-site.yml` then deploys on pushes to `main` touching `docs/` or `deploy/`, or on demand
(*Actions → Deploy site → Run workflow*). Without the secrets it logs a notice and succeeds.

**Cache busting:** everything under `/assets/` is served `immutable` for a year. HTML refers to
`style.css`, `take.svg`, `icons.svg` and `og-image.png` with `?v=N`; bump `N` in the HTML when
one of those files changes. HTML, `release.txt` and the 404 page are `no-cache`; favicons,
manifest, robots and sitemap are cached for a day.

## Roll back

```powershell
.\deploy\deploy.ps1 -Host <server-ip> -Rollback                          # previous release
.\deploy\deploy.ps1 -Host <server-ip> -Rollback -ReleaseId 20261205T132100Z
```

```bash
deploy/deploy.sh --host <server-ip> --rollback [<release-id>]
# or on the server:
sudo /opt/roomtone/remote-deploy.sh rollback [<release-id>]
```

Rollback only moves the `current` symlink (after checking the target), so it is instant.
Last resort by hand on the server:

```bash
cd /opt/roomtone/site && ln -sfn releases/<id> current.new && mv -Tf current.new current
```

A bad `Caddyfile.web` is restored automatically when a deploy fails; the previous copy is
always kept as `/opt/roomtone/Caddyfile.web.bak`.

## Take the site offline

1. Remove the block between `# --- roomtone site (managed by audio-tool/deploy) ---` and
   `# --- end roomtone site ---` from the front Caddyfile (back up, edit in place, validate, reload).
2. `docker network disconnect roomtone_edge <front>` (and drop it from the front compose file).
3. `docker compose -p roomtone -f /opt/roomtone/docker-compose.yml down` — now safe, removes the container and network.

## Troubleshooting

* **Exit 2 / public check fails:** `nslookup audio-tool.sytes.net` (step 1); front attached?
  `docker network inspect roomtone_edge --format '{{range .Containers}}{{.Name}} {{end}}'`;
  snippet loaded? `docker logs <front>`; certificate issued?
* **Exit 1 / inner check fails:** `docker logs roomtone-web`; `sudo /opt/roomtone/remote-deploy.sh status`.
* **`sudo: a password is required`:** give the deploy user passwordless sudo, or deploy as root.
* **Host key prompts in CI:** set `DEPLOY_KNOWN_HOSTS`. Locally, connect once with `ssh` to accept the key.
* **`curlimages/curl` cannot be pulled:** the check falls back to `wget` inside `roomtone-web`.
