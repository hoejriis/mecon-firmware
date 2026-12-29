#!/usr/bin/env python3
"""Mutants generated from the source of the guarded modules, anchored to function names (Issue #174).

    sim/mutant_gen.py list [<path>...]           every mutant id of the guarded modules (or of those given)
    sim/mutant_gen.py spot <unified diff> [<max>]   the mutants of the functions a change touches, thinned to max
    sim/mutant_gen.py night <n> <max>            night n's share: every mutant has its turn, max a night
    sim/mutant_gen.py show <id>                  the mutant as a diff
    sim/mutant_gen.py run <results> <id>...      try each on its module's unit tests; one JSON line each in <results>
    sim/mutant_gen.py check <results>...         exit 1 when a function has more survivors than sim/mutant_survivors.txt records
    sim/mutant_gen.py record <results>...        that file's lines from a run of every mutant
    sim/mutant_gen.py report <results>...        killed and survived per module and per function, as Markdown

An id is <file>::<function>#<operator><k>, the k-th place in that function where the operator applies, so an edit outside a
function leaves its mutants alone and nothing in the tree names source text. A function's overloads are counted as one.

The operators:
- boundary: < and <=, > and >= change places;
- guard: the condition of an if is false, so what it guards against passes;
- part: one part of an && or || condition is dropped;
- negate: the condition of an if is negated, and == and != elsewhere change places;
- call: a statement that only calls something is dropped;
- constant: true and false change places, and a number goes up by one.

Some survivors change nothing a caller can see, and some show a missing test. The known ones are counted in
sim/mutant_survivors.txt, per function and operator, so an edit that moves them needs no change there. One more than recorded
fails the check: add the test, or raise the count and say in the pull request why the change makes no difference."""
import difflib
import json
import os
import re
import subprocess
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
SPOT_MAX = 40
SURVIVORS = "sim/mutant_survivors.txt"

# The guarded modules that a unit test judges, each with the tests that do. A module only the simulated boards run is not
# here: a mutant there costs a simulator build, and its hand-written mutants stay.
MODULES = {
    # signing, authority and authentication
    "src/helpers/deployment/DepAuthority.cpp": ["test_dep_authority"],
    "src/helpers/deployment/DepContinuity.cpp": ["test_dep_continuity"],
    "src/helpers/deployment/DepDelegates.cpp": ["test_dep_delegates"],
    "src/helpers/deployment/DepHmac.cpp": ["test_dep_hmac"],
    "src/helpers/deployment/DepMarkerPage.h": ["test_dep_marker_page"],
    "src/helpers/deployment/DepProvision.cpp": ["test_dep_provision"],
    "src/helpers/deployment/DepRecord.cpp": ["test_dep_record", "test_dep_state"],
    "src/helpers/deployment/DepReplay.cpp": ["test_dep_replay"],
    "src/helpers/deployment/DepState.cpp": ["test_dep_state"],
    "src/helpers/deployment/DepVerify.h": ["test_dep_verify"],
    "src/helpers/deployment/DepWrapper.cpp": ["test_dep_wrapper"],
    "src/helpers/iface/CliRunOps.cpp": ["test_cli_run"],
    "src/helpers/iface/DelegateSeal.cpp": ["test_delegate_seal"],
    "src/helpers/iface/DevIdSig.h": ["test_deployment_vectors"],
    "src/helpers/iface/IfaceCache.h": ["test_iface", "test_iface_config"],
    "src/helpers/iface/IfaceDispatch.cpp": ["test_iface"],
    "src/helpers/iface/IfaceEnvelope.cpp": ["test_iface"],
    "src/helpers/cli/CliCaller.h": ["test_cli_engine"],
    "src/helpers/cli/CliPolicy.h": ["test_cli_engine"],
    "src/helpers/EntropyPool.h": ["test_entropy_pool"],
    # signed updates and OTA
    "src/helpers/BleDfuPolicy.h": ["test_ble_dfu_policy"],
    "src/helpers/iface/LoraDispatch.h": ["test_lora_dispatch"],
    "src/helpers/iface/LoraLink.h": ["test_lora_link"],
    "src/helpers/iface/LoraTransfer.cpp": ["test_lora_transfer", "test_updates"],
    "src/helpers/updates/UpdFloorPage.h": ["test_upd_floor_page", "test_lora_loader"],
    "src/helpers/updates/UpdLoader.h": ["test_lora_loader"],
    "src/helpers/updates/UpdLoaderBoard.h": ["test_lora_loader"],
    "src/helpers/updates/UpdManifest.cpp": ["test_updates"],
    "src/helpers/updates/UpdPreflight.h": ["test_updates"],
    "src/helpers/updates/UpdStage.h": ["test_upd_stage"],
    # private streams and what a screen shows
    "src/helpers/DisplayPrivacy.h": ["test_display_privacy"],
    "src/helpers/iface/StandingOps.cpp": ["test_standing"],
    "src/helpers/iface/Streams.h": ["test_streams"],
    # radio limits, and what is hard to undo on a board
    "src/helpers/BootGuard.h": ["test_boot_guard"],
    "src/helpers/RebootLoop.h": ["test_reboot_loop"],
    "src/helpers/RegulatoryDutyCycle.cpp": ["test_regulatory_duty_cycle"],
}

