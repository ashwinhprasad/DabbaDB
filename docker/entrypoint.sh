#!/bin/sh
# Entry point of the user image (docker/Dockerfile.release).
#
# Each command execs its program, so it receives `docker stop`'s SIGTERM and shuts down
# cleanly. Extra arguments go last, and a repeated option overrides the default.
set -e

usage() {
    cat <<'EOF'
DabbaDB

Start the database server:
  docker run -d --name dabbadb-server --network host -v dabbadb-data:/data dabbadb:0.1 server

Start the web UI, then open http://127.0.0.1:8080:
  docker run -d --name dabbadb-web --network host dabbadb:0.1 web

Open a SQL prompt:
  docker run --rm -it --network host dabbadb:0.1 client

Commands: server, web, client, help. Options after a command are passed on to it.
The containers use the host's network. The server (port 7878) and the web UI (port 8080)
listen on 127.0.0.1 only, because there is no authentication or encryption.
EOF
}

command="${1:-help}"
[ "$#" -gt 0 ] && shift

case "$command" in
    server)
        exec dabbadb serve --host 127.0.0.1 --port 7878 --data-dir /data "$@"
        ;;
    web)
        exec dabbadb-web --host 127.0.0.1 --port 8080 --server-host 127.0.0.1 --server-port 7878 "$@"
        ;;
    client)
        exec dabbadb connect --host 127.0.0.1 --port 7878 "$@"
        ;;
    help | -h | --help)
        usage
        ;;
    *)
        echo "Unknown command '$command'." >&2
        usage >&2
        exit 2
        ;;
esac
