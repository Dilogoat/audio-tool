#!/usr/bin/env bash
# Deploy the roomtone website (docs/) to the server. Linux/macOS/WSL/Git Bash and CI.
#
#   deploy/deploy.sh --host <server> [--user root] [--key ~/.ssh/id_ed25519] [--port 22]
#   deploy/deploy.sh --host <server> --rollback [<release-id>]
#   deploy/deploy.sh --host <server> --status
#   Env: DEPLOY_SSH_OPTS (extra ssh/scp options), PUBLIC_URL (default https://audio-tool.sytes.net/)
#
# Uploads docs/ as a tarball plus the hosting kit to /tmp on the server, then runs
# remote-deploy.sh there (via sudo -n when the user is not root), which unpacks the release to
# /opt/roomtone/site/releases/<id>/, atomically repoints /opt/roomtone/site/current, runs
# `docker compose -p roomtone up -d`, checks http://roomtone-web/ inside the roomtone_edge network
# (auto-rollback on failure), keeps the last 5 releases and checks the public URL.
# Exit codes: 0 ok, 1 failed (previous release still live), 2 live internally but public check failed.
set -euo pipefail

HOST=""; USER_NAME="root"; KEY=""; PORT="22"; MODE="activate"; ROLLBACK_ID=""
PUBLIC_URL="${PUBLIC_URL:-https://audio-tool.sytes.net/}"

usage() { sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
while [ $# -gt 0 ]; do
	case "$1" in
		--host) HOST="${2:?}"; shift 2 ;;
		--user) USER_NAME="${2:?}"; shift 2 ;;
		--key) KEY="${2:?}"; shift 2 ;;
		--port) PORT="${2:?}"; shift 2 ;;
		--rollback) MODE="rollback"; if [ $# -gt 1 ] && [ "${2#--}" = "$2" ]; then ROLLBACK_ID="$2"; shift; fi; shift ;;
		--status) MODE="status"; shift ;;
		-h|--help) usage ;;
		*) echo "unknown argument: $1" >&2; usage ;;
	esac
done
[ -n "$HOST" ] || { echo "--host is required" >&2; usage; }

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
DOCS_DIR="$REPO_DIR/docs"

SSH_OPTS=(-p "$PORT" -o BatchMode=yes -o ConnectTimeout=15 -o ServerAliveInterval=15)
SCP_OPTS=(-P "$PORT" -o BatchMode=yes -o ConnectTimeout=15 -q)
if [ -n "$KEY" ]; then SSH_OPTS+=(-i "$KEY" -o IdentitiesOnly=yes); SCP_OPTS+=(-i "$KEY" -o IdentitiesOnly=yes); fi
# Extra ssh/scp options, e.g. DEPLOY_SSH_OPTS="-o UserKnownHostsFile=/path/known_hosts" (used by CI).
if [ -n "${DEPLOY_SSH_OPTS:-}" ]; then
	read -r -a EXTRA_OPTS <<< "$DEPLOY_SSH_OPTS"
	SSH_OPTS+=("${EXTRA_OPTS[@]}"); SCP_OPTS+=("${EXTRA_OPTS[@]}")
fi
TARGET="$USER_NAME@$HOST"

# Root runs the script directly; anyone else needs passwordless sudo (sudo -n never prompts).
SUDO=""; [ "$USER_NAME" = "root" ] || SUDO="sudo -n"
REMOTE_ENV="PUBLIC_URL='$PUBLIC_URL'"

remote_run() {
	# The script is streamed over stdin with CRs stripped, so a CRLF checkout cannot break it.
	tr -d '\r' < "$SCRIPT_DIR/remote-deploy.sh" | ssh "${SSH_OPTS[@]}" "$TARGET" "$SUDO env $REMOTE_ENV bash -s -- $*"
}

case "$MODE" in
	status) remote_run status; exit $? ;;
	rollback) remote_run rollback "$ROLLBACK_ID"; exit $? ;;
esac

[ -f "$DOCS_DIR/index.html" ] || { echo "docs/index.html not found" >&2; exit 1; }

RELEASE_ID="$(date -u +%Y%m%dT%H%M%SZ)"
COMMIT="$(git -C "$REPO_DIR" rev-parse --short HEAD 2>/dev/null || echo unknown)"
if [ -n "$(git -C "$REPO_DIR" status --porcelain -- docs 2>/dev/null || true)" ]; then COMMIT="$COMMIT-dirty"; fi

WORK="$(mktemp -d)"
trap 'rm -rf -- "${WORK:?}"' EXIT
mkdir -p "$WORK/site" "$WORK/kit"
cp -R "$DOCS_DIR/." "$WORK/site/"
printf 'release=%s\ncommit=%s\n' "$RELEASE_ID" "$COMMIT" > "$WORK/site/release.txt"
tar -C "$WORK/site" -czf "$WORK/site.tgz" .
for f in docker-compose.yml Caddyfile.web remote-deploy.sh frontproxy-snippet.caddy; do
	tr -d '\r' < "$SCRIPT_DIR/$f" > "$WORK/kit/$f"
done

REMOTE_TMP="/tmp/roomtone-deploy-$RELEASE_ID"
echo "[deploy] release $RELEASE_ID ($COMMIT) -> $TARGET"
ssh "${SSH_OPTS[@]}" "$TARGET" "mkdir -m 700 '$REMOTE_TMP'"
scp "${SCP_OPTS[@]}" -r "$WORK/site.tgz" "$WORK/kit" "$TARGET:$REMOTE_TMP/"

set +e
ssh "${SSH_OPTS[@]}" "$TARGET" "$SUDO env $REMOTE_ENV bash '$REMOTE_TMP/kit/remote-deploy.sh' activate '$REMOTE_TMP/site.tgz' '$REMOTE_TMP/kit'"
STATUS=$?
ssh "${SSH_OPTS[@]}" "$TARGET" "$SUDO rm -rf -- '$REMOTE_TMP'" || true
set -e
[ "$STATUS" -eq 1 ] && { echo "[deploy] FAILED: release not activated (previous release still live)" >&2; exit 1; }
[ "$STATUS" -ne 0 ] && [ "$STATUS" -ne 2 ] && { echo "[deploy] FAILED with status $STATUS" >&2; exit "$STATUS"; }

# Independent check from this machine.
if command -v curl >/dev/null 2>&1; then
	if GOT="$(curl -fsS --max-time 20 "${PUBLIC_URL%/}/release.txt" 2>&1)" && grep -q "^release=$RELEASE_ID$" <<< "$GOT"; then
		echo "[deploy] OK: ${PUBLIC_URL} serves release $RELEASE_ID"
		exit 0
	fi
	echo "[deploy] WARNING: ${PUBLIC_URL} does not serve release $RELEASE_ID yet (${GOT:-no response})." >&2
	echo "[deploy] The release is live behind the proxy; check DNS / front proxy (deploy/README.md)." >&2
	exit 2
fi
exit "$STATUS"
