"""Each piece of at-tmux into a repo of its own, in a scratch folder (ORD-23, split's last step).

Run with python -I. Nothing is pushed and nothing is created on Forgejo: the repos are folders
side by side under OUT, named as the organization's repos will be (platform, sessions, flight,
roles, requests, window, move, ordos), so each one's path dependencies on its neighbours
(`../platform`) stand where its git dependencies by tag will (docs/split/progress.md, "The split's
last step").

    python -I docs/split/extract.py --repo <at-tmux checkout> --head <ref>
        --language <at-protocol gen/rust folder> --out <scratch folder> [--history] [--build]

Without --history each repo is the head's files (git archive), for proving that the pieces build
apart. With --history each piece's repo is a clone of at-tmux run through git filter-repo with
the piece's paths, today's and those its files had before the split moved them, renamed to where
they land, so `git log` and blame carry on across the split; sessions is at-tmux itself, unfiltered
(the hub's ruling: transferred and renamed ordos/sessions), with one commit per piece removing what
that piece took; then the stand-alone change is one commit in each. Each filtered repo's head is
checked against the head's files, path for path and blob for blob, before anything else runs.
--build runs `cargo build -j 4` in each, in the extraction order, at below-normal priority on
Windows, with one target folder for all. With --history, each repo new in the organization
(NEW) then gets one more commit, its first files: README sections, AGENTS.md, .gitignore, a
workspace of its own and its Cargo.lock (TMUX-304).

The language is copied beside the repos as OUT/repos/language/gen, and every Cargo.toml names
it as `../language/gen/rust`, where ordos/language's checkout sits, so no commit names a folder
of the PC that ran this.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tarfile
import io
import textwrap

# The order the extraction runs in: each repo depends only on those before it.
ORDER = ["platform", "sessions", "flight", "roles", "requests", "window", "move", "ordos"]

# Per repo: the head's paths it takes (a trailing / is a folder), each with where it lands ("" is
# the repo's root), and the paths its files had before the split moved them (history only),
# each with where it lands. Every repo also takes EVERY.
SPEC = {
    "platform": {
        "take": [
            ("platform/", ""),
            ("dep/libevent/", "dep/libevent/"),
            ("dep/logline/", "dep/logline/"),
            ("dep/vcpkg-overlay-ports/logline/", "dep/vcpkg-overlay-ports/logline/"),
            ("dep/vendor.sh", "dep/vendor.sh"),
            ("dep/fetch.sh", "dep/fetch.sh"),
            ("config/", "config/"),
            ("wer/", "wer/"),
        ],
        "leave": ["platform/compat/utf8proc.c"],
        "before": [
            ("win32/", "win32/"),
            ("compat/", "compat/"),
            ("osdep-", "osdep-"),
            ("xmalloc.c", "xmalloc.c"),
            ("compat.h", "include/compat.h"),
            ("xmalloc.h", "include/xmalloc.h"),
        ],
    },
    "sessions": {
        "take": [
            ("sessions/", ""),
            ("*.c", ""),
            ("tmux.h", ""),
            ("tmux-protocol.h", ""),
            ("cmd-parse.y", ""),
            ("tmux.1", ""),
            ("include/", "include/"),
            ("tools/", "tools/"),
            ("fuzz/", "fuzz/"),
            ("platform/compat/utf8proc.c", "compat/utf8proc.c"),
            ("dep/utf8proc/", "dep/utf8proc/"),
            ("dep/vendor.sh", "dep/vendor.sh"),
            ("dep/fetch.sh", "dep/fetch.sh"),
            ("README", ""),
            ("CHANGES", ""),
            ("SYNCING", ""),
            ("logo/", "logo/"),
        ],
        "leave": [],
        # No filter: sessions is at-tmux, its whole history kept (sessions()). "take" says where
        # its files land at the stand-alone change; what no piece takes stays where it is.
        "before": [],
    },
    "flight": {
        "take": [
            ("flight/", ""),
            ("docs/flight-record.md", "docs/flight-record.md"),
            ("docs/key-trace.md", "docs/key-trace.md"),
            ("docs/typing-latency.md", "docs/typing-latency.md"),
        ],
        "leave": [],
        "before": [
            ("flight.c", "flight.c"),
            ("key-trace.c", "key-trace.c"),
            ("tty-record.c", "tty-record.c"),
            ("cmd-key-trace.c", "cmd-key-trace.c"),
        ],
    },
    "roles": {
        "take": [("roles/", "")],
        "leave": [],
        "before": [
            (name, name)
            for name in [
                "started.c",
                "at-programs.c",
                "resident.c",
                "listening.c",
                "cmd-start-program.c",
                "cmd-open-outside.c",
                "cmd-role.c",
                "cmd-processes.c",
            ]
        ],
    },
    "requests": {
        "take": [("requests/", "")],
        "leave": [],
        "before": [("server-tool.c", "server-tool.c")],
    },
    # The window link, which joins at-terminal's workspace (ordos/window) as a crate of its own;
    # here a folder of its own stands in for that place.
    "window": {
        "take": [
            ("window/", ""),
            ("dep/at-protocol/", "dep/at-protocol/"),
            ("dep/vcpkg-overlay-ports/at-protocol/", "dep/vcpkg-overlay-ports/at-protocol/"),
            ("docs/at-protocol.md", "docs/at-protocol.md"),
        ],
        "leave": [],
        "before": [
            (name, name)
            for name in ["tty-at.c", "tty-cells.c", "server-window.c", "cmd-raise-window.c"]
        ],
    },
    "move": {
        "take": [("move/", "")],
        "leave": [],
        "before": [
            ("server-move.c", "server-move.c"),
            ("cmd-upgrade-server.c", "cmd-upgrade-server.c"),
        ],
    },
    # The entry, which joins ordos/ordos: the register list and the commands' union (the root
    # crate), the built-in defaults, and the tests that start a real ordos (tests/, regress/).
    "ordos": {
        "take": [
            ("Cargo.toml", ""),
            ("build.rs", ""),
            ("src/", "src/"),
            ("defaults/", "defaults/"),
            ("tests/", "tests/"),
            ("regress/", "regress/"),
            ("docs/built-in-settings.md", "docs/built-in-settings.md"),
        ],
        "leave": [],
        "before": [
            ("at-defaults.c", "defaults/at-defaults.c"),
            ("roles/at-defaults.c", "defaults/at-defaults.c"),
        ],
    },
}

# What every repo takes: tmux's ISC licence, and the C runtime every build links (/MT, as the
# CMake release links it), which a dependency's .cargo/config.toml can't give a repo's own tests.
EVERY = ["COPYING", ".cargo/config.toml"]

# CMakeLists.txt's lists the crates read (ordos-build's cmake_files).
LISTS = ["TMUX_SOURCES", "TMUX_OSDEP_SOURCES", "TMUX_COMPAT_SOURCES", "TMUX_WIN32_SOURCES"]

# The language's path as every Cargo.toml in at-tmux names it (LOCAL ONLY).
LANGUAGE = re.compile(r'at-language = \{ path = "[^"]*" \}')


def remove(path):
    """A folder gone, git's read-only pack files included (Windows refuses to delete those)."""
    import stat

    def writable(func, p, _):
        os.chmod(p, stat.S_IWRITE)
        func(p)

    shutil.rmtree(path, onerror=writable)