TOKEN = re.compile(r"""
    (?P<skip>\s+|//[^\n]*|/\*.*?\*/)
  | (?P<str>(?:u8|[uUL])?R"(?P<d>[^()\s\\]*)\(.*?\)(?P=d)"|(?:u8|[uUL])?"(?:\\.|[^"\\\n])*"|(?:[uUL])?'(?:\\.|[^'\\\n])+')
  | (?P<num>\.?\d(?:[eEpP][+-]|'(?=\w)|[\w.])*)
  | (?P<id>[A-Za-z_]\w*)
  | (?P<op><<=|>>=|<=>|\.\.\.|->\*?|::|<<|<=|>=|==|!=|&&|\|\||\+\+|--|[-+*/%&|^]=|.)
""", re.X | re.S)
DIRECTIVE = re.compile(r"^[ \t]*#(?:[^\n\\]|\\.|\\\n)*", re.M | re.S)


# a block that only a board's build (or a bench build) compiles: the unit tests cannot see a mutant there
BOARD_ONLY = re.compile(r"^[ \t]*#[ \t]*if.*\b(?:ESP32|ESP_PLATFORM|ARDUINO|NRF52\w*|STM32\w*|RP2040\w*|USE_CC310_HW_CRYPTO|"
                        r"BATTERY_SLEEP_BOARD|MECON_BATTERY_TEST_OFFSET)\b")


def without_board_blocks(text):
    """The text with every #if block that names one of those blanked, up to its #else, #elif or #endif."""
    out, stack = [], []
    for line in text.split("\n"):
        word = re.match(r"[ \t]*#[ \t]*(if|elif|else|endif)", line)
        word = word and word[1]
        if word == "if":
            stack.append(bool(BOARD_ONLY.match(line)) and "!" not in line and not re.match(r"[ \t]*#[ \t]*ifndef", line))
        elif word in ("elif", "else") and stack:
            stack[-1] = False
        elif word == "endif" and stack:
            stack.pop()
        out.append(" " * len(line) if any(stack) and not word else line)
    return "\n".join(out)


def tokens(text):
    """(text, start, end) of every token; comments, blanks and preprocessor lines are left out."""
    clean = DIRECTIVE.sub(lambda m: re.sub(r"[^\n]", " ", m[0]), without_board_blocks(text))
    return [(m[0], m.start(), m.end()) for m in TOKEN.finditer(clean) if m.lastgroup != "skip" and m["skip"] is None]


def pairs(toks):
    """{index of each opening ( [ {: index of its closing one}."""
    close, stack, out = {")": "(", "]": "[", "}": "{"}, [], {}
    for i, (t, _, _) in enumerate(toks):
        if t in "([{" and len(t) == 1:
            stack.append(i)
        elif t in close and stack and toks[stack[-1]][0] == close[t]:
            out[stack.pop()] = i
    return out


