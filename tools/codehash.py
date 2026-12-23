# SPDX-License-Identifier: GPL-2.0-or-later
"""The Trilogy's code fingerprint, as the app computes it (AotCore.cpp CheckDiscCode): SHA-1 over the four DOLs
and every file in <game>/RSO/Production, in a fixed order. Prints only the hash (no game data).

Usage: python -I tools/codehash.py extract/files
"""
import hashlib
import os
import sys

DOLS = ["rs5fe_p.dol", "rs5mp1_p.dol", "rs5mp2_p.dol", "rs5mp3_p.dol"]
DIRS = ["fe", "MP1", "MP2", "MP3"]


def add(sha, name, data):
    sha.update(f"{name} {len(data)} ".encode())
    sha.update(data)


def main(root):
    sha = hashlib.sha1()
    for d in DOLS:
        with open(os.path.join(root, d), "rb") as f:
            add(sha, d, f.read())
    for g in DIRS:
        sub = f"{g}/RSO/Production"
        for n in sorted(os.listdir(os.path.join(root, sub))):  # byte order (names are ASCII)
            if not os.path.isfile(os.path.join(root, sub, n)):
                continue  # (as the app: files only)
            with open(os.path.join(root, sub, n), "rb") as f:
                add(sha, f"{sub}/{n}", f.read())
    print(sha.hexdigest())


if __name__ == "__main__":
    main(sys.argv[1])
