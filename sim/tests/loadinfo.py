"""Host load for a failed test's report: a simulator test that fails only on an overloaded host can be matched to it."""
import os


def load_line(path="/proc/loadavg"):
    """'host load: <1/5/15 min averages> on <n> CPUs', or None where the file cannot be read (not Linux)."""
    try:
        with open(path) as f:
            avg = f.read().split()[:3]
    except OSError:
        return None
    if len(avg) < 3:
        return None
    return "host load: %s on %d CPUs" % (" ".join(avg), os.cpu_count() or 0)


def annotate(rep, path="/proc/loadavg"):
    """Appends the host load to the report of a failed test; leaves a passed or skipped one alone."""
    if not rep.failed:
        return
    line = load_line(path)
    if line:
        rep.sections.append(("Host load", line))