NOT_A_NAME = {"if", "for", "while", "switch", "catch", "return", "sizeof", "alignas", "decltype", "noexcept", "__attribute__",
              "static_assert", "defined"}


def functions(toks, pair):
    """(qualified name, index of the body's {, index of its }) of every function with a body, in source order."""
    out = []

    def head(i, start):
        """The name of the function whose body opens at i, or None. The declaration starts at token start."""
        k = start
        while k < i:
            t = toks[k][0]
            if t == "=":
                return None   # an initialiser
            if t == "(":
                j = k - 1
                name = toks[j][0]
                if name in NOT_A_NAME:
                    k = pair.get(k, i) + 1
                    continue
                m = next((n for n in range(max(start, j - 4), j + 1) if toks[n][0] == "operator"), None)
                if m is not None:
                    name, j = "operator" + "".join(t for t, _, _ in toks[m + 1:k]), m
                elif not re.match(r"[A-Za-z_]", name):
                    return None
                elif j > start and toks[j - 1][0] == "~":
                    name, j = "~" + name, j - 1
                while j - 2 >= start and toks[j - 1][0] == "::" and re.match(r"[A-Za-z_]", toks[j - 2][0]):
                    name, j = toks[j - 2][0] + "::" + name, j - 2
                return name
            k = pair[k] + 1 if t in "[{" and k in pair else k + 1
        return None

    def scope(i, end, prefix):
        start = i
        while i < end:
            t = toks[i][0]
            if t == "(" or t == "[":
                i = pair.get(i, i) + 1
                continue
            if t in (";", "}") or (t == ":" and i and toks[i - 1][0] in ("public", "private", "protected")):
                start = i + 1
            elif t == "{":
                shut = pair.get(i)
                if shut is None:
                    return
                words = [x for x, _, _ in toks[start:i]]
                name = head(i, start)
                if name:
                    # a constructor's brace initialisers (: a{1}, b{2} {) come before its body
                    nxt = toks[shut + 1][0] if shut + 1 < end else ""
                    if ":" in words and (nxt in (",", "{")):
                        i = shut + 1
                        continue
                    out.append(("::".join(prefix + [name]), i, shut))
                elif "enum" not in words and "=" not in words:
                    kind = next((w for w in words if w in ("namespace", "class", "struct", "union", "extern")), None)
                    if kind:
                        after = words[words.index(kind) + 1:]
                        own = [w for w in after[:after.index(":")] if re.match(r"[A-Za-z_]", w)] if ":" in after else \
                            [w for w in after if re.match(r"[A-Za-z_]", w)]
                        own = [w for w in own if w not in ("final", "packed", "__attribute__")]
                        scope(i + 1, shut, prefix + (own[-1:] if kind != "extern" else []))
                i = shut + 1
                if name or not (i < end and toks[i][0] not in (";",)):
                    start = i
                elif i < end:
                    start = i
                continue
            i += 1
    scope(0, len(toks), [])
    return out


SWAP = {"<": "<=", "<=": "<", ">": ">=", ">=": ">", "==": "!=", "!=": "==", "true": "false", "false": "true"}
INT = re.compile(r"(0[xX][0-9a-fA-F']+|[0-9][0-9']*)([uUlL]*)$")


