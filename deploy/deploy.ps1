<#
.SYNOPSIS
  Deploy the roomtone website (docs/) to the server from Windows, using the built-in OpenSSH
  client (ssh/scp) and tar.

.DESCRIPTION
  Packs docs/ (plus a release.txt stamp) into a tarball, uploads it with the hosting kit to /tmp
  on the server, then runs remote-deploy.sh there (via sudo -n when the user is not root). The
  remote script unpacks the release to /opt/roomtone/site/releases/<id>/, atomically repoints
  /opt/roomtone/site/current, runs `docker compose -p roomtone up -d`, checks http://roomtone-web/
  inside the roomtone_edge network (rolling back automatically if that fails), keeps the last 5
  releases and checks the public URL. Finally this script checks the public URL itself.

  Exit codes: 0 ok, 1 failed (previous release still live), 2 live internally but the public
  check failed (DNS / front proxy not ready).

.EXAMPLE
  .\deploy\deploy.ps1 -Host 203.0.113.10
.EXAMPLE
  .\deploy\deploy.ps1 -Host 203.0.113.10 -User deploy -KeyPath $HOME\.ssh\id_ed25519
.EXAMPLE
  .\deploy\deploy.ps1 -Host 203.0.113.10 -Rollback            # previous release
.EXAMPLE
  .\deploy\deploy.ps1 -Host 203.0.113.10 -Rollback -ReleaseId 20261205T120000Z
.EXAMPLE
  .\deploy\deploy.ps1 -Host 203.0.113.10 -Status
#>
[CmdletBinding(DefaultParameterSetName = 'Deploy')]
param(
    # $Host is a read-only automatic variable in PowerShell, so the value lands in $ServerHost.
    [Parameter(Mandatory = $true)][Alias('Host')][string]$ServerHost,
    [string]$User = 'root',
    [string]$KeyPath,
    [int]$Port = 22,
    [string]$PublicUrl = 'https://audio-tool.sytes.net/',
    # Extra ssh/scp options, e.g. -SshOption '-o','UserKnownHostsFile=C:\keys\known_hosts'
    [string[]]$SshOption = @(),
    [Parameter(ParameterSetName = 'Rollback', Mandatory = $true)][switch]$Rollback,
    [Parameter(ParameterSetName = 'Rollback')][string]$ReleaseId,
    [Parameter(ParameterSetName = 'Status', Mandatory = $true)][switch]$Status
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

foreach ($tool in 'ssh', 'scp', 'tar') {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
        throw "$tool not found. Install the Windows OpenSSH client (Settings > Apps > Optional features)."
    }
}

$deployDir = $PSScriptRoot
$repoDir = Split-Path -Parent $deployDir
$docsDir = Join-Path $repoDir 'docs'

$sshOpts = @('-p', "$Port", '-o', 'BatchMode=yes', '-o', 'ConnectTimeout=15', '-o', 'ServerAliveInterval=15')
$scpOpts = @('-P', "$Port", '-o', 'BatchMode=yes', '-o', 'ConnectTimeout=15', '-q')
if ($KeyPath) {
    if (-not (Test-Path $KeyPath)) { throw "Key file not found: $KeyPath" }
    $sshOpts += @('-i', $KeyPath, '-o', 'IdentitiesOnly=yes')
    $scpOpts += @('-i', $KeyPath, '-o', 'IdentitiesOnly=yes')
}
if ($SshOption) { $sshOpts += $SshOption; $scpOpts += $SshOption }
$target = "$User@$ServerHost"
$sudo = if ($User -eq 'root') { '' } else { 'sudo -n ' }
$remoteEnv = "PUBLIC_URL='$PublicUrl'"

# Write text with LF endings and no BOM, so bash on the server can run it.
function Write-LfFile([string]$Source, [string]$Destination) {
    $text = [System.IO.File]::ReadAllText($Source) -replace "`r`n", "`n"
    [System.IO.File]::WriteAllText($Destination, $text, [System.Text.UTF8Encoding]::new($false))
}

function Invoke-Remote([string]$Command) {
    # Send remote output to the console so only the exit code is returned.
    & ssh @sshOpts $target $Command | Out-Host
    return $LASTEXITCODE
}

