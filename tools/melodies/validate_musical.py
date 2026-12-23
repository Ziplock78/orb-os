#!/usr/bin/env python3
"""Validator for musical.json. Reuses the shared validate.py (check_tune) and layers the musical-file rules on top:
 - authenticity in {"exact opening","simplified","approximate"}  (shared validator only knows exact/common variant/unverified)
 - 6-16 sounding notes per section (shared one stops at 14)
 - strike_midi 55..72, ms_per_tick 80..250, exactly 4 sections, tick sums, pitch 55..96 (via shared check)
 - interval sanity: adjacent sounding notes within a section must not leap > 12 semitones
usage: validate_musical.py [musical.json]
"""
import json, os, sys, re
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import validate as shared

AUTH = ("exact opening", "simplified", "approximate")


def main(path):
    data = json.load(open(path))
    bad = 0
    ids = set()
    print("==", path, "(%d entries)" % len(data["melodies"]))
    for e in data["melodies"]:
        errs = []
        for k in ("id", "name", "category", "kind", "source", "authenticity", "notes"):
            if not e.get(k): errs.append("missing/empty " + k)
        if e.get("id") in ids: errs.append("duplicate id")
        ids.add(e.get("id"))
        if not re.fullmatch(r"[a-z0-9_]+", e.get("id", "")): errs.append("id not snake_case")
        if e.get("category") != "musical" or e.get("kind") != "tune": errs.append("category/kind wrong")
        if e.get("authenticity") not in AUTH: errs.append("bad authenticity %r" % e.get("authenticity"))
        if not str(e.get("source", "")).startswith("http"): errs.append("source must cite a URL")
        if not 55 <= e.get("strike_midi", 0) <= 72: errs.append("strike_midi outside 55..72")
        if not 80 <= e.get("ms_per_tick", 0) <= 250: errs.append("ms_per_tick outside 80..250")
        sub = []
        lines, rng = shared.check_tune(e, sub)
        for s in sub:  # shared 6-14 rule superseded by 6-16
            m = re.match(r"sec (\d+) has (\d+) notes", s)
            if m and 6 <= int(m.group(2)) <= 16: continue
            errs.append(s)
        for i, sec in enumerate(e["sections"]):
            prev = None
            for tok in sec.split():
                p = [int(x) for x in tok.split(":")[0].split("+")]
                if p == [0]: continue
                top = max(p)
                if prev is not None and abs(top - prev) > 12:
                    errs.append("sec %d leap %d->%d > 12 semitones" % (i + 1, prev, top))
                prev = top
        print("  [%s] %s  %s  %s  ms/tick=%s strike=%s" % ("FAIL" if errs else "ok", e.get("id"), e.get("authenticity"), rng, e.get("ms_per_tick"), e.get("strike_midi")))
        for l in lines: print(l)
        for er in errs: print("    ERROR:", er)
        bad += bool(errs)
    print("RESULT:", "FAILURES: %d" % bad if bad else "all ok")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "musical.json")))
