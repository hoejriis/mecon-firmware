# tools/mecon_snapshot.py: a board's whole state as one document (#202)
T=sim/tests/test_snapshot.py
U=tools/tests/test_mecon_snapshot.py
F=tools/mecon_snapshot.py
mutate snapshot_masked_key_leaks $F '            out[k] = v if v is None or v == "" or isinstance(v, bool) else MASK' '            out[k] = v' "$U $T"
mutate snapshot_write_only_value_leaks $F '            out[k] = v if v in ("set", "unset", None) else MASK' '            out[k] = v' "$U"
mutate snapshot_failed_read_counted_ok $F '            (self.unsupported if e.unsupported else self.failed).append(name)' '            self.unsupported.extend([name] if e.unsupported else [])' "$U"
mutate snapshot_unknown_op_counted_failed $F '        return self.answer["status"] == "unknown-op" or \' '        return False or \' "$U"
mutate snapshot_opens_the_port_itself $F '        client, close = connect(a.port, a.console, wait_s=5)' '        client, close = connect(a.port, wait_s=5)' "$U"
