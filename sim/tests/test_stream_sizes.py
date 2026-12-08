"""The stream buffers' bounds that a native test cannot read: every stream's name fits STREAM_NAME_MAX (Streams.h), the
room the event buffer keeps for it. A file check; no board runs."""
import os
import re

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))


def test_every_stream_name_fits_the_room_the_event_buffer_keeps_for_it():
    header = open(os.path.join(ROOT, "src", "helpers", "iface", "Streams.h"), encoding="utf-8").read()
    room = int(re.search(r"const size_t STREAM_NAME_MAX = (\d+);", header).group(1))
    table = open(os.path.join(ROOT, "src", "helpers", "iface", "Streams.cpp"), encoding="utf-8").read()
    body = table[table.index("const StreamDef STREAMS[STREAM_COUNT] = {"):]
    body = body[:body.index("};")]
    names = re.findall(r'\{"([a-z_]+)"', body)
    assert len(names) >= 10, names
    assert all(len(n) <= room for n in names), [n for n in names if len(n) > room]
