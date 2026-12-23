r"""Compare function lists: tools/ppcscan.py (<game>_functions.txt) vs Ghidra (ExportFunctions.java output).

Usage: python -I cmpfuncs.py <ppcscan_functions.txt> <ghidra_functions.txt> [text_lo text_hi]
Prints counts, agreement, and samples of starts only one side has, with sizes.
Written 2026-12-03 for Prime Recomp (C:\phr).
"""
import sys


def load(path, size_col=1):
    d = {}
    for line in open(path, encoding="utf-8"):
        p = line.split()
        if len(p) > size_col:
            try:
                d[int(p[0], 16)] = (int(p[size_col]), " ".join(p[2:]))
            except ValueError:
                pass
    return d


def main():
    a = load(sys.argv[1])
    b = load(sys.argv[2])
    if len(sys.argv) > 4:
        lo, hi = int(sys.argv[3], 16), int(sys.argv[4], 16)
        a = {k: v for k, v in a.items() if lo <= k < hi}
        b = {k: v for k, v in b.items() if lo <= k < hi}
    both = set(a) & set(b)
    only_a = sorted(set(a) - set(b))
    only_b = sorted(set(b) - set(a))
    print("ppcscan %d  ghidra %d  both %d  only-ppcscan %d  only-ghidra %d" % (len(a), len(b), len(both), len(only_a), len(only_b)))
    same = sum(1 for k in both if a[k][0] == b[k][0])
    print("same size where both: %d / %d" % (same, len(both)))
    print("only ppcscan (first 15):", " ".join("%08X(%s)" % (k, a[k][1].split()[0]) for k in only_a[:15]))
    print("only ghidra  (first 15):", " ".join("%08X:%d" % (k, b[k][0]) for k in only_b[:15]))


if __name__ == "__main__":
    main()
