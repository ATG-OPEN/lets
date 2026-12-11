# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 ATG
"""Trains the network of nn.c on gen.py's sentences, makes it integer and writes nn.bin.

    .venv/bin/python train.py [--n 120000] [--epochs 10] [--seed 1] [--c 32] [--v 1024]

Prints the float and the integer network's scores on sentences it never saw; writes nn.bin
(the board's /user/nn.bin) and nn.txt (what was made, the scores).
"""
import argparse
import struct
import time

import numpy as np
import torch
import torch.nn as tnn
import torch.nn.functional as F

import gen
import nnlib

DIL = [1, 2, 4]


class Net(tnn.Module):
    def __init__(self, v, c):
        super().__init__()
        self.E = tnn.Embedding(v, c)
        tnn.init.normal_(self.E.weight, std=0.3)
        self.convs = tnn.ModuleList([tnn.Conv1d(c, c, 3, padding=d, dilation=d) for d in DIL])
        self.tag = tnn.Linear(2 * c, len(nnlib.TAGS))
        self.act = tnn.Linear(c, len(nnlib.ACTS))
        self.cond = tnn.Linear(c, len(nnlib.CONDS))

    def forward(self, feat, mask, drop=0.0, keep=None):
        e = self.E(feat)                                  # B T 4 C
        if drop > 0:
            k = (torch.rand(e.shape[0], e.shape[1], 1, 1) >= drop).float()
            e = torch.cat([e[:, :, :1] * k, e[:, :, 1:]], 2)
        m = mask.unsqueeze(1)
        x = e.sum(2) * mask.unsqueeze(2)
        if keep is not None:
            keep.append(x)
        x = x.transpose(1, 2)
        for conv in self.convs:
            x = F.relu(conv(x)) * m
            if keep is not None:
                keep.append(x)
        g = x.max(2).values
        h = x.transpose(1, 2)
        t = self.tag(torch.cat([h, g.unsqueeze(1).expand(-1, h.shape[1], -1)], 2))
        return t, self.act(g), self.cond(g)


def encode(samples, v):
    n = len(samples)
    feat = np.zeros((n, nnlib.TMAX, 4), dtype=np.int64)
    mask = np.zeros((n, nnlib.TMAX), dtype=np.float32)
    tags = np.full((n, nnlib.TMAX), -100, dtype=np.int64)
    act = np.zeros(n, dtype=np.int64)
    cond = np.zeros(n, dtype=np.int64)
    for i, (text, tg, a, c) in enumerate(samples):
        s, ws = nnlib.words(text)
        for t, (x, y) in enumerate(ws):
            feat[i, t] = nnlib.features(s[x:y], v)
            mask[i, t] = 1
            tags[i, t] = tg[t]
        act[i], cond[i] = a, c
    return [torch.tensor(a) for a in (feat, mask, tags, act, cond)]


def score(pred_tags, pred_act, pred_cond, tags, act, cond):
    ok = ((pred_tags == tags) | (tags == -100)).all(1) & (pred_act == act) & (pred_cond == cond)
    return ok.float().mean().item()


# ---- integer ----

def ms(r):
    """r as m / 2^s, m < 2^15"""
    s = 0
    while s < 40 and round(r * 2 ** (s + 1)) <= 32767:
        s += 1
    return int(round(r * 2 ** s)), s


def quantize(net, feat, mask, v, c):
    keep = []
    with torch.no_grad():
        net(feat, mask, keep=keep)
    sel = mask.bool()
    x0 = keep[0][sel]
    ranges = [float(np.percentile(x0.abs().numpy(), 99.99))]
    for x in keep[1:]:
        ranges.append(float(np.percentile(x.transpose(1, 2)[sel].numpy(), 99.99)))
    sx = [r / 127 for r in ranges]

    E = net.E.weight.detach().numpy()
    se = np.abs(E).max() / 127
    q = {"V": v, "C": c, "dil": DIL, "E": np.clip(np.round(E / se), -127, 127).astype(np.int8)}
    q["m0"], q["s0"] = ms(se / sx[0])
    q["layers"] = []
    for li, conv in enumerate(net.convs):
        W = conv.weight.detach().numpy().transpose(0, 2, 1).reshape(c, 3 * c)    # [o][k][c]
        b = conv.bias.detach().numpy()
        sw = np.maximum(np.abs(W).max(1), 1e-9) / 127
        Wq = np.clip(np.round(W / sw[:, None]), -127, 127).astype(np.int8)
        Bq = np.round(b / (sw * sx[li])).astype(np.int64)
        M, S = zip(*[ms(sw[o] * sx[li] / sx[li + 1]) for o in range(c)])
        q["layers"].append((Wq, Bq, np.array(M), np.array(S)))
    sl = sx[-1]
    for name, lin in (("t", net.tag), ("a", net.act), ("c", net.cond)):
        W = lin.weight.detach().numpy()
        b = lin.bias.detach().numpy()
        sw = np.abs(W).max() / 127
        q["W" + name] = np.clip(np.round(W / sw), -127, 127).astype(np.int8)
        q["B" + name] = np.round(b / (sw * sl)).astype(np.int64)
    return q


