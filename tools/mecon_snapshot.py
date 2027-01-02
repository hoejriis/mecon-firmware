#!/usr/bin/env python3
"""A board's whole readable state as one JSON document, over the device interface (Issue #202).

    mecon_snapshot.py <port> [--console] [--json out.json]

<port> is a Companion's USB port; with --console, a Repeater or Room server console. It only reads: the one thing it
changes is a short stream subscription, which it stops again. Attach the document to an acceptance-step comment.

The document: captured_at (UTC), mac (from hello, where it reports one), sections {name: answer}, failed [names] and
unsupported [names]. A read the build answers as unknown is unsupported, not failed. Secrets, and what names a network,
a place or another person, are written as "***" (MASKED_KEYS). Exit 0 only when nothing failed.
"""
import argparse
import datetime
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

MASK = "***"
# Matched against the last dot-separated part of a member name or config key (wifi.profile.0.ssid -> ssid).
MASKED_KEYS = frozenset((
    "pin", "password", "pwd", "psk", "passphrase", "secret", "token", "key", "prv", "unlock_secret", "channel_nonce",
    "ssid", "bssid", "host", "broker", "url", "site", "path", "user", "username", "ip", "addr",
    "lat", "lon", "lat_e6", "lon_e6", "alt_m",
    "deployment_name", "authority_set", "authority_set_sig",
    "message", "text", "report", "raw",
))
MASKED_SUFFIXES = ("_pin", "_password", "_pwd", "_psk", "_passphrase", "_secret", "_token")
MASKED_NAMES = frozenset(("owner.info",))
# Members that are private only inside one stream: the display's pixels, and the names in the inventory's entries (other
# people's contacts).
STREAM_MASKS = {"screen": frozenset(("data",)), "inventory": frozenset(("name",))}

READ_TIMEOUT = 2.0     # one request
RUN_BUDGET = 9.0       # every read together
EVENT_WAIT = 0.3       # a stream with no period may simply have nothing to send
CONFIG_BATCH = 16      # config.get takes 1 to 16 keys
MAX_PAGES = 64


def masked_name(name, extra=()):
    low = str(name).lower()
    last = low.rsplit(".", 1)[-1]
    return low in MASKED_NAMES or last in MASKED_KEYS or last in extra or last.endswith(MASKED_SUFFIXES)


def mask(value, extra=(), write_only=()):
    """A copy with every masked member replaced. `write_only` are config keys the device itself answers as set/unset."""
    if isinstance(value, list):
        return [mask(v, extra, write_only) for v in value]
    if not isinstance(value, dict):
        return value
    out = {}
    for k, v in value.items():
        if k in write_only:
            out[k] = v if v in ("set", "unset", None) else MASK
        elif masked_name(k, extra):
            out[k] = v if v is None or v == "" or isinstance(v, bool) else MASK
        else:
            out[k] = mask(v, extra, write_only)
    return out


class ReadError(Exception):
    def __init__(self, status, error=None):
        super().__init__(status, error)
        self.answer = {"status": status} if error is None else {"status": status, "error": error}

    @property
    def unsupported(self):
        # no-ble: ble.bonds on a build without BLE. unknown-stream: a stream this build does not produce.
        return self.answer["status"] == "unknown-op" or \
            self.answer.get("error") in ("unsupported", "unknown-stream", "no-ble")