def run(args, cwd=None, check=True):
    print("+", " ".join(args), flush=True)
    return subprocess.run(args, cwd=cwd, check=check)


def lands(path, rules):
    """Where a head path lands by a repo's rules, or None if the repo doesn't take it."""
    for src, dst in rules:
        if src == "*.c":
            if "/" not in path and path.endswith(".c"):
                return path
        elif src.endswith("/"):
            if path.startswith(src):
                return dst + path[len(src):]
        elif src.endswith("-"):
            if "/" not in path and path.startswith(src):
                return dst + path[len(src):]
        elif path == src:
            return dst + path.split("/")[-1] if dst.endswith("/") or dst == "" else dst
    return None


def head_files(repo, head):
    out = subprocess.run(
        ["git", "-C", repo, "ls-tree", "-r", "--name-only", head],
        check=True, capture_output=True, text=True,
    ).stdout
    return out.splitlines()


def cmake_lists(text):
    """Each of LISTS: its files, comments dropped."""
    text = text.replace("\r\n", "\n")
    lists = {}
    for name in LISTS:
        start = text.index(f"set({name}\n") + len(name) + 5
        body = text[start:text.index("\n)", start)]
        lists[name] = [
            line.split("#")[0].strip() for line in body.splitlines() if line.split("#")[0].strip()
        ]
    return lists