def write(q, path):
    c = q["C"]
    out = bytearray(b"NN1T")
    out += struct.pack("<HBBBBBB", q["V"], c, len(q["layers"]), len(nnlib.TAGS), len(nnlib.ACTS),
                       len(nnlib.CONDS), nnlib.TMAX)
    out += bytes(q["dil"] + [0] * (4 - len(q["dil"])))
    out += struct.pack("<hB", q["m0"], q["s0"])
    out += bytes(32 - len(out))
    out += q["E"].tobytes()
    for Wq, Bq, M, S in q["layers"]:
        for o in range(c):
            out += Wq[o].tobytes() + struct.pack("<ihB", int(Bq[o]), int(M[o]), int(S[o]))
    for name in "tac":
        W, B = q["W" + name], q["B" + name]
        for j in range(W.shape[0]):
            out += W[j].tobytes() + struct.pack("<i", int(B[j]))
    with open(path, "wb") as f:
        f.write(out)
    return len(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--n", type=int, default=120000)
    ap.add_argument("--epochs", type=int, default=10)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--c", type=int, default=32)
    ap.add_argument("--v", type=int, default=1024)
    ap.add_argument("--out", default="nn.bin")
    a = ap.parse_args()
    torch.manual_seed(a.seed)
    gen.R.seed(a.seed)
    t0 = time.time()
    train = encode([gen.sample() for _ in range(a.n)], a.v)
    gen.R.seed(a.seed + 1000)
    test_samples = [gen.sample() for _ in range(3000)]
    test = encode(test_samples, a.v)
    print("data %.0f s" % (time.time() - t0))

    net = Net(a.v, a.c)
    opt = torch.optim.Adam(net.parameters(), lr=3e-3)
    steps = a.epochs * (a.n // 256)
    sched = torch.optim.lr_scheduler.OneCycleLR(opt, max_lr=3e-3, total_steps=steps)
    for ep in range(a.epochs):
        net.train()
        perm = torch.randperm(a.n)
        tot = 0
        for i in range(0, a.n - 255, 256):
            idx = perm[i:i + 256]
            feat, mask, tags, act, cond = (x[idx] for x in train)
            t, ac, co = net(feat, mask, drop=0.1)
            loss = F.cross_entropy(t.reshape(-1, t.shape[-1]), tags.reshape(-1), ignore_index=-100) + \
                F.cross_entropy(ac, act) + F.cross_entropy(co, cond)
            opt.zero_grad()
            loss.backward()
            opt.step()
            sched.step()
            tot += loss.item()
        net.eval()
        with torch.no_grad():
            t, ac, co = net(test[0], test[1])
            s = score(t.argmax(2), ac.argmax(1), co.argmax(1), test[2], test[3], test[4])
        print("epoch %d loss %.4f  sentences right %.2f %%" % (ep + 1, tot / (a.n // 256), 100 * s))

    q = quantize(net, train[0][:8000], train[1][:8000], a.v, a.c)
    size = write(q, a.out)
    right = 0
    for text, tg, ac, co in test_samples[:1500]:
        _, tags, ia, ic = nnlib.run_int(q, text)
        right += tags == list(tg[:len(tags)]) and ia == ac and ic == co
    iscore = right / 1500
    msg = "%s: V %d C %d layers %d (dil %s), %d bytes; float %.2f %%, integer %.2f %% of unseen sentences right" % (
        a.out, a.v, a.c, len(DIL), DIL, size, 100 * s, 100 * iscore)
    print(msg)
    with open(a.out.rsplit(".", 1)[0] + ".txt", "w") as f:
        f.write(msg + "\ntrained: n %d epochs %d seed %d, %s\n" % (a.n, a.epochs, a.seed, time.strftime("%Y-%m-%d %H:%M")))


if __name__ == "__main__":
    main()
