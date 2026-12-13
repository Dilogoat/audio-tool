<#
.SYNOPSIS
  Build the roomtone studio image here, copy it to the server and (re)start its container.

.DESCRIPTION
  Builds web/Dockerfile (which also runs the engine tests), sends the image over ssh with
  `docker save | docker load`, installs deploy/app/docker-compose.yml in /opt/roomtone/app and
  runs `docker compose -p roomtone-app up -d`. Only the roomtone-app container is touched.
  /opt/roomtone/app/app.env holds the settings and the Google client secret; it is never
  overwritten. The previous image tag is kept in /opt/roomtone/app/.tag.previous for -Rollback.

  The website's Caddy routes /app, /api and /auth here; that routing ships with deploy.ps1.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][Alias('Host')][string]$ServerHost,
    [string]$User = 'root',
    [switch]$Rollback
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$target = "$User@$ServerHost"
$ssh = @('-o', 'BatchMode=yes', '-o', 'ConnectTimeout=15')
$dir = '/opt/roomtone/app'

function Remote([string]$Command) {
    & ssh @ssh $target $Command | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "remote command failed ($LASTEXITCODE)" }
}

$check = "test -s $dir/app.env && grep -q '^GOOGLE_CLIENT_SECRET=.' $dir/app.env || { echo 'app.env or its GOOGLE_CLIENT_SECRET is missing; see deploy/README.md'; exit 1; }"
if ($Rollback) {
    Remote "$check; cd $dir && t=`$(cat .tag.previous) && APP_TAG=`$t docker compose -p roomtone-app up -d && echo `$t > .tag && echo rolled back to `$t"
    exit 0
}

$commit = (& git -C $repo rev-parse --short HEAD).Trim()
if (& git -C $repo status --porcelain -- web src CMakeLists.txt) { $commit = "$commit-dirty" }
$tag = "$commit-$((Get-Date).ToUniversalTime().ToString('yyyyMMddHHmmss'))"
Write-Host "[app] building roomtone-app:$tag"
& docker build -f (Join-Path $repo 'web/Dockerfile') -t "roomtone-app:$tag" $repo
if ($LASTEXITCODE -ne 0) { throw 'docker build failed' }

Remote "$check; mkdir -p $dir"
$compose = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'app/docker-compose.yml')) -replace "`r`n", "`n"
$compose | & ssh @ssh $target "cat > $dir/docker-compose.yml.new && mv $dir/docker-compose.yml.new $dir/docker-compose.yml"
if ($LASTEXITCODE -ne 0) { throw 'compose upload failed' }

Write-Host '[app] sending the image'
# cmd's pipe keeps the binary stream intact (PowerShell 5 pipes would re-encode it).
& cmd /c "docker save roomtone-app:$tag | ssh -o BatchMode=yes $target docker load"
if ($LASTEXITCODE -ne 0) { throw 'image transfer failed' }

Remote @"
set -e; cd $dir
[ -f .tag ] && cp .tag .tag.previous
APP_TAG=$tag docker compose -p roomtone-app up -d
echo $tag > .tag
for i in `$(seq 1 30); do
  s=`$(docker inspect -f '{{.State.Health.Status}}' roomtone-app 2>/dev/null || true)
  [ "`$s" = healthy ] && { echo '[app] healthy'; break; }
  sleep 2
done
[ "`$s" = healthy ] || { docker logs --tail 30 roomtone-app; exit 1; }
# Keep this image and the previous one.
keep="`$(cat .tag) `$(cat .tag.previous 2>/dev/null || true)"
for t in `$(docker images roomtone-app --format '{{.Tag}}'); do
  case " `$keep " in *" `$t "*) ;; *) docker rmi roomtone-app:`$t >/dev/null || true ;; esac
done
"@
Write-Host "[app] roomtone-app:$tag is running"
