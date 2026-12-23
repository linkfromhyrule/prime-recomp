r"""Write targets.txt for the Prime Recomp recorder in Dolphin (Stage 0 step 3).

Usage: python -I mktargets.py <extract/files> <extract/symbols> <out targets.txt> [options]
  --games fe,MP1,MP2,MP3   games to include (default all)
  --max-size N             only functions up to N bytes (Ghidra size; default no limit)
  --only ADDR,...          only these entry addresses (hex), for every listed game that has them
  --max-vectors N          vectors per function (default 8)
  --policy pow2|all        which calls to record (default pow2: calls 1,2,4,8,...)
Functions come from <game>_ghidra_functions.txt (DOL functions only: RSO code sits at run-time heap addresses).
Each game gets a signature: one address inside every DOL's .text where all four DOLs hold different words, so
the recorder knows which game is running (games switch by rebooting into another DOL).
Copy the output to <Dolphin User>/PrimeRecord/targets.txt (portable build: dolphin/Binary/x64/User/PrimeRecord/).
Written 2026-12-04 for Prime Recomp (C:\phr). Output lists addresses only (no game code).
"""
import argparse, os, sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import ppcscan  # noqa: E402


def signature(dols):
    lo = max(d.S["text1"]["addr"] for d in dols.values())
    hi = min(d.S["text1"]["addr"] + d.S["text1"]["size"] for d in dols.values())
    for a in range(lo, hi, 4):
        ws = [d.word(a) for d in dols.values()]
        if len(set(ws)) == len(ws) and 0 not in ws:
            return a, {g: d.word(a) for g, d in dols.items()}
    raise SystemExit("no signature address found")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("files"); ap.add_argument("symbols"); ap.add_argument("out")
    ap.add_argument("--games", default=",".join(ppcscan.GAMES))
    ap.add_argument("--max-size", type=int, default=0)
    ap.add_argument("--only", default="")
    ap.add_argument("--max-vectors", type=int, default=8)
    ap.add_argument("--policy", default="pow2", choices=["pow2", "all"])
    a = ap.parse_args()
    dols = {g: ppcscan.Dol(os.path.join(a.files, "rs5%s_p.dol" % g.lower())) for g in ppcscan.GAMES}
    sig_addr, sig = signature(dols)
    only = {int(x, 16) for x in a.only.split(",") if x}
    lines = ["# Prime Recomp recorder targets (tools/harness/mktargets.py)",
             "max_vectors %d" % a.max_vectors, "policy %s" % a.policy, ""]
    for g in a.games.split(","):
        d = dols[g]
        funcs = []
        for line in open(os.path.join(a.symbols, "%s_ghidra_functions.txt" % g), encoding="utf-8"):
            p = line.split()
            addr, size = int(p[0], 16), int(p[1])
            if not d.in_text(addr) or (a.max_size and size > a.max_size) or (only and addr not in only):
                continue
            funcs.append(addr)
        lines.append("game %s %08X %08X   # %d functions" % (g, sig_addr, sig[g], len(funcs)))
        for i in range(0, len(funcs), 8):
            lines.append(" ".join("%08X" % f for f in funcs[i:i + 8]))
        lines.append("")
        print("%s: %d functions, signature %08X = %08X" % (g, len(funcs), sig_addr, sig[g]))
    with open(a.out, "w", encoding="utf-8", newline="\n") as fo:
        fo.write("\n".join(lines))


if __name__ == "__main__":
    main()