def sources_cmake(name, lists):
    """The repo's own sources.cmake: CMakeLists.txt's lists cut to the files it takes, by
    where they land (the ordos repo keeps defaults/ as a folder)."""
    rules = SPEC[name]["take"]
    leave = set(SPEC[name]["leave"])
    out = [
        f"# The {name} piece's C files, as at-tmux's CMakeLists.txt listed them (ORD-23): the",
        "# lists ordos-build reads, each holding this repo's files only.",
    ]
    for list_name, files in lists.items():
        mine = [lands(f, rules) for f in files if f not in leave and lands(f, rules) is not None]
        out.append(f"set({list_name}")
        # ordos-build's reader ends a list at a line starting ")" after its first line.
        out.extend(f"\t{f}" for f in mine or ["# none in this repo"])
        out.append(")")
    return "\n".join(out) + "\n"


def archive(repo, head, dest_root):
    """The head's files, via git archive, into dest_root/src."""
    src = os.path.join(dest_root, "src")
    if os.path.exists(src):
        remove(src)
    os.makedirs(src)
    data = subprocess.run(["git", "-C", repo, "archive", head], check=True, capture_output=True).stdout
    with tarfile.open(fileobj=io.BytesIO(data)) as t:
        try:
            t.extractall(src, filter="data")
        except TypeError:  # a Python before tarfile's filters (3.12; Ubuntu 20.04's 3.8)
            t.extractall(src)
    return src


def copy_piece(name, src, files, dest):
    rules = SPEC[name]["take"]
    leave = set(SPEC[name]["leave"])
    for f in files:
        if f in leave:
            continue
        to = lands(f, rules)
        if to is None:
            continue
        target = os.path.join(dest, to)
        os.makedirs(os.path.dirname(target) or dest, exist_ok=True)
        shutil.copy2(os.path.join(src, f), target)
    for f in EVERY:
        os.makedirs(os.path.dirname(os.path.join(dest, f)) or dest, exist_ok=True)
        shutil.copy2(os.path.join(src, f), os.path.join(dest, f))


def blobs(repo, ref):
    """Each file's blob id at ref, by path."""
    out = subprocess.run(
        ["git", "-C", repo, "ls-tree", "-r", ref],
        check=True, capture_output=True, text=True,
    ).stdout
    found = {}
    for line in out.splitlines():
        meta, path = line.split("\t", 1)
        found[path] = meta.split()[2]
    return found


def same_as_head(name, repo, head, dest, files):
    """The filtered repo's head holds exactly the head's files the piece takes, each where it
    lands and with the head's content: history rewriting that lost or kept a file stops the
    extraction here, not at a build that fails for a reason nobody can see."""
    want = {}
    source = blobs(repo, head)
    for f in files:
        to = lands(f, SPEC[name]["take"])
        if to is not None:
            want[to] = source[f]
    for f in EVERY:
        want[f] = source[f]
    have = blobs(dest, "HEAD")
    wrong = sorted(
        [f"missing {p}" for p in want if p not in have]
        + [f"extra {p}" for p in have if p not in want]
        + [f"differs {p}" for p in want if p in have and have[p] != want[p]]
    )
    if wrong:
        sys.exit(f"{name}: the filtered head isn't the head's files:\n  " + "\n  ".join(wrong[:40]))
    print(f"{name}: the filtered head is the head's {len(want)} files", flush=True)


