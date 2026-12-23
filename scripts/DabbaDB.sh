#!/usr/bin/env bash
# DabbaDB.sh: run DabbaDB from its Docker image on Linux and macOS.
#
# macOS needs Docker Desktop 4.34 or later with host networking turned on.
# Stick to what bash 3.2 offers: it is the bash that macOS ships.
#
#   bash DabbaDB.sh start     start the server (fetches the image the first time)
#   bash DabbaDB.sh client    open a SQL prompt
#   bash DabbaDB.sh help      every command
#
# DabbaDB.ps1 is the Windows version; keep the two in step.
set -euo pipefail

VERSION=0.1
IMAGE="dabbadb:$VERSION"
ARCHIVE="dabbadb-$VERSION-linux-amd64.tar.gz"
BASE_URL="https://github.com/ashwinhprasad/DabbaDB/releases/download/artifacts"
SERVER=dabbadb-server
WEB=dabbadb-web
VOLUME=dabbadb-data
WEB_URL=http://127.0.0.1:8080
SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)

die() {
    echo "DabbaDB: $*" >&2
    exit 1
}

usage() {
    cat <<EOF
Usage: bash DabbaDB.sh COMMAND

  start            start the database server (fetches the image the first time)
  client [ARGS]    open a SQL prompt; -c "SQL" runs statements and exits
  web              start the web UI at $WEB_URL
  status           show what is running
  stop             stop the web UI and server; your data is kept
  remove [--data]  remove the containers; --data also deletes the database
  help             show this text
EOF
}

need_docker() {
    command -v docker >/dev/null 2>&1 ||
        die "Docker is not installed. See https://docs.docker.com/get-docker/"
    docker info >/dev/null 2>&1 ||
        die "cannot talk to Docker. Is it running, and may your user use it (try 'docker info')?"
}

# Prints "true" (running), "false" (stopped) or nothing (no such container).
state() {
    docker container inspect -f '{{.State.Running}}' "$1" 2>/dev/null || true
}

download() { # URL FILE
    if command -v curl >/dev/null 2>&1; then
        curl -fL --progress-bar -o "$2" "$1"
    elif command -v wget >/dev/null 2>&1; then
        wget -q -O "$2" "$1"
    else
        die "need curl or wget to download. Or save $1 next to this script and run again."
    fi
}

verify() { # FILE CHECKSUM_FILE
    local expected actual
    expected=$(awk '{ print $1; exit }' "$2")
    # macOS has shasum; sha256sum is not there on every version.
    if command -v sha256sum >/dev/null 2>&1; then
        actual=$(sha256sum "$1" | awk '{ print $1 }')
    else
        actual=$(shasum -a 256 "$1" | awk '{ print $1 }')
    fi
    [ "$expected" = "$actual" ]
}

# Loads the image into Docker unless it is already there.
get_image() {
    docker image inspect "$IMAGE" >/dev/null 2>&1 && return

    local archive="$SCRIPT_DIR/$ARCHIVE"
    if [ -f "$archive" ]; then
        if [ -f "$archive.sha256" ]; then
            verify "$archive" "$archive.sha256" ||
                die "$archive does not match its checksum. Delete both files and run again."
        fi
    else
        echo "Downloading $ARCHIVE..."
        # Partial files are removed however the script ends.
        trap 'rm -f "$SCRIPT_DIR/$ARCHIVE.part" "$SCRIPT_DIR/$ARCHIVE.sha256.part"' EXIT
        download "$BASE_URL/$ARCHIVE.sha256" "$archive.sha256.part" ||
            die "download failed: $BASE_URL/$ARCHIVE.sha256"
        download "$BASE_URL/$ARCHIVE" "$archive.part" ||
            die "download failed: $BASE_URL/$ARCHIVE"
        verify "$archive.part" "$archive.sha256.part" ||
            die "the downloaded image does not match its checksum. Run again."
        mv "$archive.sha256.part" "$archive.sha256"
        mv "$archive.part" "$archive"
    fi

    echo "Loading the image into Docker..."
    docker load -i "$archive" || die "docker load failed for $archive"
}

