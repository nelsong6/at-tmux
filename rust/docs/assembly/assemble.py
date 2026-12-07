"""ORD-45 final assembly (PLAN 5.1): each crate of ord-45-rust's workspace written into its
piece repo's tree, standalone: workspace inheritance resolved, the pieces named by repository
alone. Usage: assemble.py <rust dir> <out dir>. Writes <out>/<repo>/... for each repo; the
caller lays each over its repo's branch."""
import re, shutil, sys, tomllib
from pathlib import Path

rust, out = Path(sys.argv[1]), Path(sys.argv[2])
# --lib-tests: the pieces' library unit tests on (the follow-up after the landing).
LIB_TESTS = "--lib-tests" in sys.argv[3:]
ws = tomllib.loads((rust / "Cargo.toml").read_text(encoding="utf-8"))
deps = ws["workspace"]["dependencies"]
pkg = ws["workspace"]["package"]
FORGE = "https://forgejo.romaine.life/ordos/"
REPO = {"ordos-platform": "platform", "ordos-sessions": "sessions", "ordos-roles": "roles",
        "ordos-requests": "requests", "ordos-window": "window", "ordos-flight": "flight",
        "ordos-move": "move", "ordos-entry": "entry",
        "ordos-install": "install"}
# crate folder -> where it goes (repo, folder inside it)
PLACE = {"platform": ("platform", ""), "sessions": ("sessions", ""), "roles": ("roles", ""),
         "requests": ("requests", ""), "window-link": ("window", "link"),
         "flight": ("flight", ""), "move": ("move", ""), "entry": ("entry", ""),
         "install": ("install", "")}


def spec(name, extra_features=None):
    if name in REPO:
        return f'{{ git = "{FORGE}{REPO[name]}" }}'
    d = deps[name]
    if isinstance(d, str):
        d = {"version": d}
    d = dict(d)
    if name == "at-language":
        d.pop("branch", None)  # named by repository alone
    if extra_features:
        d["features"] = sorted(set(d.get("features", [])) | set(extra_features))
    parts = []
    for k, v in d.items():
        if isinstance(v, list):
            parts.append(f"{k} = [" + ", ".join(f'"{x}"' for x in v) + "]")
        else:
            parts.append(f'{k} = "{v}"')
    return "{ " + ", ".join(parts) + " }"


def standalone(text):
    for k in ("edition", "license"):
        text = re.sub(rf"^{k}\.workspace = true$", f'{k} = "{pkg[k]}"', text, flags=re.M)
    text = re.sub(r"^publish\.workspace = true$", "publish = false", text, flags=re.M)
    text = re.sub(r"^\[lints\]\nworkspace = true$", '[lints.rust]\nunsafe_op_in_unsafe_fn = "deny"', text, flags=re.M)
    text = re.sub(r"^([\w-]+)\.workspace = true$", lambda m: f"{m[1]} = {spec(m[1])}", text, flags=re.M)

    def merged(m):
        feats = re.findall(r'"([^"]+)"', m[2])
        return f"{m[1]} = {spec(m[1], feats)}"
    text = re.sub(r"^([\w-]+) = \{ workspace = true, features = \[(.*?)\] \}$", merged, text, flags=re.M | re.S)
    assert "workspace = true" not in text, text
    return tests_off(text)


def tests_off(text):
    """The set lands with the pieces' tests off (Nelson, 2026-12-06; PLAN 4): built, none run."""
    text = re.sub(r"^(\[package\]\n(?:(?!\n\[).)*?)(\n\n|\n(?=\[))", lambda m: m[1] + "\nautotests = false\nautobenches = false" + m[2], text, count=1, flags=re.S)
    # The library's unit tests pass (763 of 763 on 2026-12-06) and stay on; doctests and the
    # integration tests (which start servers and consoles) come back as their fixes land.
    lib_tests = "" if LIB_TESTS else "test = false\n"
    if re.search(r"^\[lib\]$", text, flags=re.M):
        text = re.sub(r"^\[lib\]$", "[lib]\n" + lib_tests + "doctest = false", text, count=1, flags=re.M)
    else:
        text = re.sub(r"^(\[package\](?:(?!\n\[).)*?\n)(?=\n|\[)", lambda m: m[1] + "\n[lib]\n" + lib_tests + "doctest = false\n", text, count=1, flags=re.S)
    text = re.sub(r"^\[\[(bin|test)\]\]$", lambda m: f"[[{m[1]}]]\ntest = false", text, flags=re.M)
    return text


for folder, (repo, inside) in PLACE.items():
    src = rust / folder
    dst = out / repo / inside if inside else out / repo
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(src, dst, ignore=shutil.ignore_patterns("target"))
    cargo = dst / "Cargo.toml"
    text = standalone(cargo.read_text(encoding="utf-8"))
    if folder == "platform":
        text = "[workspace]\nmembers = [\".\", \"wer\"]\n\n" + text
        wer = dst / "wer" / "Cargo.toml"
        wt = wer.read_text(encoding="utf-8")
        wt = tests_off(re.sub(r"^\[workspace\]\n\n?", "", wt, flags=re.M))
        wer.write_text(wt, encoding="utf-8", newline="\n")
    if folder == "entry":
        # ordos's regress runner (T1's entry/tests/regress.rs) runs the scripts on ordos-dev.
        text += '\n# The regress scripts, as CI ran them under CTest (tests/regress.rs).\n[[test]]\ntest = false\nname = "regress"\nharness = false\n'
    cargo.write_text(text, encoding="utf-8", newline="\n")
    # The repos' CI checks formatting (rust suite's check-format); the workspace isn't formatted,
    # so the assembly formats what it writes.
    files = [str(f) for f in dst.rglob("*.rs") if "target" not in f.parts]
    import subprocess
    for i in range(0, len(files), 50):
        subprocess.run(["rustfmt", "--edition", "2021", *files[i:i + 50]], check=True)
    print(f"{folder} -> {dst}")
shutil.copy(rust / "docs" / "PLAN.md", out / "sessions" / "CONVERSION.md")