def filter_repo(name, repo, head, dest, files):
    """A clone of at-tmux at head, filtered to the piece's paths with its history."""
    if os.path.exists(dest):
        remove(dest)
    run(["git", "clone", "--no-local", "--no-tags", repo, dest])
    run(["git", "checkout", "-q", "-B", "main", head], cwd=dest)
    # --no-ff: by default, where the filter leaves a merge's first parent an ancestor of its
    # second, filter-repo drops that parent, and the changes the merge carried relative to it
    # are lost. The renames' branch took the crates in by such merges (the split's 647fd64a
    # and c4717250, whose names-side parents touch no platform file), so platform lost its
    # Cargo.toml, lib.rs and ordos-build/Cargo.toml (extract-1, TMUX-304). --prune-degenerate
    # never also keeps them, but with every empty upstream merge (flight 272 commits, not 27).
    # same_as_head() below refuses any repo whose filtered head isn't the head's files.
    args = ["git", "filter-repo", "--force", "--refs", "main", "--no-ff"]
    rules = SPEC[name]["take"] + SPEC[name]["before"]
    seen = set()
    for src, dst in rules:
        if src == "*.c":
            # the root's C files at the head, each by name; their history before the split
            # is the root's too.
            for f in files:
                if "/" not in f and f.endswith(".c") and f not in seen:
                    seen.add(f)
                    args += ["--path", f]
            continue
        if src.endswith("-"):
            args += ["--path-glob", src + "*.c"]
        else:
            args += ["--path", src]
    for f in EVERY:
        args += ["--path", f]
    for src, dst in rules:
        if src in ("*.c",) or src.endswith("-"):
            continue
        if src.endswith("/"):
            if src != dst:
                args += ["--path-rename", f"{src}:{dst}"]
        elif dst not in ("",) and not dst.endswith("/") and dst != src:
            args += ["--path-rename", f"{src}:{dst}"]
    run(args, cwd=dest)
    same_as_head(name, repo, head, dest, files)
    # What the piece leaves to another (platform's compat/utf8proc.c is sessions').
    for f in SPEC[name]["leave"]:
        landed = lands(f, SPEC[name]["take"])
        path = os.path.join(dest, landed)
        if os.path.exists(path):
            run(["git", "rm", "-q", landed], cwd=dest)


def standalone(name, dest, lists, language):
    """The stand-alone change: what Cargo.toml and build.rs become once the piece is a repo."""
    sub = lambda path, f: _edit(os.path.join(dest, path), f)

    with open(os.path.join(dest, "sources.cmake"), "w", newline="\n") as f:
        f.write(sources_cmake(name, lists))

    # Every Cargo.toml: the language beside the piece, where ordos/language's checkout sits
    # (main() puts the given language there), until it is named by its release tag. A path
    # relative to the repo, so the commit names no folder of this PC.
    lang = "../language/gen/rust"
    for folder, _, names in os.walk(dest):
        if ".git" in folder.split(os.sep) or "dep" in folder.split(os.sep):
            continue
        manifest = os.path.join(folder, "Cargo.toml")
        if "Cargo.toml" in names and LANGUAGE.search(open(manifest, encoding="utf-8").read()):
            sub(os.path.relpath(manifest, dest),
                lambda t: LANGUAGE.sub(f'at-language = {{ path = "{lang}" }}', t))

    if name == "platform":
        # The helper every piece builds its C with: the piece's own folder is its repo's root,
        # and its lists are its sources.cmake, holding its files only.
        def helper(t):
            t = r(t, """    dir.parent()
        .expect("a piece's folder is in the repo")
        .to_path_buf()""", "    dir")
            t = r(t, 'root.join("CMakeLists.txt")', 'root.join("sources.cmake")')
            t = r(t, '.expect("CMakeLists.txt")', '.expect("sources.cmake")')
            return r(t, """    let prefix = format!("{folder}/");
    cmake_files(root, |file| file.starts_with(&prefix))""", """    let _ = folder;
    cmake_files(root, |_| true)""")
        sub("ordos-build/src/lib.rs", helper)
        sub("Cargo.toml", lambda t: '[workspace]\nmembers = [".", "ordos-build", "wer"]\n\n' + t)
        sub("build.rs", lambda t: r(r(t, 'root.join("platform")', "root.clone()"),
                                    '"platform/', '"'))
        sub("wer/build.rs", lambda t: r(t, '.join("platform")', ""))
    elif name == "sessions":
        sub("build.rs", lambda t: r(t, '"platform/compat/utf8proc.c"', '"compat/utf8proc.c"'))
    elif name in ("flight", "roles", "requests", "window", "move"):
        sub("build.rs", lambda t: r(r(t, f'root.join("{name}")', "root.clone()"),
                                    f'"{name}/', '"') if f'"{name}/' in t
            else r(t, f'root.join("{name}")', "root.clone()"))
    elif name == "ordos":
        def entry(t):
            t = r(t, 'path = "platform/ordos-build"', 'path = "../platform/ordos-build"')
            for piece in ORDER[:-1]:
                t = r(t, f'path = "{piece}"', f'path = "../{piece}"')
            t2 = re.sub(r"\[workspace\]\n(#[^\n]*\n)*members = \[[^\]]*\]\n", "", t)
            if t2 == t:
                sys.exit("the entry's Cargo.toml has no workspace to drop")
            return t2
        sub("Cargo.toml", entry)


