"""ci/doc_links.py: the documentation link check (Issue #146)."""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "ci"))
import doc_links  # noqa: E402

MIRROR = "https://github.com/hoejriis/mecon-firmware"


def tree(tmp_path, files):
    for name, text in files.items():
        p = tmp_path / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text)
    return str(tmp_path), list(files)


def run(tmp_path, files):
    root, names = tree(tmp_path, files)
    return doc_links.check(root, names)


def test_relative_links_resolve_or_fail(tmp_path):
    bad = run(tmp_path, {"README.md": "[a](docs/A.md#x) [b](docs/missing.md) [c](docs/) [d](#top)",
                         "docs/A.md": "[up](../README.md) [no](nope.md)"})
    assert bad == ["README.md:1: relative link does not resolve: docs/missing.md",
                   "docs/A.md:1: relative link does not resolve: nope.md"]


def test_forge_links_only_under_tracker_paths(tmp_path):
    f = "https://git.deimos.dk/hoejriis/mecon-firmware"
    bad = run(tmp_path, {"README.md": "[i](%s/issues/3) [r](%s/releases/tag/v1) [p](%s/pulls) [a](%s/actions)\n"
                                      "[doc](%s/src/branch/main/README.md) [root](%s)" % ((f,) * 6)})
    assert [b.partition(": ")[2] for b in bad] == ["forge link outside issues, pulls, actions and releases: %s/src/branch/main/README.md" % f,
                                                 "forge link outside issues, pulls, actions and releases: %s" % f]


def test_mirror_links_name_a_path_in_the_tree(tmp_path):
    bad = run(tmp_path, {"README.md": "[ok](%s/blob/main/ci/x.py) [dir](%s/tree/main/ci) [gone](%s/blob/main/ci/y.py)\n"
                                      "[up](https://github.com/ripple/other/blob/main/zz)" % ((MIRROR,) * 3),
                         "ci/x.py": ""})
    assert bad == ["README.md:1: no such path in the tree: %s/blob/main/ci/y.py" % MIRROR]


def test_links_in_fenced_code_are_ignored(tmp_path):
    text = "```\n[x](missing.md) https://git.deimos.dk/a/b/src/x\n```\n~~~sh\n[y](gone.md)\n~~~\n[z](gone2.md)\n"
    assert run(tmp_path, {"README.md": text}) == ["README.md:7: relative link does not resolve: gone2.md"]


def test_issue_template_urls_are_checked(tmp_path):
    yml = "contact_links:\n  - name: a\n    url: https://git.deimos.dk/hoejriis/x/src/branch/main/A.md\n  - name: b\n    url: %s/blob/main/README.md\n" % MIRROR
    bad = run(tmp_path, {".github/ISSUE_TEMPLATE/config.yml": yml, "README.md": ""})
    assert len(bad) == 1 and bad[0].startswith(".github/ISSUE_TEMPLATE/config.yml:3: forge link outside")


def test_other_files_are_not_scanned(tmp_path):
    assert run(tmp_path, {"docs/s.json": "[x](missing.md)", "README.md": ""}) == []


def test_other_hosts_and_mailto_pass(tmp_path):
    assert run(tmp_path, {"README.md": "[m](mailto:a@b.c) [u](https://github.com/meshcore-dev/MeshCore) <https://example.org/x>"}) == []
