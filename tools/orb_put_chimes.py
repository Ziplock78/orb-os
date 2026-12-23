#!/usr/bin/env python3
"""Copy chime packs onto the Orb's SD card over the USB cable (no SD card reader needed).

    python3 tools/orb_put_chimes.py ~/Downloads/orb-chimes/*.chimes

Uses the same put-begin / put-data / put-end commands as theme installs, with the slug "chimes",
so the files land in /chimes on the card. Needs pyserial and permission on the serial port.
"""
import base64, glob, json, os, sys, time
import serial

PORT = os.environ.get("ORB_PORT", "/dev/ttyACM0")

def talk(s, line, wait=3.0):
    s.write(("?orb " + line + "\n").encode())
    end = time.time() + wait
    buf = b""
    while time.time() < end:
        buf += s.read(s.in_waiting or 1)
        for ln in buf.decode("utf-8", "replace").splitlines():
            i = ln.find("{")
            if i >= 0 and ln.rstrip().endswith("}"):
                try: return json.loads(ln[i:])
                except ValueError: pass
    raise SystemExit("no reply to: " + line[:40])

def main():
    files = [os.path.expanduser(f) for a in sys.argv[1:] for f in (glob.glob(os.path.expanduser(a)) or [a])]
    if not files: raise SystemExit(__doc__)
    s = serial.Serial(PORT, 115200, timeout=0.2)
    time.sleep(0.3); s.reset_input_buffer()
    for f in files:
        data = open(f, "rb").read()
        name = os.path.basename(f).replace(" ", "_")
        r = talk(s, "put-begin chimes %s %d" % (name, len(data)))
        if not r.get("ok"): raise SystemExit("put-begin %s: %s" % (name, r))
        for i in range(0, len(data), 300):
            r = talk(s, "put-data " + base64.b64encode(data[i:i + 300]).decode())
            if not r.get("ok"): raise SystemExit("put-data failed: %s" % r)
        r = talk(s, "put-end")
        if not r.get("ok"): raise SystemExit("put-end %s: %s" % (name, r))
        print("sent %-22s %6d bytes" % (name, len(data)))
    talk(s, "put-done")
    print("done")

if __name__ == "__main__":
    main()