def r(text, old, new):
    """text with old replaced by new, refusing if old isn't there (a stand-alone change that
    silently did nothing would leave the repo reaching outside itself)."""
    if old not in text:
        sys.exit(f"the stand-alone change expected {old!r}")
    return text.replace(old, new)


def _edit(path, change):
    with open(path, encoding="utf-8", newline="") as f:
        text = f.read().replace("\r\n", "\n")
    with open(path, "w", encoding="utf-8", newline="") as f:
        f.write(change(text))


def build(dest, target):
    env = dict(os.environ, CARGO_TARGET_DIR=target)
    args = ["cargo", "build", "-j", "4"]
    print("+", " ".join(args), "in", dest, flush=True)
    flags = 0x00004000 if os.name == "nt" else 0  # BELOW_NORMAL_PRIORITY_CLASS
    p = subprocess.run(args, cwd=dest, env=env, creationflags=flags)
    return p.returncode


# Files more than one repo takes: sessions keeps its copy when the others leave.
SHARED = {"dep/vendor.sh", "dep/fetch.sh"}


def sessions(repo, head, dest, files, owner, src, history):
    """ordos/sessions is at-tmux itself (the hub's ruling: transferred and renamed, so its
    history and its merge base with upstream tmux stay as they are, and nothing is filtered):
    the other pieces leave it, one removal commit each in the extraction order, and what is no
    piece's stays. The stand-alone change then puts sessions' crate at the root."""
    if os.path.exists(dest):
        remove(dest)
    if history:
        run(["git", "clone", "--no-local", "--no-tags", repo, dest])
        run(["git", "checkout", "-q", "-B", "main", head], cwd=dest)
        for piece in ORDER:
            if piece == "sessions":
                continue
            leaving = [f for f in files if owner.get(f) == piece and f not in SHARED]
            listed = os.path.join(dest, ".git", "leaving")
            with open(listed, "w", newline="\n") as f:
                f.write("\n".join(leaving) + "\n")
            run(["git", "rm", "-q", "--pathspec-from-file", listed], cwd=dest)
            run(["git", "commit", "-q",
                 "-m", f"The {piece} piece leaves for ordos/{piece}, with its history (ORD-23)"],
                cwd=dest)
        # Sessions' crate to the root, and the utf8proc adapter only it compiles.
        for f in files:
            if f.startswith("sessions/"):
                run(["git", "mv", f, f[len("sessions/"):]], cwd=dest)
        os.makedirs(os.path.join(dest, "compat"), exist_ok=True)
        run(["git", "mv", "platform/compat/utf8proc.c", "compat/utf8proc.c"], cwd=dest)
        return
    os.makedirs(dest)
    for f in files:
        if owner.get(f) not in (None, "sessions") and f not in SHARED:
            continue
        to = lands(f, SPEC["sessions"]["take"]) or f
        target = os.path.join(dest, to)
        os.makedirs(os.path.dirname(target) or dest, exist_ok=True)
        shutil.copy2(os.path.join(src, f), target)


# The repos the extraction makes new in the organization (ordos/sessions is at-tmux itself;
# the window link joins ordos/window and the entry ordos/ordos), each given its first files.
NEW = ["platform", "flight", "roles", "requests", "move"]

# Each new repo's pieces of ours: what it builds against, and what builds against it.
USES = {
    "platform": ([], ["sessions", "flight", "roles", "requests", "window", "move", "ordos"]),
    "flight": (["platform", "sessions"], ["ordos"]),
    "roles": (["platform", "sessions", "language"], ["window", "move", "ordos"]),
    "requests": (["platform", "sessions", "language"], ["move", "ordos"]),
    "move": (["platform", "sessions", "roles", "requests", "window", "language"], ["ordos"]),
}

