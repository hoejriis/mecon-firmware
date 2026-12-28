"""Documentation link check (Issue #146): every link in the Markdown files and the issue-template forms is one a reader can follow.

- A relative link names a file or folder in the tree (a #fragment is not checked).
- A link to git.deimos.dk is allowed only under /issues, /pulls, /actions or /releases: the documentation itself is read on
  GitHub, and only the tracker, CI and the releases live on the forge.
- A github.com/hoejriis/mecon-firmware/blob|tree/main/<path> link names a path in the tree.
Links inside fenced code blocks are ignored.

Usage: doc_links.py [repo-root]; prints one line per problem and exits 1 if there is any.
"""
import os
import re
import subprocess
import sys
from urllib.parse import unquote

FORGE = "git.deimos.dk"
FORGE_ALLOWED = ("issues", "pulls", "actions", "releases")
MIRROR = re.compile(r"^https?://github\.com/hoejriis/mecon-firmware/(blob|tree)/main/([^?#]*)")
MD_LINK = re.compile(r"\]\(\s*<?([^)\s>]+)")
REF_LINK = re.compile(r"^\s{0,3}\[[^\]]+\]:\s*<?(\S+?)>?(\s|$)")
YML_URL = re.compile(r"""\burl:\s*['"]?([^\s'"]+)""")
BARE_URL = re.compile(r"https?://[^\s)>\"'`]+")


def tracked_files(root):
    out = subprocess.run(["git", "-C", root, "ls-files", "-z"], capture_output=True, text=True, check=True).stdout
    return [f for f in out.split("\0") if f]


# Vendored third-party trees, whose own links are not this project's to fix.
VENDORED = ("arch/",)


def link_files(files):
    return [f for f in files if not f.startswith(VENDORED) and f.endswith(".md") or (f.startswith(".github/ISSUE_TEMPLATE/") and f.endswith(".yml"))]


def extract(path, text):
    """(line number, target) for every link outside fenced code blocks."""
    found, fence = [], None
    for n, line in enumerate(text.splitlines(), 1):
        if path.endswith(".md"):
            m = re.match(r"^\s*(`{3,}|~{3,})", line)
            if m:
                if fence is None:
                    fence = m.group(1)[0] * 3
                elif line.strip().startswith(fence):
                    fence = None
                continue
            if fence:
                continue
            targets = MD_LINK.findall(line)
            ref = REF_LINK.match(line)
            if ref:
                targets.append(ref.group(1))
            targets += [u.rstrip(".,;") for u in BARE_URL.findall(line) if "](" not in line or u not in "".join(targets)]
        else:
            targets = YML_URL.findall(line) + BARE_URL.findall(line)
        found += [(n, t) for t in dict.fromkeys(targets)]
    return found


def exists(root, rel):
    return bool(rel) and os.path.exists(os.path.join(root, rel))


def problem(root, path, target):
    """Why a link is wrong, or None."""
    if target.startswith(("mailto:", "#")):
        return None
    m = re.match(r"^(?:https?:)?//([^/]+)(/[^?#]*)?", target)
    if m:
        host, rest = m.group(1).lower(), (m.group(2) or "/")
        if host == FORGE:
            parts = rest.strip("/").split("/")
            if len(parts) >= 3 and parts[2] in FORGE_ALLOWED:
                return None
            return "forge link outside issues, pulls, actions and releases: %s" % target
        mm = MIRROR.match(target)
        if mm and host == "github.com":
            rel = unquote(mm.group(2)).rstrip("/")
            return None if rel == "" or exists(root, rel) else "no such path in the tree: %s" % target
        return None
    if re.match(r"^[a-z][a-z0-9+.-]*:", target):
        return None
    rel = unquote(re.split(r"[?#]", target)[0])
    if not rel:
        return None
    base = root if rel.startswith("/") else os.path.dirname(os.path.join(root, path))
    full = os.path.normpath(os.path.join(base, rel.lstrip("/")))
    return None if os.path.exists(full) else "relative link does not resolve: %s" % target


def check(root, files=None):
    problems = []
    for path in link_files(files if files is not None else tracked_files(root)):
        full = os.path.join(root, path)
        if not os.path.isfile(full):
            continue
        with open(full, encoding="utf-8") as f:
            text = f.read()
        for n, target in extract(path, text):
            why = problem(root, path, target)
            if why:
                problems.append("%s:%d: %s" % (path, n, why))
    return problems


def main(argv):
    root = argv[1] if len(argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
    bad = check(root)
    for b in bad:
        print(b)
    print("doc links: %d problem(s)" % len(bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
