#!/usr/bin/env python3
"""ParaCarve synthetic disk-image generator.

Builds a raw disk image (dd format) that looks like a used drive with no
file system metadata: real JPEG / PNG / GIF / PDF / ZIP files placed at
block-aligned offsets, separated by random, zero and text "filler" data.
A chosen fraction of JPEG and PNG files is split into TWO fragments with a
gap of unrelated random blocks in between (to test fragment recovery).

Every placed file is recorded in a ground-truth JSON manifest (type, offset,
length, fragments, SHA-256) so the carver's output can be scored exactly.

All content is synthetic (generated pictures, documents and archives): no
personal or third-party data is involved.

usage:
  imagegen.py --size-mb 512 --seed 2 --frag-rate 0.2 --out img.dd --truth img.truth.json
"""
import argparse
import hashlib
import io
import json
import os
import zipfile

import numpy as np
from PIL import Image, ImageDraw

BLOCK = 4096
WORDS = ("forensic carving parallel thread process memory signature header footer "
         "block sector disk image cluster recovery evidence analyst chain custody "
         "hash validate fragment gap scan automaton speedup efficiency island data").split()

# ----------------------------------------------------------------- pool files

def _canvas(rng, w, h):
    """Procedural picture: colour gradients + shapes + noise."""
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    c = rng.uniform(0, 255, size=(3, 3))
    arr = np.stack([c[k, 0] + (c[k, 1] - c[k, 0]) * x / w + (c[k, 2] - c[k, 0]) * y / h
                    for k in range(3)], axis=-1) % 256
    img = Image.fromarray(arr.astype(np.uint8), "RGB")
    d = ImageDraw.Draw(img)
    for _ in range(int(rng.integers(5, 40))):
        x0, y0 = int(rng.integers(0, w)), int(rng.integers(0, h))
        x1, y1 = x0 + int(rng.integers(10, w // 2)), y0 + int(rng.integers(10, h // 2))
        col = tuple(int(v) for v in rng.integers(0, 256, 3))
        (d.ellipse if rng.random() < 0.5 else d.rectangle)([x0, y0, x1, y1], fill=col)
    noise = rng.normal(0, float(rng.uniform(2, 25)), size=(h, w, 3))
    out = np.clip(np.asarray(img, dtype=np.float32) + noise, 0, 255).astype(np.uint8)
    return Image.fromarray(out, "RGB")


def make_jpeg(rng):
    w, h = int(rng.integers(480, 1600)), int(rng.integers(360, 1200))
    buf = io.BytesIO()
    _canvas(rng, w, h).save(buf, "JPEG", quality=int(rng.integers(60, 95)),
                            progressive=bool(rng.random() < 0.25),
                            optimize=bool(rng.random() < 0.5))
    return buf.getvalue()


def make_png(rng):
    w, h = int(rng.integers(200, 800)), int(rng.integers(150, 600))
    buf = io.BytesIO()
    _canvas(rng, w, h).save(buf, "PNG", compress_level=int(rng.integers(1, 9)))
    return buf.getvalue()


def make_gif(rng):
    w, h = int(rng.integers(120, 500)), int(rng.integers(100, 400))
    frames = [_canvas(rng, w, h).quantize(colors=int(rng.integers(16, 256)))
              for _ in range(int(rng.integers(1, 4)))]
    buf = io.BytesIO()
    if len(frames) > 1:
        frames[0].save(buf, "GIF", save_all=True, append_images=frames[1:], duration=200, loop=0)
    else:
        frames[0].save(buf, "GIF")
    return buf.getvalue()


def _text(rng, nwords):
    return " ".join(WORDS[int(i)] for i in rng.integers(0, len(WORDS), nwords))


def make_pdf(rng):
    from reportlab.lib.pagesizes import A4
    from reportlab.pdfgen import canvas
    buf = io.BytesIO()
    c = canvas.Canvas(buf, pagesize=A4, pageCompression=int(rng.random() < 0.7))
    for _ in range(int(rng.integers(1, 12))):
        y = 800
        c.setFont("Helvetica", 10)
        while y > 60:
            c.drawString(50, y, _text(rng, 14))
            y -= 14
        c.showPage()
    c.save()
    return buf.getvalue()


def make_zip(rng):
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as z:
        for k in range(int(rng.integers(1, 8))):
            comp = zipfile.ZIP_DEFLATED if rng.random() < 0.7 else zipfile.ZIP_STORED
            if rng.random() < 0.5:
                data = _text(rng, int(rng.integers(200, 20000))).encode()
                name = f"doc{k}.txt"
            else:
                data = rng.bytes(int(rng.integers(1000, 300000)))
                name = f"blob{k}.bin"
            z.writestr(name, data, compress_type=comp)
    return buf.getvalue()


MAKERS = {"jpeg": make_jpeg, "png": make_png, "gif": make_gif, "pdf": make_pdf, "zip": make_zip}
TYPE_WEIGHTS = {"jpeg": 0.35, "png": 0.20, "gif": 0.10, "pdf": 0.15, "zip": 0.20}


def build_pool(pool_dir, per_type, seed=12345):
    """Generate (or load cached) pool of synthetic files per type."""
    os.makedirs(pool_dir, exist_ok=True)
    pool = {}
    for t, maker in MAKERS.items():
        files = []
        for i in range(per_type):
            p = os.path.join(pool_dir, f"{t}_{i:03d}.bin")
            if not os.path.exists(p):
                rng = np.random.default_rng([seed, list(MAKERS).index(t), i])
                with open(p, "wb") as f:
                    f.write(maker(rng))
            with open(p, "rb") as f:
                files.append(f.read())
        pool[t] = files
    return pool

# ---------------------------------------------------------------- image layout

def filler(rng, nbytes):
    kind = rng.random()
    if kind < 0.55:
        return rng.bytes(nbytes), "random"
    if kind < 0.80:
        return bytes(nbytes), "zero"
    t = (_text(rng, 64) + "\n").encode()
    return (t * (nbytes // len(t) + 1))[:nbytes], "text"


def generate(args):
    here = os.path.dirname(os.path.abspath(__file__))
    pool = build_pool(args.pool_dir or os.path.join(here, ".pool"), args.pool_per_type)
    rng = np.random.default_rng(args.seed)
    total_blocks = args.size_mb * 1024 * 1024 // BLOCK
    types = list(TYPE_WEIGHTS)
    weights = np.array([TYPE_WEIGHTS[t] for t in types])
    weights /= weights.sum()

    truth, cur = [], 0
    stats = {"file_bytes": 0, "filler_bytes": 0, "fragmented": 0}
    with open(args.out, "wb") as out:
        def put(b):
            out.write(b)

        while cur < total_blocks:
            if rng.random() < args.file_prob:
                t = types[int(rng.choice(len(types), p=weights))]
                data = pool[t][int(rng.integers(0, len(pool[t])))]
                nb = (len(data) + BLOCK - 1) // BLOCK
                frag = t in ("jpeg", "png") and nb >= 3 and rng.random() < args.frag_rate
                gap = int(rng.integers(1, args.max_gap + 1)) if frag else 0
                if cur + nb + gap > total_blocks:
                    break
                off = cur * BLOCK
                slack_len = nb * BLOCK - len(data)
                slack = rng.bytes(slack_len) if rng.random() < 0.5 else bytes(slack_len)
                if frag:
                    k = int(rng.integers(1, nb - 1))          # fragment 1 = k whole blocks
                    l1 = k * BLOCK
                    put(data[:l1])
                    put(rng.bytes(gap * BLOCK))               # unrelated data in the gap
                    put(data[l1:])
                    put(slack)
                    f2 = off + l1 + gap * BLOCK
                    frags = [[off, l1], [f2, len(data) - l1]]
                    stats["fragmented"] += 1
                    stats["filler_bytes"] += gap * BLOCK
                else:
                    put(data)
                    put(slack)
                    frags = [[off, len(data)]]
                truth.append({"type": t, "offset": off, "length": len(data),
                              "sha256": hashlib.sha256(data).hexdigest(), "fragments": frags})
                stats["file_bytes"] += len(data)
                cur += nb + gap
            else:
                n = int(rng.integers(1, args.max_filler + 1))
                n = min(n, total_blocks - cur)
                b, _ = filler(rng, n * BLOCK)
                put(b)
                stats["filler_bytes"] += n * BLOCK
                cur += n
        if cur < total_blocks:                               # pad to exact size
            b, _ = filler(rng, (total_blocks - cur) * BLOCK)
            put(b)
            stats["filler_bytes"] += len(b)

    per_type = {t: sum(1 for x in truth if x["type"] == t) for t in types}
    meta = {"image": os.path.basename(args.out), "size": total_blocks * BLOCK, "block": BLOCK,
            "seed": args.seed, "frag_rate": args.frag_rate, "files": len(truth),
            "per_type": per_type, **stats}
    with open(args.truth, "w") as f:
        json.dump({"meta": meta, "files": truth}, f, indent=1)
    print(json.dumps(meta))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--size-mb", type=int, required=True)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--frag-rate", type=float, default=0.2,
                    help="fraction of JPEG/PNG files split into two fragments")
    ap.add_argument("--file-prob", type=float, default=0.6,
                    help="probability that the next region is a file (else filler)")
    ap.add_argument("--max-gap", type=int, default=48, help="max gap between fragments, blocks")
    ap.add_argument("--max-filler", type=int, default=128, help="max filler run, blocks")
    ap.add_argument("--pool-per-type", type=int, default=40)
    ap.add_argument("--pool-dir", default=None)
    ap.add_argument("--out", required=True)
    ap.add_argument("--truth", required=True)
    generate(ap.parse_args())


if __name__ == "__main__":
    main()
