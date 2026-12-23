# DabbaDB.ps1: run DabbaDB from its Docker image on Windows.
#
#   powershell -ExecutionPolicy Bypass -File .\DabbaDB.ps1 start
#   powershell -ExecutionPolicy Bypass -File .\DabbaDB.ps1 client
#   powershell -ExecutionPolicy Bypass -File .\DabbaDB.ps1 help
#
# Needs Docker Desktop 4.34 or later with host networking turned on.
# DabbaDB.sh is the Linux version; keep the two in step.
#
# No param() block: arguments such as -c must reach the SQL prompt untouched.

# Stays 'Continue': under 'Stop', Windows PowerShell 5.1 treats anything a program writes
# to a redirected stderr as fatal. Docker calls are checked with $LASTEXITCODE instead.
$ErrorActionPreference = 'Continue'

$Version = '0.1'
$Image = "dabbadb:$Version"
$Archive = "dabbadb-$Version-linux-amd64.tar.gz"
$BaseUrl = "https://github.com/ashwinhprasad/DabbaDB/releases/download/artifacts"
$Server = 'dabbadb-server'
$Web = 'dabbadb-web'
$Volume = 'dabbadb-data'
$WebUrl = 'http://127.0.0.1:8080'
$Run = 'powershell -ExecutionPolicy Bypass -File .\DabbaDB.ps1'

function Stop-WithError($Message) {
    [Console]::Error.WriteLine("DabbaDB: $Message")
    exit 1
}

function Show-Usage {
    Write-Output @"
Usage: $Run COMMAND

  start            start the database server (fetches the image the first time)
  client [ARGS]    open a SQL prompt; -c "SQL" runs statements and exits
  web              start the web UI at $WebUrl
  status           show what is running
  stop             stop the web UI and server; your data is kept
  remove [--data]  remove the containers; --data also deletes the database
  help             show this text
"@
}

function Assert-Docker {
    if (-not (Get-Command docker -ErrorAction SilentlyContinue)) {
        Stop-WithError 'Docker is not installed. See https://docs.docker.com/get-docker/'
    }
    docker info *> $null
    if ($LASTEXITCODE -ne 0) {
        Stop-WithError 'cannot talk to Docker. Is Docker Desktop running?'
    }
}

# Returns 'true' (running), 'false' (stopped) or '' (no such container).
function Get-State($Name) {
    $state = docker container inspect -f '{{.State.Running}}' $Name 2> $null
    if ($LASTEXITCODE -ne 0) { return '' }
    return "$state".Trim()
}

function Get-RemoteFile($Url, $Path) {
    # Windows PowerShell 5.1 may not offer TLS 1.2 on its own, and its progress bar makes
    # large downloads many times slower.
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
    $ProgressPreference = 'SilentlyContinue'
    try {
        Invoke-WebRequest -Uri $Url -OutFile $Path -UseBasicParsing -ErrorAction Stop
    } catch {
        Stop-WithError "download failed: $Url ($($_.Exception.Message))"
    }
}

function Test-Checksum($Path, $ChecksumPath) {
    $expected = ((Get-Content -LiteralPath $ChecksumPath -TotalCount 1) -split '\s+')[0]
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -eq $expected
}

# Loads the image into Docker unless it is already there.
function Get-Image {
    docker image inspect $Image *> $null
    if ($LASTEXITCODE -eq 0) { return }

    $path = Join-Path $PSScriptRoot $Archive
    if (Test-Path -LiteralPath $path) {
        if ((Test-Path -LiteralPath "$path.sha256") -and -not (Test-Checksum $path "$path.sha256")) {
            Stop-WithError "$path does not match its checksum. Delete both files and run again."
        }
    } else {
        Write-Host "Downloading $Archive..."
        try {
            Get-RemoteFile "$BaseUrl/$Archive.sha256" "$path.sha256.part"
            Get-RemoteFile "$BaseUrl/$Archive" "$path.part"
            if (-not (Test-Checksum "$path.part" "$path.sha256.part")) {
                Stop-WithError 'the downloaded image does not match its checksum. Run again.'
            }
            Move-Item -Force -LiteralPath "$path.sha256.part" -Destination "$path.sha256"
            Move-Item -Force -LiteralPath "$path.part" -Destination $path
        } finally {
            # Partial files are removed however the download ends.
            Remove-Item -Force -ErrorAction SilentlyContinue -LiteralPath "$path.part", "$path.sha256.part"
        }
    }

    Write-Host 'Loading the image into Docker...'
    docker load -i $path | Out-Host
    if ($LASTEXITCODE -ne 0) { Stop-WithError "docker load failed for $path" }
}

