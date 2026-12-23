#!/usr/bin/env python3
"""Validate christmas.json: reuses the shared validate.check_tune (pitch range 55..96, tick 1..32, 6-14 notes/section,
exactly 4 sections) and adds the Christmas-task checks (authenticity vocab, strike range, category, tick/length sanity).
The shared validate.py only knows authenticity exact|common variant|unverified, so we feed it a stand-in value for that field."""
import json, os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import validate

AUTH = ("exact opening", "simplified", "approximate")

def main(path):
    data = json.load(open(path))
    bad = 0
    ids = set()
    for e in data["melodies"]:
        errs = []
        for k in ("id", "name", "category", "kind", "ms_per_tick", "strike_midi", "sections", "source", "authenticity", "notes"):
            if k not in e: errs.append("missing " + k)
        if e.get("category") != "christmas": errs.append("category != christmas")
        if e.get("kind") != "tune": errs.append("kind != tune")
        if e.get("authenticity") not in AUTH: errs.append("authenticity not in %s" % (AUTH,))
        if e.get("id") in ids: errs.append("duplicate id")
        ids.add(e.get("id"))
        if not 55 <= e.get("strike_midi", 0) <= 72: errs.append("strike_midi out of 55..72")
        if not 60 <= e.get("ms_per_tick", 0) <= 250: errs.append("ms_per_tick implausible")
        if not all(c.islower() or c.isdigit() or c == "_" for c in e.get("id", "")): errs.append("id not snake_case")
        proxy = dict(e, authenticity="exact")
        lines, rng = validate.check_tune(proxy, errs)
        total = sum(int(t.split(":")[1]) for s in e["sections"] for t in s.split())
        print("  [%s] %-30s %-13s %s  total %d ticks = %.1fs (hour strike excluded)" % ("FAIL" if errs else "ok", e["id"], e["authenticity"], rng, total, total * e["ms_per_tick"] / 1000))
        for l in lines: print(l)
        for er in errs: print("    ERROR:", er)
        bad += bool(errs)
    print("RESULT:", "FAILURES: %d" % bad if bad else "all ok (%d entries)" % len(data["melodies"]))
    return 1 if bad else 0

if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "christmas.json")))
