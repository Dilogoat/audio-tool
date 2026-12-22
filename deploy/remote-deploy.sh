#!/usr/bin/env bash
# roomtone website: server-side release manager. Uploaded and run by deploy.sh / deploy.ps1;
# can also be run by hand on the server (as root, or via sudo).
#
#   remote-deploy.sh activate <site.tgz> [<kit-dir>]   unpack a release, switch to it, verify
#   remote-deploy.sh rollback [<release-id>]           switch back to the previous (or a given) release
#   remote-deploy.sh status                            list releases and show the live one
#
# Layout (ROOMTONE_DIR, default /opt/roomtone):
#   docker-compose.yml, Caddyfile.web      copied from <kit-dir> when they change
#   site/releases/<id>/                    one directory per release (last KEEP kept)
#   site/current -> releases/<id>          relative symlink, swapped atomically (ln -sfn + mv -T)
#
# Only ever touches ROOMTONE_DIR and the compose project "roomtone" (container roomtone-web,
# network roomtone_edge). It never edits the front proxy, other containers or other stacks.
set -euo pipefail
umask 022

ROOMTONE_DIR="${ROOMTONE_DIR:-/opt/roomtone}"
KEEP="${KEEP:-5}"
PUBLIC_URL="${PUBLIC_URL:-https://audio-tool.sytes.net/}"
CHECK_IMAGE="${CHECK_IMAGE:-curlimages/curl:8.11.1}"
PROJECT="roomtone"
CONTAINER="roomtone-web"
NETWORK="roomtone_edge"

SITE="$ROOMTONE_DIR/site"
RELEASES="$SITE/releases"
COMPOSE_FILE="$ROOMTONE_DIR/docker-compose.yml"

log()  { printf '[roomtone] %s\n' "$*"; }
warn() { printf '[roomtone] WARNING: %s\n' "$*" >&2; }
die()  { printf '[roomtone] ERROR: %s\n' "$*" >&2; exit 1; }

[ "$(id -u)" -eq 0 ] || die "run as root (deploy scripts use sudo -n automatically)"
command -v docker >/dev/null 2>&1 || die "docker is not installed"
docker compose version >/dev/null 2>&1 || die "docker compose v2 plugin is not available"

compose() { docker compose -p "$PROJECT" -f "$COMPOSE_FILE" "$@"; }

current_release() {
	if [ -L "$SITE/current" ]; then
		basename "$(readlink "$SITE/current")"
	fi
}

switch_to() {
	local id="$1"
	[ -d "$RELEASES/$id" ] || die "release $id does not exist"
	ln -sfn "releases/$id" "$SITE/current.new"
	mv -Tf "$SITE/current.new" "$SITE/current"
	log "live release is now $id"
}

# Copy a kit file into place only if it changed. Writes in place (keeps the inode) so the
# container's single-file bind mount keeps pointing at it. Returns 0 if the file changed.
install_if_changed() {
	local src="$1" dst="$2"
	[ -f "$src" ] || return 1
	if [ -f "$dst" ] && cmp -s "$src" "$dst"; then
		return 1
	fi
	if [ -f "$dst" ]; then
		cp -p "$dst" "$dst.bak"
		cat "$src" > "$dst"
	else
		install -m 0644 "$src" "$dst"
	fi
	log "updated $(basename "$dst")"
	return 0
}

ensure_container() {
	local restart="${1:-no}"
	[ -f "$COMPOSE_FILE" ] || die "$COMPOSE_FILE missing (first deploy must include the kit)"
	[ -f "$ROOMTONE_DIR/Caddyfile.web" ] || die "$ROOMTONE_DIR/Caddyfile.web missing"
	compose up -d --remove-orphans --quiet-pull || return 1
	if [ "$restart" = "yes" ]; then
		# admin API is off inside the container, so a config change needs a restart (~1 s).
		compose restart "$CONTAINER" || return 1
	fi
}

# Fetch a path from the container over the roomtone_edge network; prints the HTTP status.
inner_status() {
	local path="$1" code=""
	code="$(docker run --rm --network "$NETWORK" "$CHECK_IMAGE" \
		-s -o /dev/null -w '%{http_code}' --max-time 10 "http://$CONTAINER$path" 2>/dev/null)" || true
	if [ -z "$code" ] || [ "$code" = "000" ]; then
		# Fallback without pulling an image: busybox wget inside the container itself.
		if docker exec "$CONTAINER" wget -q -O /dev/null "http://127.0.0.1$path" 2>/dev/null; then
			code="200"
		else
			code="000"
		fi
	fi
	printf '%s' "$code"
}

verify_inner() {
	local expect_id="$1" code body=""
	for _ in 1 2 3 4 5 6 7 8 9 10; do
		code="$(inner_status /)"
		if [ "$code" = "200" ]; then
			body="$(docker exec "$CONTAINER" wget -q -O - "http://127.0.0.1/release.txt" 2>/dev/null || true)"
			if grep -q "^release=$expect_id$" <<< "$body"; then
				log "inner check ok: http://$CONTAINER/ -> 200, release.txt = $expect_id"
				code="$(inner_status /definitely-not-a-page)"
				[ "$code" = "404" ] || warn "unknown path returned $code (expected 404)"
				return 0
			fi
		fi
		sleep 1
	done
	warn "inner check failed: last status $code, release.txt: ${body:-<none>}"
	return 1
}