# Starts a container, or does nothing if it is already running.
function Start-DabbaContainer($Name, $Command, $Options) {
    $state = Get-State $Name
    if ($state -eq 'true') {
        Write-Host "$Name is already running."
        return
    }
    if ($state -eq 'false') {
        docker start $Name | Out-Null
    } else {
        Get-Image
        docker run -d --name $Name --network host @Options $Image $Command | Out-Null
    }
    if ($LASTEXITCODE -ne 0) { Stop-WithError "could not start $Name" }

    # A container that fails (a taken port, say) exits at once: show why.
    Start-Sleep -Seconds 2
    if ((Get-State $Name) -ne 'true') {
        docker logs --tail 20 $Name | Out-Host
        Stop-WithError "$Name stopped right after starting; its log is above."
    }
    Write-Host "$Name started."
}

function Assert-Server {
    if ((Get-State $Server) -ne 'true') {
        Stop-WithError "the server is not running. Start it with: $Run start"
    }
}

# True if the web UI answers from Windows itself, which needs host networking.
function Test-WebUi {
    foreach ($attempt in 1..5) {
        try {
            Invoke-WebRequest -Uri "$WebUrl/api/health" -UseBasicParsing -TimeoutSec 2 -ErrorAction Stop | Out-Null
            return $true
        } catch {
            Start-Sleep -Seconds 1
        }
    }
    return $false
}

function Stop-DabbaContainers {
    foreach ($name in $Web, $Server) {
        if ((Get-State $name) -eq 'true') {
            docker stop $name | Out-Null
            if ($LASTEXITCODE -ne 0) { Stop-WithError "could not stop $name" }
            Write-Host "$name stopped."
        }
    }
}

function Remove-Dabba($Options, $Piped) {
    $data = $false
    if ($Options.Count -gt 0) {
        if ($Options.Count -gt 1 -or $Options[0] -ne '--data') {
            Stop-WithError "unknown option '$Options' for remove"
        }
        $data = $true
    }

    if ($data) {
        $question = 'This permanently deletes every table in the database. Type yes to continue'
        if ($Piped.Count -gt 0) {
            Write-Host "${question}: $($Piped[0])"
            $answer = $Piped[0]
        } else {
            $answer = Read-Host $question
        }
        if ($answer -cne 'yes') { Stop-WithError 'nothing was removed.' }
    }

    # Stop first, so the server flushes; `docker rm -f` would kill it.
    Stop-DabbaContainers
    foreach ($name in $Web, $Server) {
        if ((Get-State $name) -ne '') {
            docker rm $name | Out-Null
            if ($LASTEXITCODE -ne 0) { Stop-WithError "could not remove $name" }
            Write-Host "$name removed."
        }
    }

    if ($data) {
        docker volume inspect $Volume *> $null
        if ($LASTEXITCODE -eq 0) {
            docker volume rm $Volume | Out-Null
            if ($LASTEXITCODE -ne 0) { Stop-WithError "could not delete the volume $Volume" }
            Write-Host 'Database deleted.'
        }
    }
}

# Text piped into the script, which includes a redirected stdin under `powershell -File`.
$piped = @()
if ($MyInvocation.ExpectingInput) { $piped = @($input) }

$command = 'help'
$rest = @()
if ($args.Count -gt 0) { $command = $args[0] }
if ($args.Count -gt 1) { $rest = @($args[1..($args.Count - 1)]) }

if ($command -in 'help', '-h', '--help') {
    Show-Usage
    exit 0
}
if ($command -notin 'start', 'client', 'web', 'status', 'stop', 'remove') {
    [Console]::Error.WriteLine("DabbaDB: unknown command '$command'.")
    Show-Usage
    exit 2
}

Assert-Docker

switch ($command) {
    'start' {
        Start-DabbaContainer $Server 'server' @('-v', "${Volume}:/data")
        Write-Host "Open a SQL prompt with: $Run client"
    }
    'client' {
        Assert-Server
        if ($piped.Count -gt 0) {
            # Windows PowerShell 5.1 would otherwise send the SQL on as ASCII.
            $OutputEncoding = New-Object System.Text.UTF8Encoding($false)
            $piped | docker run --rm -i --network host $Image client @rest
        } elseif ([Console]::IsInputRedirected) {
            docker run --rm -i --network host $Image client @rest
        } else {
            docker run --rm -it --network host $Image client @rest
        }
        exit $LASTEXITCODE
    }
    'web' {
        Assert-Server
        Start-DabbaContainer $Web 'web' @()
        if (Test-WebUi) {
            Write-Host "Web UI: $WebUrl"
        } else {
            Stop-WithError ("the web UI started but $WebUrl does not answer. In Docker Desktop, turn on " +
                'Settings > Resources > Network > Enable host networking, apply and restart, ' +
                "then run: $Run remove  and start again.")
        }
    }
    'status' {
        foreach ($name in $Server, $Web) {
            $text = switch (Get-State $name) {
                'true' { 'running' }
                'false' { 'stopped' }
                default { 'not created' }
            }
            Write-Output "${name}: $text"
        }
    }
    'stop' { Stop-DabbaContainers }
    'remove' { Remove-Dabba $rest $piped }
}
exit 0
