#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/.."
work=$(mktemp -d /tmp/vimsync-race.XXXXXX)

# Keep the test separate from the user's tmux sessions and previous runs.
race_tmux() {
    tmux -S "$work/socket" -f /dev/null "$@"
}

cleanup() {
    race_tmux kill-server 2>/dev/null || true
    rm -r -- "$work"
}
trap cleanup EXIT

wait_for() {
    for attempt in {1..100}; do
        if "$@"; then
            return
        fi
        sleep 0.05
    done
    echo "Timed out waiting for $*" >&2
    exit 1
}

buffer_loaded() {
    race_tmux capture-pane -p -t "race:$1" | grep -qx 'second'
}

mkdir "$work/share"
file="$work/share/notes.txt"
printf 'first\nsecond\n' > "$file"
race_tmux new-session -d -s race -n server \
    "exec ./build/vimsync-server -p 0 '$work/share' > '$work/server.log'"
wait_for test -s "$work/server.log"
port=$(awk '/^VimSync listening/ {print $6 + 0}' "$work/server.log")

for editor in a b; do
    race_tmux new-window -d -t race -n "$editor" env HOME="$work" TMPDIR="$work" \
        VIMINIT='set nomore shortmess+=I viminfofile=NONE' \
        ./build/vimsync "127.0.0.1:$port:$file"
done
wait_for buffer_loaded a
wait_for buffer_loaded b

# Append to different lines, sending each editor's 30 keys in one burst.
race_tmux send-keys -t race:a ggA
race_tmux send-keys -t race:b GA
race_tmux send-keys -t race:a -N 30 -l A
race_tmux send-keys -t race:b -N 30 -l B

# Vim only writes the marker after :write finishes.
for editor in a b; do
    race_tmux send-keys -t "race:$editor" Escape \
        ":write | call writefile(['saved'], '$work/$editor.saved')" Enter
done
wait_for test -s "$work/a.saved"
wait_for test -s "$work/b.saved"

printf 'A kept %s/30\n' "$(tr -cd A < "$file" | wc -c)"
printf 'B kept %s/30\n' "$(tr -cd B < "$file" | wc -c)"
printf 'Draft files: %s\n' "$(find "$work" -name 'vimsync-draft-*' | wc -l)"
printf 'Conflict copies: %s\n' "$(find "$work/share" -name 'conflict-*' | wc -l)"