class Snapshot:
    def __init__(self, client, clock=time.monotonic, sleep=time.sleep, budget=RUN_BUDGET):
        self.client, self.clock, self.sleep = client, clock, sleep
        self.end = clock() + budget
        self.sections, self.failed, self.unsupported = {}, [], []
        self.write_only = set()

    def left(self, most):
        left = min(most, self.end - self.clock())
        if left <= 0:
            raise ReadError("timeout", "run-budget")
        return left

    def ask(self, op, args=None):
        """The result of one request, or ReadError. A busy device is asked once more."""
        for again in (True, False):
            try:
                r = self.client.request(op, args, timeout=self.left(READ_TIMEOUT))
            except TimeoutError:
                raise ReadError("timeout")
            except (OSError, ValueError) as e:
                raise ReadError("link-error", type(e).__name__)
            if r.get("status") == "ok" and isinstance(r.get("result"), dict):
                return r["result"]
            if not (again and r.get("status") == "busy"):
                break
            self.sleep(0.2)
        raise ReadError(str(r.get("status")), r.get("error"))

    def pages(self, op, member, args=None, start=None, cursor="cursor"):
        """Every page of a paged operation: the first page's answer with `member` holding all of them."""
        whole, at = None, start
        for _ in range(MAX_PAGES):
            page_args = dict(args or {})
            if at is not None:
                page_args[cursor] = at
            page = self.ask(op, page_args or None)
            if whole is None:
                whole = dict(page)
                whole[member] = list(page.get(member, []))
            else:
                whole[member] += page.get(member, [])
            following = page.get("next")
            if following is None:
                whole.pop("next", None)
                return whole
            if following == at:
                break
            at = following
        raise ReadError("failed", "paging")

    def section(self, name, read, extra=()):
        try:
            self.sections[name] = mask(read(), extra, self.write_only)
        except ReadError as e:
            self.sections[name] = e.answer
            (self.unsupported if e.unsupported else self.failed).append(name)

    def config(self):
        keys = []
        for k in self.pages("config.schema", "keys", start=0)["keys"]:
            names = [k["key"]]
            if "{n}" in k["key"]:
                lo, hi = k["index"]
                names = [k["key"].replace("{n}", str(n)) for n in range(lo, hi + 1)]
            keys += names
            if k.get("write_only"):
                self.write_only.update(names)
        values, errors = {}, {}
        batches = [keys[i:i + CONFIG_BATCH] for i in range(0, len(keys), CONFIG_BATCH)]
        while batches:
            batch = batches.pop(0)
            try:
                r = self.ask("config.get", {"keys": batch})
            except ReadError as e:
                # a result too large for one message or for the queue: ask for half as much
                if len(batch) > 1 and e.answer.get("error") in ("result-too-large", "queue-full"):
                    batches[:0] = [batch[:len(batch) // 2], batch[len(batch) // 2:]]
                    continue
                raise
            values.update(r.get("values", {}))
            errors.update(r.get("errors", {}))
        out = {"values": values}
        if errors:
            out["errors"] = errors   # key -> a short reason, never a value
        return out

    def stream(self, name):
        """One event of the stream, then stop it again."""
        self.client.events.clear()
        started = self.ask("sub.start", {"stream": name, "lifetime_s": 10})
        try:
            periodic = started.get("period_s") is not None
            end = self.clock() + self.left(READ_TIMEOUT if periodic else EVENT_WAIT)
            event = next((e for e in self.client.events if e.get("ev") == name), None)
            while event is None and self.clock() < end:
                try:
                    m = self.client.read_message(max(0.05, end - self.clock()))
                except (OSError, ValueError) as e:
                    raise ReadError("link-error", type(e).__name__)
                if m is not None and m.get("ev") == name:
                    event = m
            if event is not None:
                return {k: event[k] for k in ("seq", "epoch", "ts", "data") if k in event}
            if periodic:
                raise ReadError("timeout", "no-event")
            return {"event": None}
        finally:
            try:
                self.ask("sub.stop", {"stream": name})
            except ReadError:
                pass   # it lapses by itself after lifetime_s

    def debug(self):
        return {boot: self.pages("debug.list", "entries", {"boot": boot}, cursor="from")["entries"]
                for boot in ("this", "previous")}

    def take(self):
        self.section("hello", lambda: self.pages("hello", "capabilities"))
        self.section("status", lambda: self.ask("status.get"))
        self.section("config", self.config)
        self.section("deployment", lambda: self.ask("deployment.get"))
        self.section("identity", lambda: self.ask("identity.get"))
        self.section("clock", lambda: self.ask("clock.get"))
        self.section("update", lambda: self.ask("update.status"))
        self.section("channels", lambda: self.pages("channel.list", "channels"))
        self.section("ble_bonds", lambda: self.ask("ble.bonds"))
        self.section("debug", self.debug)
        self.section("audit", lambda: self.pages("audit.list", "entries"))
        # Streams last: their events share the link's queue with the results above.
        hello = self.sections["hello"]
        for cap in hello.get("capabilities", []):
            if cap.startswith("stream."):
                name = cap[len("stream."):]
                self.section(cap, lambda: self.stream(name), STREAM_MASKS.get(name, ()))
        now = datetime.datetime.now(datetime.timezone.utc)
        return {"captured_at": now.strftime("%Y-%m-%dT%H:%M:%SZ"), "mac": hello.get("mac"),
                "sections": self.sections, "failed": self.failed, "unsupported": self.unsupported}


def snapshot(client, **kw):
    return Snapshot(client, **kw).take()


def exit_code(document):
    return 1 if document["failed"] else 0


def main(argv=None, connect=None):
    p = argparse.ArgumentParser(description="Read a board's whole state as one JSON document, secrets masked.")
    p.add_argument("port")
    p.add_argument("--console", action="store_true", help="a Repeater or Room server console port")
    p.add_argument("--json", metavar="OUT", help="write the document here instead of to standard output")
    a = p.parse_args(argv)
    if connect is None:
        from mecon_debug import connect
    try:
        client, close = connect(a.port, a.console, wait_s=5)
    except Exception as e:   # no port, no answer: there is nothing to snapshot
        print("error: %s" % e, file=sys.stderr)
        return 1
    try:
        document = snapshot(client)
    finally:
        close()
    text = json.dumps(document, indent=2) + "\n"
    if a.json:
        with open(a.json, "w") as f:
            f.write(text)
    else:
        sys.stdout.write(text)
    for name in ("failed", "unsupported"):
        if document[name]:
            print("%s: %s" % (name, ", ".join(document[name])), file=sys.stderr)
    return exit_code(document)


if __name__ == "__main__":
    sys.exit(main())
