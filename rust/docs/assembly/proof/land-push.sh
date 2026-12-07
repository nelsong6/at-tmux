#!/usr/bin/env bash
# Pushes change B's landed mains (ORD-45/73), each to the org Forgejo now has its repo in
# (the ordos -> ix move redirects a moved repo, and a push to the old URL gets a 301).
# Each push is a fast-forward of the remote main; a remote that moved since is refused, not overwritten.
# Usage: land-push.sh [repo ...]   (default: all, ordos last)
S="C:/Users/Nelson/AppData/Local/Temp/claude/45c99bbfe4dfab75/90b67c17-d47b-40c0-8960-4ac69875a4b7/scratchpad"
L="$S/land"
export GIT_TERMINAL_PROMPT=0
repos=("$@")
[ ${#repos[@]} -eq 0 ] && repos=($(awk '$1!="ordos"{print $1}' "$S/land.list") ordos)
for r in "${repos[@]}"; do
  d="$L/$r"
  def=$(git -C "$d" symbolic-ref --short refs/remotes/origin/HEAD | sed 's|origin/||')
  org=$(GIT_TRACE_CURL=1 GIT_TRACE_CURL_NO_DATA=1 git ls-remote "https://forgejo.romaine.life/ordos/$r" HEAD 2>&1 \
        | grep -oE "GET /[a-z0-9_-]+/$r/info" | tail -1 | sed -E 's|GET /([^/]+)/.*|\1|')
  [ -n "$org" ] || org=ordos
  url="https://forgejo.romaine.life/$org/$r"
  # The remote main must still be what this landing was built on.
  base=$(git -C "$d" rev-parse "origin/$def")
  now=$(git ls-remote "$url" "refs/heads/$def" | cut -f1)
  if [ "$now" != "$base" ]; then echo "$r: SKIPPED, $org/$r $def moved to ${now:0:8} (landing built on ${base:0:8})"; continue; fi
  out=$(git -C "$d" push "$url" "HEAD:refs/heads/$def" 2>&1)
  if [ $? -eq 0 ]; then echo "$r: pushed $org/$r $def ${base:0:8} -> $(git -C "$d" rev-parse --short=8 HEAD)"
  else echo "$r: REFUSED $org/$r: $(echo "$out" | grep -vE '^remote: *$' | grep -E 'remote:|error|rejected|denied' | head -3 | tr '\n' ' ')"; fi
done