# What the piece's own crate is, in a line, after its README's opening paragraph.
SHAPE = {
    "platform": "A workspace of three crates: `ordos-platform` (this folder: the C above, "
                "libevent and logline from `dep/`), `ordos-build` (the helper every piece "
                "compiles its C with: the compile configuration from `config/`, the lists from "
                "each repo's `sources.cmake`) and `ordos-wer` (`wer/`, the crash helper DLL "
                "ordos ships beside ordos.exe).",
    "flight": "One crate, `ordos-flight`: this folder's C, compiled with `ordos-build` against "
              "the public headers of the pieces it builds against.",
    "roles": "One crate, `ordos-roles`: this folder's C, compiled with `ordos-build`; its public "
             "header is `include/ordos/`.",
    "requests": "One crate, `ordos-requests`: this folder's C, compiled with `ordos-build`; its "
                "public header is `include/ordos/`.",
    "move": "One crate, `ordos-move`: this folder's C, compiled with `ordos-build` against "
            "every piece's public headers.",
}


def repo_files(name, dest):
    """A new repo's first files beyond its code: README sections, AGENTS.md, .gitignore,
    and, for a single crate, a workspace of its own so cargo never looks above the checkout."""
    uses, used_by = USES[name]
    org = "https://forgejo.romaine.life/ordos"
    link = lambda p: f"[ordos/{p}]({org}/{p})"
    readme = os.path.join(dest, "README.md")
    with open(readme, encoding="utf-8") as f:
        opening = f.read().rstrip("\n")
    # The opening paragraph names at-tmux's design document by a path that isn't in this repo.
    opening = opening.replace("docs/split/interfaces.md", "ordos's docs/split/interfaces.md")
    def listed(items):
        items = [link(p) for p in items]
        return items[0] if len(items) == 1 else ", ".join(items[:-1]) + " and " + items[-1]

    builds = listed(uses) if uses else "nothing of ours"
    users = listed(used_by) + (" builds" if len(used_by) == 1 else " build")
    if name == "platform":
        building = "It names nothing of ours, so it builds on its own:"
    else:
        building = ("Its neighbours are named by path (`../platform`, `../language/gen/rust`) "
                    "until each has a\nrelease tag; until then build it with its neighbours' "
                    "checkouts beside it, named as the\norganization's repos are:")
    if name == "platform":
        reach = ("reaches it only through its public headers (`include/ordos/`, "
                 "`include/compat.h`, `include/xmalloc.h`): it calls nothing of ours above it.")
    elif os.path.isdir(os.path.join(dest, "include", "ordos")):
        reach = ("reaches it only through its public header (`include/ordos/`) and the "
                 f"registrations it makes when the entry calls `{name}_register`.")
    else:
        reach = ("reaches it only through the registrations it makes when the entry calls "
                 f"`{name}_register`: it has no public header.")
    fits = textwrap.fill(
        "ordos is one program, `ordos.exe`, built from pieces that are repos of their own. This "
        f"one builds against {builds}; {users} against it. Another piece {reach}", 95,
        break_long_words=False, break_on_hyphens=False)
    text = f"""{opening}

{textwrap.fill(SHAPE[name], 95)}

## How it fits

{fits}

Its history is at-tmux's: the repo was extracted from
[nelsong6/at-tmux](https://forgejo.romaine.life/nelsong6/at-tmux) (now ordos/sessions) with
`git filter-repo`, each file on the name it had before the split moved it, so `git log` and
blame read through the split, and the commit messages keep their work packages (TMUX-, ATT-,
ORD-). The extraction is `docs/split/extract.py` on at-tmux's `ord-23-extract` branch.

## Building and testing

{building}

    cargo build -j 4

It has no tests of its own: every test needs the whole program, so the Rust tests and the
regress scripts run in [ordos/ordos](https://forgejo.romaine.life/ordos/ordos), which links
every piece. Its own CI (the `ci-rust` suite, Linux and Windows) formats, lints and builds it.

## Releases

A library (`release-module`): a merge that changes the code takes the next `vX.Y.N` tag and
publishes its source; no PC installs it. merge-queue (`anvil-cargo`) bumps the `tag = "…"` of
every repo that takes it, and a change to a public header that spans pieces lands with theirs
as one set (`anvil-sets`).

## Licence

ISC, as tmux's: [COPYING](COPYING).
"""
    with open(readme, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)

    agents = f"""# Working on ordos/{name}

This is the {name} piece of ordos (README.md): one of the repos `ordos.exe` is built from,
whose entry and tests are ordos/ordos.

- Public headers (`include/ordos/`) are the piece's interface. A change to one is a change to
  every piece that reads it: open those repos' pull requests together and link them as
  dependencies, so they land as one set.
- Build with `cargo build -j 4` with the neighbours' checkouts beside this one (README,
  Building and testing). Keep jobs capped on a PC in use.
- No tests live here. A change's proof is ordos/ordos's tests run against it: its Rust tests
  and its regress scripts.
- Never end a process by image name on any PC: end only what you started, by the PID you
  recorded.
- Its files keep the names they had in at-tmux before the split, so blame and `git log
  --follow` read through it; don't rename a file without a reason of its own.
"""
    with open(os.path.join(dest, "AGENTS.md"), "w", encoding="utf-8", newline="\n") as f:
        f.write(agents)

    with open(os.path.join(dest, ".gitignore"), "w", newline="\n") as f:
        f.write("/target/\n")

    if name != "platform":  # platform's Cargo.toml has its workspace already (standalone())
        _edit(os.path.join(dest, "Cargo.toml"),
              lambda t: t.rstrip("\n") + "\n\n# A repo of its own: cargo looks no higher "
                                         "than this checkout.\n[workspace]\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", required=True)
    ap.add_argument("--head", required=True)
    ap.add_argument("--language", required=True, help="at-protocol's gen/rust folder")
    ap.add_argument("--out", required=True)
    ap.add_argument("--history", action="store_true")
    ap.add_argument("--build", action="store_true")
    a = ap.parse_args()

    files = head_files(a.repo, a.head)
    src = archive(a.repo, a.head, a.out)
    with open(os.path.join(src, "CMakeLists.txt"), encoding="utf-8") as f:
        lists = cmake_lists(f.read())

    # Every head file lands in exactly one repo, or stays with at-tmux (named below).
    owner = {}
    for name in ORDER:
        for f in files:
            if f in SPEC[name]["leave"]:
                continue
            if lands(f, SPEC[name]["take"]) is not None:
                if f in owner and f not in ("dep/vendor.sh", "dep/fetch.sh"):
                    sys.exit(f"{f}: taken by {owner[f]} and {name}")
                owner.setdefault(f, name)
    stays = sorted(f for f in files if f not in owner and f not in EVERY)
    with open(os.path.join(a.out, "stays-in-sessions.txt"), "w", newline="\n") as f:
        f.write("\n".join(stays) + "\n")
    print(f"{len(files)} files at {a.head}: {len(owner)} are a piece's, {len(stays)} are none's "
          f"and stay in at-tmux, which becomes ordos/sessions (stays-in-sessions.txt)", flush=True)

    repos = os.path.join(a.out, "repos")
    os.makedirs(repos, exist_ok=True)
    # The language beside the pieces, where each Cargo.toml names it (standalone()): its gen/
    # folder, since gen/rust's build compiles gen/c.
    language = os.path.join(repos, "language")
    if os.path.exists(language):
        remove(language)
    shutil.copytree(os.path.dirname(os.path.abspath(a.language)), os.path.join(language, "gen"))
    failed = []
    for name in ORDER:
        dest = os.path.join(repos, name)
        if name == "sessions":
            sessions(a.repo, a.head, dest, files, owner, src, a.history)
        elif a.history:
            filter_repo(name, a.repo, a.head, dest, files)
        else:
            if os.path.exists(dest):
                remove(dest)
            os.makedirs(dest)
            copy_piece(name, src, files, dest)
        standalone(name, dest, lists, a.language)
        if a.history:
            run(["git", "add", "-A"], cwd=dest)
            run(["git", "commit", "-q", "-m", f"The {name} piece stands alone (ORD-23)"],
                cwd=dest)
        if a.build and build(dest, os.path.join(a.out, "target")) != 0:
            failed.append(name)
            break
        if a.history and name in NEW:
            repo_files(name, dest)
            run(["git", "add", "-A"], cwd=dest)
            run(["git", "commit", "-q", "-m",
                 f"The {name} repo's first files: README, AGENTS.md, .gitignore, its own "
                 f"workspace and lock (ORD-23, TMUX-304)"], cwd=dest)
    if a.build:
        print("built: " + ", ".join(n for n in ORDER if n not in failed)
              if not failed else f"FAILED at {failed[0]}", flush=True)
        sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
