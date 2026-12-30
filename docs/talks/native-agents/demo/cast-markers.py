#!/usr/bin/env python3
"""Post-process asciicast v3 recordings for the slides.

  ./cast-markers.py file.cast [...]      (idempotent: old markers are replaced)

* adds chapter markers ("m" events) that the slide player can skip between:
  every "▶ Section:" header, every "$ command", the first OutOfMemoryError,
  markers closer than MIN_GAP s to the previous
  one are dropped (nothing to skip there)
* replaces this laptop's absolute paths (repo root, demo dir, any /Users/<name>/ or
  /home/<name>/ home directory) and the host name with placeholders, so the
  recordings don't show a home directory or a machine name
"""
import json
import os
import re
import socket
import sys

MIN_GAP = 1.0
DEMO_DIR = os.path.dirname(os.path.abspath(__file__)) + "/"
REPO_DIR = os.path.abspath(os.path.join(DEMO_DIR, "../../../.."))
HOME_RX = re.compile(r"/(?:Users|home)/[^/\s\"']+")
HOSTS = {h for h in (socket.gethostname(), socket.gethostname().split(".")[0], os.environ.get("HOSTNAME", ""), os.environ.get("BUILD_BOX_HOST", "")) if len(h) > 2}
ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")

RULES = [
    (re.compile(r"^▶\s*(.+?):?\s*$"), lambda m: m.group(1)),
    (re.compile(r"^\$\s+(.+)$"), lambda m: short_cmd(m.group(1))),
    (re.compile(r"java\.lang\.OutOfMemoryError|OutOfMemoryError:"), lambda m: "OutOfMemoryError"),
]


def scrub(text):
    text = text.replace(DEMO_DIR, "./").replace(REPO_DIR + "/", "").replace(REPO_DIR, ".")
    text = HOME_RX.sub("~", text)
    for h in HOSTS:
        text = text.replace(h, "localhost")
    return text


def short_cmd(cmd):
    cmd = re.sub(r"\s+#.*$", "", cmd)                 # drop trailing comments
    cmd = re.sub(r"(\S+/)+(\S+)", r"\2", cmd)         # paths -> basenames
    cmd = re.sub(r"^(AUTO|PACE)=\S+\s+", "", cmd)
    return cmd if len(cmd) <= 48 else cmd[:47] + "…"


def label_for(text):
    for line in ANSI.sub("", text).replace("\r", "").split("\n"):
        line = line.strip()
        for rx, mk in RULES:
            m = rx.search(line)
            if m:
                return mk(m)
    return None


def process(path):
    lines = open(path, encoding="utf-8").read().splitlines()
    header = lines[0]
    # removing old markers loses their intervals: fold them back in
    raw = [json.loads(l) for l in lines[1:] if l.strip()]
    events, carry = [], 0.0
    for e in raw:
        if e[1] == "m":
            carry += e[0]
            continue
        e[0] = round(e[0] + carry, 6)
        carry = 0.0
        events.append(e)

    out, t, last_mark, seen_oom, n = [], 0.0, -1e9, False, 0
    for e in events:
        t += e[0]
        if e[1] == "o":
            e[2] = scrub(e[2])
            lab = label_for(e[2])
            if lab == "OutOfMemoryError" and seen_oom:
                lab = None
            if lab and t - last_mark >= MIN_GAP:
                seen_oom = seen_oom or lab == "OutOfMemoryError"
                out.append([e[0], "m", lab])
                e = [0.0, e[1], e[2]]
                last_mark, n = t, n + 1
        out.append(e)
    with open(path, "w", encoding="utf-8") as f:
        f.write(scrub(header) + "\n")
        for e in out:
            f.write(json.dumps(e, ensure_ascii=False) + "\n")
    print(f"{os.path.basename(path)}: {n} markers")


if __name__ == "__main__":
    for p in sys.argv[1:]:
        process(p)
