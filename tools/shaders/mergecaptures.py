"""Renderer step 5.3: the app's template file (format 4) from a base file and captures.

Usage: python -I tools/shaders/mergecaptures.py BASE OUT CAPTURE...
  BASE     a trimmed template file (trimtemplates.py): its T, V and K lines are taken, its E lines are not
  CAPTURE  PHR_LISTGEN_CAPTURE files (PC or Thor, format 4). Engine pipelines (E lines) are the drawn ones (P) that no
           capture made from a material as is (M). A Thor capture has no M lines: all it drew is kept.
The last line, "Z N", is the number of lines between it and the header: the app refuses a cut file.
Game-derived data: outputs under extract/ and dolphin/Data/Sys/PrimeRecomp/ only (git-ignored).
"""
import sys

HEADER = "H phrlistgen 4 bp 1024 xf 16736 decl 244 uid 8"


def main():
    base, out, caps = sys.argv[1], sys.argv[2], sys.argv[3:]
    lines = [l for l in open(base).read().split("\n") if l[:2] in ("T ", "V ", "K ")]
    drawn, made, bad = {}, set(), 0
    for p in caps:
        with open(p) as f:
            head = f.readline().strip()
            if head != HEADER:
                sys.exit(f"{p}: header is {head!r}, not {HEADER!r}")
            for l in f:
                w = l.split()
                if not l.endswith("\n") or not w:
                    continue  # cut off when the game was closed
                if w[0] == "P" and len(w) == 8:
                    drawn.setdefault(w[1], " ".join(w[3:]))
                elif w[0] == "M":
                    made.add(w[1])
                elif w[0] == "X":
                    bad += 1
    engine = sorted({s for k, s in drawn.items() if k not in made})
    body = lines + ["E " + s for s in engine]
    open(out, "w", newline="\n").write("\n".join([HEADER] + body + [f"Z {len(body)}"]) + "\n")
    print(f"drawn {len(drawn)}, material-made {len(made)}, engine {len(engine)}; not reproducible {bad}; "
          f"templates {sum(l[0] == 'T' for l in lines)}")


if __name__ == "__main__":
    main()
