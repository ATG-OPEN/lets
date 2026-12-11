# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 ATG
"""The parts of nn.c the trainer needs, the same to the bit: the words, their 4 rows, the integer
network (to check the exported model before a board runs it)."""

TAGS = ["O", "OBJ", "VAL", "UNIT", "COBJ", "CVAL", "CUNIT", "DVAL", "DUNIT", "COUNT", "WVAL", "WUNIT"]
ACTS = ["unknown", "on", "off", "toggle", "get", "set", "pulse", "list", "follow", "inverse", "cancel"]
CONDS = ["", ">", "<", "="]
TMAX = 20
TEXT_MAX = 96


def kind(ch):
    if "a" <= ch <= "z" or "0" <= ch <= "9" or ch in "._%-":
        return 1
    if ch in "<>=!":
        return 2
    return 0


def is_number(s):
    i = 0
    while i < len(s) and s[i].isdigit():
        i += 1
    if i == 0:
        return False
    if i == len(s):
        return True
    if s[i] != "." or i + 1 == len(s):
        return False
    return all(c.isdigit() for c in s[i + 1:])


def lower(text):
    return "".join(chr(ord(c) + 32) if "A" <= c <= "Z" else c for c in text[:TEXT_MAX])


def words(text):
    """[(start, end)] of nn.c's words in lower(text) (TMAX at most)"""
    s = lower(text)
    out = []

    def add(a, b):
        if b > a and len(out) < TMAX:
            out.append((a, b))

    i, n = 0, len(s)
    while i < n:
        k = kind(s[i])
        if k == 0:
            i += 1
            continue
        j = i
        while j < n and kind(s[j]) == k:
            j += 1
        if k == 2:
            add(i, j)
            i = j
            continue
        a, b = i, j
        while a < b and s[a] in ".-":
            a += 1
        while b > a and s[b - 1] in ".-":
            b -= 1
        d = a
        while d < b and s[d].isdigit():
            d += 1
        if d > a and d + 1 < b and s[d] == "." and s[d + 1].isdigit():
            d += 1
            while d < b and s[d].isdigit():
                d += 1
        if a < d < b:
            e = d
            while e < b and ("a" <= s[e] <= "z" or s[e] == "%"):
                e += 1
            if e == b:
                add(a, d)
                add(d, b)
                i = j
                continue
        add(a, b)
        i = j
    return s, out


def fnv(salt, s):
    h = 2166136261
    for b in salt.encode("latin-1") + s.encode("latin-1", "replace"):
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def features(tok, v):
    t = tok[:15]
    shape = []
    for c in t:
        ch = "a" if "a" <= c <= "z" else "9" if c.isdigit() else c
        if not shape or shape[-1] != ch:
            shape.append(ch)
    if is_number(t):
        f = [fnv("w", "#"), fnv("p", "#"), fnv("s", "#")]
    else:
        m = min(3, len(t))
        f = [fnv("w", t), fnv("p", t[:m]), fnv("s", t[len(t) - m:])]
    f.append(fnv("h", "".join(shape)))
    return [x % v for x in f]


# ---- the integer network (nn.c) ----

def rq(acc, m, s, lo):
    p = acc * m
    if s > 0:
        p = (p + (1 << (s - 1))) >> s
    return max(lo, min(127, p))


def run_int(q, text):
    """q: the exported model (export.quantize). -> (tokens, tags, act, cond)"""
    import numpy as np
    s, spans = words(text)
    toks = [s[a:b] for a, b in spans]
    n = len(toks)
    if n == 0:
        return toks, [], 0, 0
    C = q["C"]
    x = np.zeros((n, C), dtype=np.int64)
    for t, tok in enumerate(toks):
        e = sum(q["E"][f].astype(np.int64) for f in features(tok, q["V"]))
        x[t] = [rq(int(v), q["m0"], q["s0"], -127) for v in e]
    g = np.zeros(C, dtype=np.int64)
    for li, (W, B, M, S) in enumerate(q["layers"]):
        d = q["dil"][li]
        pad = np.zeros((n + 2 * d, C), dtype=np.int64)
        pad[d:d + n] = x
        y = np.zeros((n, C), dtype=np.int64)
        for t in range(n):
            win = np.concatenate([pad[t], pad[t + d], pad[t + 2 * d]])
            acc = W.astype(np.int64) @ win + B
            y[t] = [rq(int(acc[o]), int(M[o]), int(S[o]), 0) for o in range(C)]
        x = y
    g = x.max(axis=0)
    tags = []
    for t in range(n):
        sc = q["Wt"].astype(np.int64) @ np.concatenate([x[t], g]) + q["Bt"]
        tags.append(int(np.argmax(sc)))
    a = int(np.argmax(q["Wa"].astype(np.int64) @ g + q["Ba"]))
    c = int(np.argmax(q["Wc"].astype(np.int64) @ g + q["Bc"]))
    return toks, tags, a, c