$work = Join-Path ([System.IO.Path]::GetTempPath()) ("roomtone-deploy-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
try {
    $kit = Join-Path $work 'kit'
    New-Item -ItemType Directory -Path $kit | Out-Null
    foreach ($f in 'docker-compose.yml', 'Caddyfile.web', 'remote-deploy.sh', 'frontproxy-snippet.caddy') {
        Write-LfFile (Join-Path $deployDir $f) (Join-Path $kit $f)
    }

    if ($PSCmdlet.ParameterSetName -ne 'Deploy') {
        $remoteTmp = "/tmp/roomtone-ctl-" + [guid]::NewGuid().ToString('N').Substring(0, 12)
        if ((Invoke-Remote "mkdir -m 700 '$remoteTmp'") -ne 0) { throw "ssh to $target failed" }
        & scp @scpOpts (Join-Path $kit 'remote-deploy.sh') "${target}:$remoteTmp/remote-deploy.sh"
        if ($LASTEXITCODE -ne 0) { throw "scp failed" }
        $action = if ($Status) { 'status' } else { "rollback $ReleaseId".Trim() }
        $code = Invoke-Remote "${sudo}env $remoteEnv bash '$remoteTmp/remote-deploy.sh' $action; rc=`$?; rm -rf -- '$remoteTmp'; exit `$rc"
        exit $code
    }

    if (-not (Test-Path (Join-Path $docsDir 'index.html'))) { throw "docs/index.html not found" }

    $releaseId = (Get-Date).ToUniversalTime().ToString("yyyyMMdd'T'HHmmss'Z'")
    $commit = (& git -C $repoDir rev-parse --short HEAD 2>$null)
    if (-not $commit) { $commit = 'unknown' }
    if (& git -C $repoDir status --porcelain -- docs 2>$null) { $commit = "$commit-dirty" }

    $site = Join-Path $work 'site'
    Copy-Item -Path $docsDir -Destination $site -Recurse
    [System.IO.File]::WriteAllText((Join-Path $site 'release.txt'), "release=$releaseId`ncommit=$commit`n", [System.Text.UTF8Encoding]::new($false))
    $tgz = Join-Path $work 'site.tgz'
    & tar -C $site -czf $tgz .
    if ($LASTEXITCODE -ne 0) { throw "tar failed" }

    $remoteTmp = "/tmp/roomtone-deploy-$releaseId"
    Write-Host "[deploy] release $releaseId ($commit) -> $target"
    if ((Invoke-Remote "mkdir -m 700 '$remoteTmp'") -ne 0) { throw "ssh to $target failed" }
    & scp @scpOpts -r $tgz $kit "${target}:$remoteTmp/"
    if ($LASTEXITCODE -ne 0) { throw "scp upload failed" }

    $code = Invoke-Remote "${sudo}env $remoteEnv bash '$remoteTmp/kit/remote-deploy.sh' activate '$remoteTmp/site.tgz' '$remoteTmp/kit'"
    Invoke-Remote "${sudo}rm -rf -- '$remoteTmp'" | Out-Null

    if ($code -eq 1) { Write-Error "[deploy] FAILED: release not activated (previous release still live)"; exit 1 }
    if ($code -ne 0 -and $code -ne 2) { Write-Error "[deploy] FAILED with status $code"; exit $code }

    # Independent public check from this machine.
    $url = $PublicUrl.TrimEnd('/') + '/release.txt'
    try {
        $resp = Invoke-WebRequest -Uri $url -UseBasicParsing -TimeoutSec 20 -Headers @{ 'Cache-Control' = 'no-cache' }
        if ($resp.Content -match "(?m)^release=$releaseId$") {
            Write-Host "[deploy] OK: $PublicUrl serves release $releaseId"
            exit 0
        }
        Write-Warning "[deploy] $PublicUrl answered but serves: $($resp.Content.Trim())"
    } catch {
        Write-Warning "[deploy] $url failed: $($_.Exception.Message)"
    }
    Write-Warning "[deploy] The release is live behind the proxy; check DNS / front proxy (deploy/README.md)."
    exit 2
}
finally {
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}
