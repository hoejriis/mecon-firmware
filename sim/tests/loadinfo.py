"""Host load for a failed test's report, and the run's peak: a simulator test that fails only on an overloaded host can be
matched to it, and a passing run can show the load it passed under."""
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


def averages(path="/proc/loadavg"):
    """The 1, 5 and 15 minute averages as floats, or None where the file cannot be read or parsed."""
    try:
        with open(path) as f:
            return tuple(float(x) for x in f.read().split()[:3])
    except (OSError, ValueError):
        return None


class Peak:
    """The host load at the first sample, the highest 1-minute average seen, and the last sample."""

    def __init__(self, path="/proc/loadavg"):
        self.path, self.first, self.peak, self.last = path, None, None, None

    def sample(self):
        avg = averages(self.path)
        if avg is None or len(avg) < 3:
            return
        if self.first is None:
            self.first = avg
        if self.peak is None or avg[0] > self.peak:
            self.peak = avg[0]
        self.last = avg

    def line(self):
        """'host load: start <1 min>, peak <1 min>, end <1 min> on <n> CPUs', or None with no sample."""
        if self.first is None:
            return None
        return "host load: start %.2f, peak %.2f, end %.2f on %d CPUs" % (
            self.first[0], self.peak, self.last[0], os.cpu_count() or 0)