# A container that fails (a taken port, say) exits at once: show why.
check_running() { # NAME
    sleep 2
    if [ "$(state "$1")" != true ]; then
        docker logs --tail 20 "$1" >&2 || true
        die "$1 stopped right after starting; its log is above."
    fi
}

launch() { # NAME COMMAND [docker run options...]
    local name=$1 command=$2
    shift 2
    case "$(state "$name")" in
        true)
            echo "$name is already running."
            return
            ;;
        false)
            docker start "$name" >/dev/null || die "could not start $name"
            ;;
        *)
            get_image
            docker run -d --name "$name" --network host "$@" "$IMAGE" "$command" >/dev/null ||
                die "could not start $name"
            ;;
    esac
    check_running "$name"
    echo "$name started."
}

# True if the web UI answers from the machine itself. On macOS that needs host networking.
web_answers() {
    local attempt
    for attempt in 1 2 3 4 5; do
        curl -fs -m 2 -o /dev/null "$WEB_URL/api/health" && return 0
        sleep 1
    done
    return 1
}

require_server() {
    [ "$(state "$SERVER")" = true ] || die "the server is not running. Start it with: bash DabbaDB.sh start"
}

cmd_start() {
    launch "$SERVER" server -v "$VOLUME:/data"
    echo "Open a SQL prompt with: bash DabbaDB.sh client"
}

cmd_client() {
    require_server
    local tty=-i
    if [ -t 0 ] && [ -t 1 ]; then
        tty=-it
    fi
    exec docker run --rm "$tty" --network host "$IMAGE" client "$@"
}

cmd_web() {
    require_server
    launch "$WEB" web
    if [ "$(uname -s)" = Darwin ] && ! web_answers; then
        die "the web UI started but $WEB_URL does not answer. In Docker Desktop, turn on \
Settings > Resources > Network > Enable host networking, apply and restart, \
then run: bash DabbaDB.sh remove  and start again."
    fi
    echo "Web UI: $WEB_URL"
}

cmd_status() {
    local name
    for name in "$SERVER" "$WEB"; do
        case "$(state "$name")" in
            true) echo "$name: running" ;;
            false) echo "$name: stopped" ;;
            *) echo "$name: not created" ;;
        esac
    done
}

cmd_stop() {
    local name
    for name in "$WEB" "$SERVER"; do
        if [ "$(state "$name")" = true ]; then
            docker stop "$name" >/dev/null || die "could not stop $name"
            echo "$name stopped."
        fi
    done
}

cmd_remove() {
    local data=false answer=""
    case "${1:-}" in
        "") ;;
        --data) data=true ;;
        *) die "unknown option '$1' for remove" ;;
    esac

    if [ "$data" = true ]; then
        printf 'This permanently deletes every table in the database. Type yes to continue: '
        read -r answer || true
        [ "$answer" = yes ] || die "nothing was removed."
    fi

    # Stop first, so the server flushes; `docker rm -f` would kill it.
    cmd_stop
    local name
    for name in "$WEB" "$SERVER"; do
        if [ -n "$(state "$name")" ]; then
            docker rm "$name" >/dev/null || die "could not remove $name"
            echo "$name removed."
        fi
    done

    if [ "$data" = true ] && docker volume inspect "$VOLUME" >/dev/null 2>&1; then
        docker volume rm "$VOLUME" >/dev/null || die "could not delete the volume $VOLUME"
        echo "Database deleted."
    fi
}

command="${1:-help}"
[ "$#" -gt 0 ] && shift

case "$command" in
    help | -h | --help) usage ;;
    start | client | web | status | stop | remove)
        need_docker
        "cmd_$command" "$@"
        ;;
    *)
        echo "DabbaDB: unknown command '$command'." >&2
        usage >&2
        exit 2
        ;;
esac
