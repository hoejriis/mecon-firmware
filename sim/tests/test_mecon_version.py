"""The firmware identifies itself as mecon-firmware: version string on every role, the Companion device-info frame,
the build script that supplies it, and the protocol level staying where it is."""
import importlib.util
import os
import re
import subprocess

from sim import harness
from sim.harness import CliClient, CompanionClient

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BASE = "v1.19.0-mecon."
RTC = 1760000000


def _described_tag():
    """The release tag this build is described from (bin/mecon_version.py's input), without the leading "v"."""
    try:
        d = subprocess.run(["git", "-C", REPO, "describe", "--tags", "--match", "v[0-9]*", "--abbrev=0"],
                           capture_output=True, text=True, timeout=10).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return None
    return d[1:] if d.startswith("v") else None


def test_companion_device_info_frame_carries_the_mecon_version_and_the_unchanged_protocol_level(nodes):
    n = nodes("companion", "id1", rtc=RTC, seed=3).start()
    c = CompanionClient(n)
    f = c.device_query()
    assert f[0] == 13   # RESP_CODE_DEVICE_INFO
    assert f[1] == 14, "FIRMWARE_VER_CODE is the protocol level and must not change (got %d)" % f[1]
    ver = bytes(f[60:80]).split(b"\0")[0].decode()
    # The short form: "-mecon.<tag>" when it fits the 19 characters, else "-m.<tag>", so the whole tag still shows.
    assert ver.startswith("v1.19.0-m"), ver
    assert len(ver) <= 19 and re.fullmatch(r"v1\.19\.0-m(econ)?\.[0-9A-Za-z.+-]+", ver), ver
    tag = _described_tag()
    if tag and len(tag) <= 9:
        assert ver.endswith("." + tag) or ver.endswith("-m." + tag), (ver, tag)   # not cut
    assert len(f) == 82   # the frame did not grow: the string fits the existing 20-byte field


def test_companion_ver_and_mecon_version_over_the_cli_frame(nodes):
    n = nodes("companion", "id2", rtc=RTC, seed=3).start()
    c = CompanionClient(n)
    c.device_query()
    c.app_start()
    assert c.cli("ver").startswith(BASE)
    mv = c.cli("get mecon.version")
    assert re.fullmatch(r"> v1\.19\.0-mecon\.\S+ \(describe \S+, upstream v1\.19\.0\)", mv), mv


def test_repeater_and_room_server_ver_and_mecon_version(nodes):
    for kind in ("repeater", "room_server"):
        node = nodes(kind, kind + "1").start()
        cli = CliClient(node)
        assert re.match(r"v1\.19\.0-mecon\.\S+ \(Build: .+\)", cli.command("ver")), kind
        mv = cli.command("get mecon.version")
        assert re.fullmatch(r"> v1\.19\.0-mecon\.\S+ \(describe \S+, upstream v1\.19\.0\)", mv), (kind, mv)
        cli.close()


def _script():
    spec = importlib.util.spec_from_file_location("mecon_version", os.path.join(REPO, "bin", "mecon_version.py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def _git(d, *args):
    subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@t", *args], cwd=d, check=True, capture_output=True)


class _FakeEnv:
    def __init__(self, d, environ=None):
        self.d = d
        self.defs = []
        self.environ = dict(environ or {})

    def __getitem__(self, key):   # env["ENV"]: the environment the compiler runs in
        assert key == "ENV", key
        return self.environ

    def subst(self, s):
        return self.d

    def StringifyMacro(self, s):
        return '"%s"' % s

    def Append(self, CPPDEFINES):
        self.defs += CPPDEFINES


def test_build_script_defines_the_describe_string_for_tag_dev_dirty_and_no_git(tmp_path):
    m = _script()
    d = str(tmp_path / "r")
    os.mkdir(d)
    assert m.describe(d) == "unknown"                       # not a git checkout (a source tarball)
    _git(d, "init", "-q")
    (tmp_path / "r" / "f").write_text("1")
    _git(d, "add", "f")
    _git(d, "commit", "-q", "-m", "one")
    assert m.describe(d) == "unknown"                       # git, but no v* tag yet
    _git(d, "tag", "v0.1.2")
    _git(d, "tag", "mecon-v9.9.9")                          # a tag that does not match the pattern is ignored
    assert m.describe(d) == "v0.1.2"                        # a clean tag build is exactly the tag
    (tmp_path / "r" / "f").write_text("2")
    assert m.describe(d) == "v0.1.2-dirty"
    _git(d, "commit", "-q", "-am", "two")
    got = m.describe(d)
    assert re.fullmatch(r"v0\.1\.2-1-g[0-9a-f]+", got), got  # a development build
    (tmp_path / "r" / "f").write_text("3")
    assert re.fullmatch(r"v0\.1\.2-1-g[0-9a-f]+-dirty", m.describe(d))
    env = _FakeEnv(d)
    m.apply(env)
    assert env.defs[0][0] == "MECON_VERSION" and env.defs[0][1].startswith('"v0.1.2-1-g'), env.defs
    # hello's commit: a fixed 12 characters, since git's own short form grows with the clone's history
    head = subprocess.run(["git", "rev-parse", "HEAD"], cwd=d, capture_output=True, text=True).stdout.strip()
    assert ("MECON_COMMIT", '"%s"' % head[:12]) in env.defs and len(head) == 40, env.defs
    # #220: the compiler's clock is the commit's, so __DATE__/__TIME__ are the same in every build of one commit
    when = subprocess.run(["git", "show", "-s", "--format=%ct", "HEAD"], cwd=d, capture_output=True, text=True).stdout.strip()
    assert env.environ["SOURCE_DATE_EPOCH"] == when and when.isdigit(), env.environ
    kept = _FakeEnv(d, {"SOURCE_DATE_EPOCH": "12345"})
    m.apply(kept)
    assert kept.environ["SOURCE_DATE_EPOCH"] == "12345", "a caller's own value is kept"
    nogit = _FakeEnv(str(tmp_path))
    m.apply(nogit)
    assert "SOURCE_DATE_EPOCH" not in nogit.environ, "without git nothing is pinned"
    assert ("MECON_COMMIT", '"unknown"') in nogit.defs, nogit.defs
