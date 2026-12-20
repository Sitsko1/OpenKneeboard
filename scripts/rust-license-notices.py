"""Regenerates section 2 of third-party/LICENSE-Rust-crates.txt: the crates
statically linked into OpenKneeboard-PluginHost.dll.

Usage (from the repository root, after `cargo fetch --locked` in rust/; cargo
runs with --locked, so the notices follow the committed Cargo.lock):
    python scripts/rust-license-notices.py

Section 1 (above the SECTION 2 marker) is kept as is; crates listed there are
skipped. Prints crates whose license or copyright could not be determined.
"""

import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RUST = ROOT / "rust"
NOTICES = ROOT / "third-party" / "LICENSE-Rust-crates.txt"
MARKER = "#" * 72 + "\nSECTION 2: OpenKneeboard-PluginHost.dll\n"
TARGET = "x86_64-pc-windows-msvc"
RULE = "=" * 72
# Crates that ship no license file, and the crate from the same upstream
# repository whose license file covers them.
TEXT_FROM = {"ittapi": "ittapi-sys"}  # both github.com/intel/ittapi

# Licenses whose one canonical text, below, covers every crate using them.
CANONICAL = {"MIT", "Apache-2.0", "Apache-2.0 WITH LLVM-exception"}
# Preferred alternative of an OR, first match wins.
PREFERENCE = ["MIT", "BSD-3-Clause", "ISC", "Zlib", "Apache-2.0"]

MIT_TEXT = """\
Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
"""


def run(*args):
    return subprocess.run(args, cwd=RUST, check=True, capture_output=True, text=True).stdout


def tree(package):
    out = run("cargo", "tree", "--locked", "-p", package, "-e", "normal,no-proc-macro",
              "--target", TARGET, "--prefix", "none", "-f", "{p}")
    crates = set()
    for line in out.splitlines():
        line = line.removesuffix(" (*)")
        m = re.fullmatch(r"(\S+) v(\S+)", line)  # path crates end in "(path)"
        if m:
            crates.add((m.group(1), m.group(2)))
    return crates


def choose(expr):
    """The license OpenKneeboard uses, from an SPDX(-ish) expression."""
    expr = expr.replace("/", " OR ")
    terms = []
    for term in re.split(r"\s+AND\s+", expr):
        alternatives = [a.strip(" ()") for a in re.split(r"\s+OR\s+", term)]
        pick = next((p for p in PREFERENCE if p in alternatives), alternatives[0])
        terms.append(pick)
    return " AND ".join(terms)


def license_files(directory):
    names = re.compile(r"^(LICEN[CS]E|COPYING|COPYRIGHT|NOTICE|UNLICENSE)", re.I)
    files = []
    for path in sorted(directory.iterdir()):
        if names.match(path.name):
            files += sorted(path.iterdir()) if path.is_dir() else [path]
    return [f for f in files if f.is_file()]


TEMPLATE = re.compile(r"\[yyyy\]|\{yyyy\}|<year>|notice|holder|owner|license", re.I)


def copyrights(files):
    lines = []
    for f in files:
        for line in f.read_text(encoding="utf-8", errors="replace").splitlines():
            line = line.strip().lstrip("/#* ").strip()
            if re.match(r"(copyright\b|©|\(c\)\s*\d)", line, re.I) and not TEMPLATE.search(line):
                if line not in lines:
                    lines.append(line)
    return lines


def normalized(text):
    return " ".join(text.split())


def main():
    section1 = NOTICES.read_text(encoding="utf-8").split(MARKER)[0]
    listed = set(re.findall(rf"^{RULE}\n(\S+) (\S+)\nLicense:", section1, re.M))
    crates = sorted(tree("okb-plugin-ffi") - listed)

    meta = json.loads(run("cargo", "metadata", "--locked", "--format-version", "1",
                          "--filter-platform", TARGET))
    packages = {(p["name"], p["version"]): p for p in meta["packages"]}

    blocks, texts, problems = [], {}, []  # texts: normalized -> [text, users]
    for name, version in crates:
        p = packages[(name, version)]
        expr = p.get("license") or ""
        if not expr:
            problems.append(f"{name} {version}: no license expression")
        used = choose(expr) if expr else "UNKNOWN"
        files = license_files(Path(p["manifest_path"]).parent)
        holders = copyrights(files)
        if not holders and p.get("authors"):
            holders = [f"Copyright (c) {', '.join(p['authors'])}"]
        if not holders:
            holders = [f"Copyright (c) The {name} developers"]
            problems.append(f"{name} {version}: no copyright statement or authors")
        block = [RULE, f"{name} {version}", f"License: {expr}",
                 f"OpenKneeboard uses it under: {used}", *holders, RULE]
        if name in TEXT_FROM:
            sibling = next(p for p in meta["packages"] if p["name"] == TEXT_FROM[name])
            files = license_files(Path(sibling["manifest_path"]).parent)
        for f in files:
            text = f.read_text(encoding="utf-8", errors="replace")
            if f.name.upper().startswith("NOTICE"):
                block += ["", f"NOTICE ({f.name}):", "", text.rstrip()]
                continue
            if set(used.split(" AND ")) <= CANONICAL:
                continue  # covered by the canonical texts
            if re.search(r"MIT|APACHE|COPYING|UNLICENSE|COPYRIGHT$", f.name, re.I) \
                    or "GNU GENERAL PUBLIC LICENSE" in text \
                    or re.search(r"GPL", f.name):
                continue  # an alternative not used, or a pointer file
            entry = texts.setdefault(normalized(text), [text.rstrip(), []])
            entry[1].append(f"{name} {version}")
        if not set(used.split(" AND ")) <= CANONICAL and not any(
                f"{name} {version}" in users for _, users in texts.values()):
            problems.append(f"{name} {version}: ships no text for {used}")
        blocks.append("\n".join(block))

    out = [MARKER.rstrip("\n"), "#" * 72, ""]
    out += [b + "\n" for b in blocks]
    out += [RULE, "LICENSE TEXTS", RULE, "",
            "MIT License (crates above marked MIT; each crate's copyright line is",
            "in its entry above)", "", MIT_TEXT]
    wasmtime = packages[next(k for k in packages if k[0] == "wasmtime")]
    apache = (Path(wasmtime["manifest_path"]).parent / "LICENSE").read_text(encoding="utf-8")
    out += [RULE, "Apache License 2.0, with the LLVM exception that applies only to",
            "crates marked Apache-2.0 WITH LLVM-exception (text from the wasmtime crate)",
            RULE, "", apache.rstrip(), ""]
    for text, users in texts.values():
        out += [RULE, "Used by: " + ", ".join(users), RULE, "", text, ""]

    NOTICES.write_text(section1 + "\n".join(out), encoding="utf-8", newline="\n")
    for problem in problems:
        print("WARNING:", problem, file=sys.stderr)
    print(f"{len(crates)} crates in section 2")


if __name__ == "__main__":
    main()
