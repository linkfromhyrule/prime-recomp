"""Step 5.3: shrink a template file for the app: XF to its registers (from word 0x1000), BP to the registers a pipeline UID
reads (the rest zeroed), duplicate templates dropped. Check with PHR_LISTGEN_DUMP that the list is unchanged.
Usage: trimtemplates.py IN OUT"""
import sys
KEEP = {0x00, 0x27, 0x40, 0x41, 0x42, 0x43} | set(range(0x10, 0x20)) | set(range(0x28, 0x30)) | \
       set(range(0xC0, 0xE0)) | {0xE8} | set(range(0xEE, 0xFE))
XF_REGS = 4 * 0x1000
out, seen = [], set()
for l in open(sys.argv[1]):
    f = l.rstrip('\n').split(' ')
    if f[0] == 'T':
        bp = bytearray.fromhex(f[10])
        for w in range(len(bp) // 4):
            if w not in KEEP:
                bp[4 * w:4 * w + 4] = b'\0\0\0\0'
        f[10] = bp.hex()
        xf = bytes.fromhex(f[11])
        f[11] = (xf[XF_REGS:] if len(xf) > XF_REGS else xf).hex()
    line = ' '.join(f)
    if f[0] == 'T' and line in seen:
        continue
    seen.add(line); out.append(line)
open(sys.argv[2], 'w', newline='\n').write('\n'.join(out) + '\n')
print('templates', sum(1 for l in out if l.startswith('T ')), 'lines', len(out))
