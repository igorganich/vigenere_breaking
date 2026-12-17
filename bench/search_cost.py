#!/usr/bin/env python3
"""Cost of the search per text length and key length, whole and split by key prefix.

Runs bin/search_cost (make bin/search_cost) on real phrases of 10-25 letters with random keys of length 5-12, at
split depths 0 (whole), 1 (26 parts) and 2 (676 parts), and appends one JSON line per run to
bench/search_cost.jsonl.  Runs already in that file are skipped, so the script resumes.
A run over --timeout seconds is recorded as a timeout.

    python3 bench/search_cost.py [--jobs 8] [--threads 4] [--timeout 1800] [--depths 0,1,2]
"""
import argparse, json, os, random, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "bench", "search_cost.jsonl")
PHRASES = ["lessismore", "callmetonight", "goodlucktomorrow", "betterlatethannever",
           "mybrotherlivesinlondon", "iamtoldtogoandseeitbyfour"]


def encrypt(plain, key):
    return "".join(chr((ord(p) + ord(key[i % len(key)]) - 2 * 97) % 26 + 97) for i, p in enumerate(plain))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--jobs", type=int, default=8)
    ap.add_argument("--threads", type=int, default=4)
    ap.add_argument("--timeout", type=int, default=1800)
    ap.add_argument("--depths", default="0,1,2")
    ap.add_argument("--min-kl", type=int, default=5)
    ap.add_argument("--max-kl", type=int, default=12)
    ap.add_argument("--out", default=OUT, help="results file (default bench/search_cost.jsonl)")
    args = ap.parse_args()
    out = args.out

    done = set()
    if os.path.exists(out):
        for line in open(out):
            r = json.loads(line)
            done.add((r["cipher"], r["kl"], r["depth"]))

    rng = random.Random(1)
    runs = []
    for plain in PHRASES:
        for kl in range(args.min_kl, min(args.max_kl, len(plain) - 1) + 1):
            key = "".join(rng.choice("abcdefghijklmnopqrstuvwxyz") for _ in range(kl))
            cipher = encrypt(plain, key)
            for d in map(int, args.depths.split(",")):
                if (cipher, kl, d) not in done:
                    runs.append((plain, key, cipher, kl, d))
    # cheap runs first, so results arrive early
    runs.sort(key=lambda r: (r[3] + len(r[0]) / 2, r[4]))
    print(f"{len(runs)} runs", file=sys.stderr)

    def run(r):
        plain, key, cipher, kl, d = r
        cmd = [os.path.join(ROOT, "bin", "search_cost"), "en", cipher, str(kl), str(d), str(args.threads)]
        try:
            p = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, timeout=args.timeout)
            if p.returncode != 0:
                res = {"cipher": cipher, "kl": kl, "depth": d, "n": len(plain), "error": p.stderr.strip()[-300:]}
            else:
                res = json.loads(p.stdout)
        except subprocess.TimeoutExpired:
            res = {"cipher": cipher, "kl": kl, "depth": d, "n": len(plain), "timeout": args.timeout}
        res.update(plain=plain, key=key)
        with open(out, "a") as f:
            f.write(json.dumps(res) + "\n")
        print(f"n={len(plain)} kl={kl} depth={d}: " +
              (f"{res['keys']} keys, {res['cpu_s']:.1f} cpu-s, columns {res['layer_mb_max']:.0f} MB, "
               f"peak {res['hwm_mb']:.0f} MB" if "keys" in res else ("timeout" if "timeout" in res else "error")),
              file=sys.stderr, flush=True)

    with ThreadPoolExecutor(args.jobs) as ex:
        list(ex.map(run, runs))


if __name__ == "__main__":
    main()
