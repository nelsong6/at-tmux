#!/bin/bash
# ORD-45 final assembly (PLAN 5.1): each piece repo's ord-45-assembly branch, its default branch
# with the C removed and the Rust crate from assemble.py's output laid in. Commits; pushes with
# --push. Usage: branches.sh <asm dir> [--push]
set -euo pipefail
asm=$1
push=${2:-}
msg="The piece in Rust (ORD-45 final assembly, PLAN 5.1): the crate converted on ordos/sessions' ord-45-rust replaces this repo's C; the pieces are named by repository alone

Claude-Session: https://claude.ai/code/session_016H2VXZ7FbD9XZmc5SaW137"

keep_common=".cargo .gitignore AGENTS.md COPYING README.md"
declare -A keep=(
  [platform]="$keep_common"
  [roles]="$keep_common"
  [requests]="$keep_common"
  [move]="$keep_common"
  [flight]="$keep_common docs"
  [sessions]=".cargo .gitignore .gitattributes AGENTS.md CLAUDE.md COPYING docs"
)

for repo in platform sessions roles requests flight move window; do
  src=/d/repos/$repo
  git -C "$src" fetch -q origin
  base=$(git -C "$src" symbolic-ref --short refs/remotes/origin/HEAD)
  wt=$src/.claude/worktrees/ord-45-assembly
  if [ -d "$wt" ]; then
    git -C "$wt" checkout -q -B ord-45-assembly "$base"
  else
    git -C "$src" worktree add -q -B ord-45-assembly "$wt" "$base"
  fi
  if [ "$repo" = window ]; then
    git -C "$wt" rm -rq link
    mkdir -p "$wt/link"
    cp -r "$asm/window/link/." "$wt/link/"
    # The window repo's own rustfmt settings (its rustfmt.toml), not the assembly's.
    (cd "$wt" && find link -name "*.rs" | xargs rustfmt --edition 2021)
  else
    for f in $(git -C "$wt" ls-tree --name-only HEAD); do
      case " ${keep[$repo]} " in *" $f "*) ;; *) git -C "$wt" rm -rq "$f" ;; esac
    done
    cp -r "$asm/$repo/." "$wt/"
  fi
  git -C "$wt" add -A
  git -C "$wt" commit -q -m "$msg"
  if [ "$repo" = window ]; then
    # Carried in #74: window#73's icon commits and the sorted config keys (ORD-45, ORD-60);
    # the lock stays main's.
    git -C "$wt" cherry-pick 2ce849aa 6c4a2960 2b69ec83 >/dev/null
    git -C "$wt" checkout -q "$base" -- Cargo.lock
    git -C "$wt" commit -q -m "Cargo.lock stays main's" || true
    # Rio's C API crates go (no C in the world); its lock follows the branch's graph.
    git -C "$wt" cherry-pick -X theirs 4deb8679 >/dev/null
  fi
  echo "$repo: $(git -C "$wt" log --oneline -1 | cut -c1-9) on $base"
  if [ "$push" = --push ]; then
    git -C "$wt" push -q -f origin ord-45-assembly 2>&1 | grep -v '^remote' || true
  fi
done