verify_public() {
	command -v curl >/dev/null 2>&1 || { warn "curl not installed on the host; skipping public check"; return 0; }
	local body
	if body="$(curl -fsS --max-time 15 "${PUBLIC_URL%/}/release.txt" 2>&1)"; then
		log "public check: ${PUBLIC_URL%/}/release.txt -> $(printf '%s' "$body" | head -n1)"
		return 0
	fi
	warn "public check failed for $PUBLIC_URL ($body). The release is live inside roomtone_edge;"
	warn "check DNS (No-IP A record), the front proxy snippet and that the front Caddy joined $NETWORK."
	return 2
}

prune() {
	local live id
	live="$(current_release)"
	# Release ids are UTC timestamps, so lexical order is chronological.
	mapfile -t ids < <(find "$RELEASES" -mindepth 1 -maxdepth 1 -type d -printf '%f\n' | sort)
	local excess=$(( ${#ids[@]} - KEEP ))
	for id in "${ids[@]}"; do
		[ "$excess" -gt 0 ] || break
		if [ "$id" != "$live" ]; then
			rm -rf -- "${RELEASES:?}/${id:?}"
			log "pruned old release $id"
			excess=$(( excess - 1 ))
		fi
	done
}

cmd_activate() {
	local tgz="${1:-}" kit="${2:-}"
	[ -n "$tgz" ] && [ -f "$tgz" ] || die "usage: $0 activate <site.tgz> [<kit-dir>]"

	mkdir -p "$RELEASES"
	chmod 0755 "$ROOMTONE_DIR" "$SITE" "$RELEASES"

	local restart="no" caddy_changed="no"
	if [ -n "$kit" ]; then
		[ -d "$kit" ] || die "kit dir $kit not found"
		# A changed Caddyfile needs a container restart, unless the container does not exist yet.
		if install_if_changed "$kit/Caddyfile.web" "$ROOMTONE_DIR/Caddyfile.web"; then
			caddy_changed="yes"
			if docker inspect "$CONTAINER" >/dev/null 2>&1; then restart="yes"; fi
		fi
		install_if_changed "$kit/docker-compose.yml" "$COMPOSE_FILE" || true
		if install_if_changed "$kit/remote-deploy.sh" "$ROOMTONE_DIR/remote-deploy.sh"; then
			chmod 0755 "$ROOMTONE_DIR/remote-deploy.sh"
		fi
		install -m 0644 "$kit/frontproxy-snippet.caddy" "$ROOMTONE_DIR/frontproxy-snippet.caddy" 2>/dev/null || true
	fi

	# Unpack into a staging dir, then rename into place, so a half-extracted release never exists.
	local id stage
	id="$(tar -xzOf "$tgz" ./release.txt 2>/dev/null | sed -n 's/^release=//p' | head -n1)"
	[ -n "$id" ] || die "archive has no release.txt with a release= line"
	case "$id" in *[!0-9A-Za-z._-]*) die "bad release id: $id" ;; esac
	[ ! -e "$RELEASES/$id" ] || die "release $id already exists"
	stage="$RELEASES/.incoming-$id"
	rm -rf -- "${stage:?}"
	mkdir -p "$stage"
	tar -xzf "$tgz" -C "$stage" --no-same-owner --no-same-permissions
	[ -f "$stage/index.html" ] || { rm -rf -- "${stage:?}"; die "archive has no index.html"; }
	chmod -R u=rwX,go=rX "$stage"
	mv -T "$stage" "$RELEASES/$id"
	log "unpacked release $id"

	local previous ok="yes"
	previous="$(current_release)"
	ensure_container "$restart" || ok="no"
	if [ "$ok" = "yes" ]; then
		switch_to "$id"
		verify_inner "$id" || ok="no"
	fi
	if [ "$ok" = "no" ]; then
		if [ "$caddy_changed" = "yes" ] && [ -f "$ROOMTONE_DIR/Caddyfile.web.bak" ]; then
			warn "restoring the previous Caddyfile.web"
			cat "$ROOMTONE_DIR/Caddyfile.web.bak" > "$ROOMTONE_DIR/Caddyfile.web"
			compose up -d --quiet-pull || true
			compose restart "$CONTAINER" || true
		fi
		if [ -n "$previous" ] && [ -d "$RELEASES/$previous" ]; then
			warn "rolling back to $previous"
			switch_to "$previous"
		fi
		if [ "$(current_release)" != "$id" ]; then rm -rf -- "${RELEASES:?}/${id:?}"; fi
		die "release $id failed to go live"
	fi
	prune
	rm -f -- "$tgz"
	verify_public || exit $?
}

cmd_rollback() {
	local target="${1:-}" live
	live="$(current_release)"
	if [ -z "$target" ]; then
		target="$(find "$RELEASES" -mindepth 1 -maxdepth 1 -type d ! -name '.*' -printf '%f\n' | sort | awk -v live="$live" '$0 < live' | tail -n1)"
		[ -n "$target" ] || die "no release older than $live to roll back to"
	fi
	ensure_container
	switch_to "$target"
	verify_inner "$target" || die "rolled-back release $target failed its health check"
	verify_public || exit $?
}

cmd_status() {
	local live
	live="$(current_release)"
	log "directory: $ROOMTONE_DIR"
	if [ -d "$RELEASES" ]; then
		find "$RELEASES" -mindepth 1 -maxdepth 1 -type d ! -name '.*' -printf '%f\n' | sort | while read -r id; do
			if [ "$id" = "$live" ]; then echo "  * $id (live)"; else echo "    $id"; fi
		done
	fi
	docker ps --filter "name=^${CONTAINER}\$" --format '  container: {{.Names}} {{.Status}}' || true
}

case "${1:-}" in
	activate) shift; cmd_activate "$@" ;;
	rollback) shift; cmd_rollback "$@" ;;
	status)   cmd_status ;;
	*) die "usage: $0 activate <site.tgz> [<kit-dir>] | rollback [<release-id>] | status" ;;
esac
