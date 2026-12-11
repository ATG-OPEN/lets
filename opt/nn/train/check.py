# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 ATG
"""The C network (nn-host) against the trainer's integer one (nnlib.run_int) on the same model:
every word, tag, action and condition must be the same, in RAM and with the work file.

    python check.py NN_HOST MODEL [N]
"""
import os
import struct
import subprocess
import sys
import tempfile

import numpy as np

import gen
import nnlib


def load(path):
    b = open(path, "rb").read()
    assert b[:4] == b"NN1T", "not a model"
    v, c, l, nt, na, nc, _ = struct.unpack_from("<HBBBBBB", b, 4)
    q = {"V": v, "C": c, "dil": list(b[12:12 + l])}
    q["m0"], q["s0"] = struct.unpack_from("<hB", b, 16)
    at = 32
    q["E"] = np.frombuffer(b, np.int8, v * c, at).reshape(v, c)
    at += v * c
    q["layers"] = []
    for _ in range(l):
        W, B, M, S = [], [], [], []
        for _ in range(c):
            W.append(np.frombuffer(b, np.int8, 3 * c, at))
            bb, m, s = struct.unpack_from("<ihB", b, at + 3 * c)
            B.append(bb)
            M.append(m)
            S.append(s)
            at += 3 * c + 7
        q["layers"].append((np.array(W), np.array(B, dtype=np.int64), M, S))
    for name, rows, width in (("t", nt, 2 * c), ("a", na, c), ("c", nc, c)):
        W, B = [], []
        for _ in range(rows):
            W.append(np.frombuffer(b, np.int8, width, at))
            B.append(struct.unpack_from("<i", b, at + width)[0])
            at += width + 4
        q["W" + name], q["B" + name] = np.array(W), np.array(B, dtype=np.int64)
    assert at == len(b), "size"
    return q


def main():
    host, model = sys.argv[1], sys.argv[2]
    n = int(sys.argv[3]) if len(sys.argv) > 3 else 400
    q = load(model)
    gen.R.seed(7)
    texts = [gen.sample()[0] for _ in range(n)]
    texts += ["", "   ", "TURN LED1 ON!!", "if vin>5 then led1 off", "x" * 200, "1.2.3 5v6 ..-- <>= 9%",
              "set fan to 0.005", "pulse relay 1 for 1.5 s"]
    bad = 0
    for work in (None, os.path.join(tempfile.mkdtemp(), "nn.w")):
        cmd = [host, "-v"] + (["-w", work] if work else []) + [model]
        out = subprocess.run(cmd, input="\n".join(texts) + "\n", capture_output=True, text=True).stdout
        lines = out.split("\n")
        for text, line in zip(texts, lines):
            toks, tags, a, c = nnlib.run_int(q, text)
            if not toks:
                ok = line.endswith("unknown")
            else:
                left, mid, _ = line.split(" | ", 2)
                pairs = [w.rsplit("/", 1) for w in left.split(" ")]
                ok = [p[0] for p in pairs] == [t[:31] for t in toks] and \
                    [nnlib.TAGS.index(p[1]) for p in pairs] == tags and mid == "%d %d" % (a, c)
            if not ok:
                bad += 1
                if bad <= 5:
                    print("DIFFERENT:", repr(text), "\n  C:", line, "\n  py:", toks, tags, a, c)
    total = 2 * len(texts)
    print("check: %d of %d sentences the same in C and Python (RAM and work file)" % (total - bad, total))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
