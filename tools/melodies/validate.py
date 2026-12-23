#!/usr/bin/env python3
"""Validate Orb melody JSON files (bells + tune kinds).

usage: validate.py file.json [file2.json ...]   (default: every *.json next to this script)
Exit status 1 if any entry fails.  Prints a per-entry report with tick sums per section.
"""
import json, sys, glob, os

LO, HI = 55, 96

def check_tune(e, errs):
    for k in ("ms_per_tick", "strike_midi", "sections", "source", "authenticity"):
        if k not in e: errs.append("missing " + k)
    secs = e.get("sections", [])
    if len(secs) != 4: errs.append("need exactly 4 sections, got %d" % len(secs))
    pitches, lines = [], []
    for i, s in enumerate(secs):
        ticks = notes = 0
        for tok in s.split():
            try:
                p, t = tok.split(":"); t = int(t)
                ps = [int(x) for x in p.split("+")]
            except Exception:
                errs.append("sec %d bad token %r" % (i + 1, tok)); continue
            if not 1 <= t <= 32: errs.append("sec %d tick %d out of 1..32 (%s)" % (i + 1, t, tok))
            if len(ps) > 2: errs.append("sec %d >2-note chord %s" % (i + 1, tok))
            if ps != [0]:
                if 0 in ps: errs.append("sec %d rest inside chord %s" % (i + 1, tok))
                notes += 1; pitches += ps
            ticks += t
        if not 6 <= notes <= 14: errs.append("sec %d has %d notes (want 6-14)" % (i + 1, notes))
        lines.append("    sec%d: %2d notes, %3d ticks = %.1fs" % (i + 1, notes, ticks, ticks * e.get("ms_per_tick", 0) / 1000))
    bad = [p for p in pitches if not LO <= p <= HI]
    if bad: errs.append("pitches outside %d..%d: %s" % (LO, HI, sorted(set(bad))))
    rng = "pitch %d..%d" % (min(pitches), max(pitches)) if pitches else "no pitches"
    return lines, rng

def check_bells(e, errs):
    for k in ("bell_midi", "unit_s", "strike_midi", "source", "authenticity"):
        if k not in e: errs.append("missing " + k)
    n = len(e.get("bell_midi", []))
    lines = []
    seqs = []
    ph = e.get("phrases")
    if ph is not None:
        if len(ph) != 5: errs.append("phrases must be 5 strings")
        for i, p in enumerate(ph):
            seqs.append(("phrase%d" % (i + 1), [int(c) for c in p]))
    for qi, q in enumerate(e.get("quarters") or []):
        for pi, p in enumerate(q):
            seqs.append(("Q%d.%d" % (qi + 1, pi + 1), p))
    if not seqs: errs.append("no phrases and no quarters")
    for name, s in seqs:
        if not s or min(s) < 1 or max(s) > n: errs.append("%s uses bell outside 1..%d: %s" % (name, n, s))
        lines.append("    %s: %d notes, %.1fs" % (name, len(s), (len(s) + 1) * e.get("unit_s", 0)))
    for m in e.get("bell_midi", []) + [e.get("strike_midi", 60)]:
        if not 36 <= m <= 100: errs.append("midi %d implausible" % m)
    if e.get("bell_midi") != sorted(e.get("bell_midi", [])): errs.append("bell_midi not ascending")
    return lines, "bells %d, midi %s" % (n, e.get("bell_midi"))

def main(paths):
    bad = 0
    for path in paths:
        data = json.load(open(path))
        entries = data["melodies"] if isinstance(data, dict) else data
        print("== %s (%d entries)" % (path, len(entries)))
        ids = set()
        for e in entries:
            errs = []
            for k in ("id", "name", "category", "kind"):
                if k not in e: errs.append("missing " + k)
            if e.get("id") in ids: errs.append("duplicate id")
            ids.add(e.get("id"))
            if e.get("authenticity") not in ("exact", "common variant", "unverified", None): errs.append("bad authenticity")
            fn = {"tune": check_tune, "bells": check_bells}.get(e.get("kind"))
            lines, summ = fn(e, errs) if fn else ([], "?") 
            if not fn: errs.append("unknown kind")
            print("  [%s] %s (%s) %s  %s" % ("FAIL" if errs else "ok", e.get("id"), e.get("kind"), e.get("authenticity"), summ))
            for l in lines: print(l)
            for er in errs: print("    ERROR:", er)
            bad += bool(errs)
    print("RESULT:", "FAILURES: %d" % bad if bad else "all ok")
    return 1 if bad else 0

if __name__ == "__main__":
    here = os.path.dirname(os.path.abspath(__file__))
    sys.exit(main(sys.argv[1:] or sorted(glob.glob(os.path.join(here, "*.json")))))