def sites(text, toks, pair, lo, hi):
    """(operator, start, end, replacement) of every place in the body toks[lo..hi] where an operator applies."""
    out, in_if, i = [], [], lo + 1

    def spaced(k):   # a comparison is written with blanks round it here, a template's brackets are not
        return text[toks[k][1] - 1].isspace() and text[toks[k][2]].isspace()
    while i < hi:
        t, a, b = toks[i]
        before, after = toks[i - 1][0], toks[i + 1][0]
        if t == "if":
            k = i + 2 if after == "constexpr" else i + 1
            shut = pair.get(k)
            if after != "constexpr" and shut and ";" not in [x for x, _, _ in toks[k:shut]]:
                s, e = toks[k][2], toks[shut][1]
                declares = any(x == "=" for x, _, _ in toks[k + 1:shut])
                if not declares:
                    out.append(("negate", s, e, "!(" + text[s:e] + ")"))
                    if text[s:e].strip() not in ("false", "0"):
                        out.append(("guard", s, e, "false"))
                    in_if.append(shut)
        elif t in ("<", "<=", ">", ">=") and spaced(i) and before != "operator":
            out.append(("boundary", a, b, SWAP[t]))
        elif t in ("==", "!=") and before != "operator" and not any(i < s for s in in_if):
            out.append(("negate", a, b, SWAP[t]))
        elif t in ("true", "false"):
            out.append(("constant", a, b, SWAP[t]))
        elif INT.match(t) and before not in ("case", "[") or (INT.match(t) and before == "[" and after != "]"):
            digits, suffix = INT.match(t).groups()
            octal = len(digits) > 1 and digits[0] == "0" and digits[1] not in "xX"
            if not octal:
                n = int(digits.replace("'", ""), 0) + 1
                out.append(("constant", a, b, (hex(n) if digits[:2] in ("0x", "0X") else str(n)) + suffix))
        elif re.match(r"[A-Za-z_]\w*$", t) and (before in ("{", "}", ";", "else") or
                                                (before == ")" and heads_a_statement(toks, pair, i - 1))):
            k = i
            while toks[k + 1][0] in ("::", ".", "->") and re.match(r"[A-Za-z_]", toks[k + 2][0]):
                k += 2
            if toks[k + 1][0] == "(" and toks[k][0] not in NOT_A_NAME:
                shut = pair.get(k + 1)
                if shut and toks[shut + 1][0] == ";":
                    out.append(("call", a, toks[shut][2], "(void)0"))
        i += 1
    return out + parts(text, toks, pair, lo, hi)


def parts(text, toks, pair, lo, hi):
    """The parts of every && and || condition in the body, each dropped with the operator that binds it closest."""
    out, i, run = [], lo + 1, []   # run: the operators of the condition being read, begin: where it starts
    begin = i

    def close(end):
        cuts = [begin - 1] + run + [end]
        for n in range(len(cuts) - 1) if run else ():
            left, right = cuts[n], cuts[n + 1]
            use_left = n > 0 and (n == len(cuts) - 2 or toks[left][0] == "&&" or toks[right][0] == "||")
            a, b = (toks[left][1], toks[right - 1][2]) if use_left else (toks[left + 1][1], toks[right + 1][1])
            out.append(("part", a, b, ""))
    while i < hi:
        t = toks[i][0]
        if t in ("(", "[", "{") and i in pair:
            if t == "{":
                close(i)
                run, begin = [], i + 1
            out += parts(text, toks, pair, i, pair[i])
            i = pair[i] + 1
            if t == "{":
                run, begin = [], i
            continue
        if t in ("&&", "||") and text[toks[i][1] - 1].isspace():   # not the && of a reference type: int&& a
            run.append(i)
        elif t in (";", ",", "?", ":", "=", "return", "else"):
            close(i)
            run, begin = [], i + 1
        i += 1
    close(hi)
    return out


def heads_a_statement(toks, pair, shut):
    """Whether the ) at shut ends the head of an if, for or while, so a statement follows."""
    opened = next((o for o, c in pair.items() if c == shut), None)
    return opened is not None and toks[opened - 1][0] in ("if", "for", "while")


class Mutant:
    def __init__(self, path, function, op, k, start, end, new, first, last):
        self.id = "%s::%s#%s%d" % (path, function, op, k)
        self.path, self.function, self.start, self.end, self.new = path, function, start, end, new
        self.first, self.last = first, last   # the lines of the function's body

    def apply(self, text):
        return text[:self.start] + self.new + text[self.end:]


