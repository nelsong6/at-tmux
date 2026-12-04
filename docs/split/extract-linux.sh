#!/bin/sh
# The split's last step, proved on Linux (ORD-23): each piece made a repo of its own from a
# head of this branch, side by side in a scratch folder, and each built against the others
# (docs/split/extract.py --build, cargo build -j 4, at the lowest priority).
#
#   sh docs/split/extract-linux.sh <scratch folder> <head> <at-protocol gen/rust folder>
#
# Run from any at-tmux checkout holding the head. It needs git, python3, cargo and what
# the Linux build of this branch needs; nothing is pushed. The last line says which repos
# built, or where it failed.
set -e
[ $# -eq 3 ] || { echo "usage: $0 <scratch folder> <head> <at-protocol gen/rust folder>" >&2; exit 2; }
repo=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$1"
out=$(cd "$1" && pwd)
language=$(cd "$3" && pwd)
exec nice -n 19 python3 -I "$repo/docs/split/extract.py" --repo "$repo" --head "$2" \
	--language "$language" --out "$out" --build