def generate(path, text):
    toks = tokens(text)
    pair, count, out = pairs(toks), {}, []
    for name, lo, hi in functions(toks, pair):
        head = lo
        while head and toks[head - 1][0] not in (";", "}", "{"):
            head -= 1
        first, last = text.count("\n", 0, toks[head][1]) + 1, text.count("\n", 0, toks[hi][1]) + 1
        for op, a, b, new in sites(text, toks, pair, lo, hi):
            count[name, op] = count.get((name, op), 0) + 1
            out.append(Mutant(path, name, op, count[name, op], a, b, new, first, last))
    return out


def read(path):
    with open(os.path.join(ROOT, path), encoding="utf-8", newline="") as f:
        return f.read()


def every(paths=None):
    return [m for p in (paths or MODULES) for m in generate(p, read(p))]


def spread(rows, limit):
    """At most limit of the rows, evenly over them."""
    return rows if len(rows) <= limit else [rows[i * len(rows) // limit] for i in range(limit)]


def changed_lines(diff):
    """{path: the lines of the new file that a unified diff adds, or that sit at a removal}."""
    out, path, line = {}, None, 0
    for l in diff.split("\n"):
        if l.startswith("+++ "):
            path = l[6:] if l.startswith("+++ b/") else None
        elif l.startswith("@@ "):
            line = int(re.match(r"@@ -\S+ \+(\d+)", l)[1])
        elif path and l.startswith("+"):
            out.setdefault(path, set()).add(line)
            line += 1
        elif path and l.startswith("-"):
            out.setdefault(path, set()).update((line - 1, line))
        elif l.startswith(" "):
            line += 1
    return out


def spot(diff, limit=SPOT_MAX):
    changed = changed_lines(diff)
    paths = [p for p in MODULES if p in changed]
    rows = [m for m in every(paths) if any(m.first <= n <= m.last for n in changed[m.path])] if paths else []
    # the conditions first: they decide who may do what, and few of their mutants survive
    first = spread([m for m in rows if re.search(r"#(guard|part|negate)\d+$", m.id)], limit)
    rest = [m for m in rows if not re.search(r"#(guard|part|negate)\d+$", m.id)]
    keep = {m.id for m in first + (spread(rest, limit - len(first)) if len(first) < limit else [])}
    return [m for m in rows if m.id in keep]


def night(n, limit):
    """Night n's share: with k nights to a full turn, every k-th mutant from the n-th on, so a
    module with k mutants or more is in every night."""
    rows = every()
    turns = -(-len(rows) // limit)
    return rows[n % turns::turns]


def judge(tests, timeout):
    """killed, survived, timeout or invalid (the mutant does not build), from the module's unit tests."""
    cmd = ["sim/run.sh", "pio", "test", "-e", "native", "-a", "--gtest_fail_fast"] + [x for t in tests for x in ("-f", t)]
    try:
        r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, errors="replace", timeout=timeout)
    except subprocess.TimeoutExpired:
        return "timeout"   # it never ends, or the host was too slow: neither caught nor survived
    if r.returncode == 0:
        return "survived"
    failed = r"test cases: [0-9]+ failed|[0-9]+ failed, [0-9]+ succeeded|\[FAILED\]|\[  FAILED  \]|Program received signal"
    return "killed" if re.search(failed, r.stdout + r.stderr) else "invalid"


def run(results, ids, judge=judge, timeout=600):
    """Try each mutant and restore its file. False when the clean tests do not pass: no verdict would mean anything."""
    by_id = {m.id: m for m in every(sorted({i.split("::")[0] for i in ids}))}
    missing = [i for i in ids if i not in by_id]
    if missing:
        sys.exit("no such mutant: " + ", ".join(missing))
    for path in sorted({by_id[i].path for i in ids}):
        if judge(MODULES[path], timeout) != "survived":
            print("the unit tests of %s do not pass on the clean source" % path)
            return False
    with open(results, "a", encoding="utf-8") as out:
        for i in ids:
            m = by_id[i]
            clean, file = read(m.path), os.path.join(ROOT, m.path)
            try:
                with open(file, "w", encoding="utf-8", newline="") as f:
                    f.write(m.apply(clean))
                verdict = judge(MODULES[m.path], timeout)
            finally:
                with open(file, "w", encoding="utf-8", newline="") as f:
                    f.write(clean)
            print("%-8s %s" % (verdict, i), flush=True)
            out.write(json.dumps({"id": i, "verdict": verdict}) + "\n")
            out.flush()
    return True


def survivors(rows):
    """{<file>::<function> <operator>: how many survived}."""
    out = {}
    for r in rows:
        if r["verdict"] == "survived":
            key = re.sub(r"#(\D+)\d+$", r" \1", r["id"])
            out[key] = out.get(key, 0) + 1
    return out


def known(text):
    rows = [l.rsplit(" ", 1) for l in text.split("\n") if l and not l.startswith("#")]
    return {k: int(n) for k, n in rows}


def beyond(rows, recorded):
    """A line for each function and operator with more survivors than recorded, naming the survivors."""
    out = []
    for key, n in sorted(survivors(rows).items()):
        if n > recorded.get(key, 0):
            stem = "#".join(key.rsplit(" ", 1))
            ids = [r["id"] for r in rows if r["verdict"] == "survived" and re.fullmatch(re.escape(stem) + r"\d+", r["id"])]
            out.append("%s: %d survived, %d known: %s" % (key, n, recorded.get(key, 0), ", ".join(i.rsplit("#", 1)[1] for i in ids)))
    return out


def report(rows):
    """Markdown: killed and survived per module, then the functions with a survivor and which they are."""
    modules, funcs = {}, {}
    for r in rows:
        path, rest = r["id"].split("::", 1)
        name, op = rest.rsplit("#", 1)
        for table, key in ((modules, path), (funcs, (path, name))):
            table.setdefault(key, {"killed": 0, "survived": 0, "timeout": 0, "invalid": 0, "left": []})[r["verdict"]] += 1
        if r["verdict"] == "survived":
            funcs[path, name]["left"].append(op)
    out = ["| Module | Killed | Survived | Timed out | Did not build |", "| --- | --- | --- | --- | --- |"]
    out += ["| `%s` | %d | %d | %d | %d |" % (p, c["killed"], c["survived"], c["timeout"], c["invalid"]) for p, c in sorted(modules.items())]
    left = [(k, c) for k, c in sorted(funcs.items()) if c["left"]]
    if left:
        out += ["", "| Function with survivors | Killed | Survived | Which |", "| --- | --- | --- | --- |"]
        out += ["| `%s::%s` | %d | %d | %s |" % (p, n, c["killed"], c["survived"], " ".join(c["left"])) for (p, n), c in left]
    return "\n".join(out)


def main(argv):
    mode, args = (argv[1] if len(argv) > 1 else ""), argv[2:]
    if mode == "list":
        print("\n".join(m.id for m in every(args)))
    elif mode == "spot":
        with open(args[0], encoding="utf-8", errors="replace") as f:
            print("\n".join(m.id for m in spot(f.read(), int(args[1]) if len(args) > 1 else SPOT_MAX)))
    elif mode == "night":
        print("\n".join(m.id for m in night(int(args[0]), int(args[1]))))
    elif mode == "show":
        m = next(x for x in every([args[0].split("::")[0]]) if x.id == args[0])
        text = read(m.path)
        print("".join(difflib.unified_diff(text.splitlines(True), m.apply(text).splitlines(True), m.path, m.id, n=1)), end="")
    elif mode == "run":
        return 0 if run(args[0], args[1:]) else 1
    elif mode in ("report", "check", "record"):
        rows = []
        for p in args:
            with open(p, encoding="utf-8") as f:
                rows += [json.loads(l) for l in f if l.strip()]
        if mode == "report":
            print(report(rows))
        elif mode == "record":
            print("\n".join("%s %d" % kv for kv in sorted(survivors(rows).items())))
        else:
            new = beyond(rows, known(read(SURVIVORS)))
            for l in new:
                print("NEW SURVIVOR " + l)
            print("%d mutants, %d functions with a new survivor" % (len(rows), len(new)))
            return 1 if new or not rows else 0
    else:
        sys.exit(__doc__)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
