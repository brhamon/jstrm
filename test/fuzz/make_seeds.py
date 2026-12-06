#!/usr/bin/env python3
"""Write the libFuzzer seed corpus for fuzz_jstrm (see fuzz_jstrm.c for the
3-byte header). Usage: make_seeds.py OUTDIR [JSON files...]

Each built-in sample and each file is written with header combinations that
exercise strict mode, multi-value/JSON Lines, JSONC, and JSON5. Rerunning is
harmless: seeds are named by content hash."""
import hashlib
import os
import sys

MULTI, JSONL, RECOVER, COMMENTS, TRAILING, NANINF, JSON5, STRICTU = (1 << i for i in range(8))
JSONC = COMMENTS | TRAILING
ALL5 = JSONC | NANINF | JSON5

SAMPLES = [
    (0, b'{"a":[1,-2.5e3,true,false,null,"s\\u00e9\\ud83d\\ude00"],"b":{}}'),
    (0, b'[18446744073709551615,-9223372036854775808,1e999,0.000001]'),
    (MULTI, b'[1][2] {"x":3} "s" 4 5\n'),
    (RECOVER, b'{"ok":1}\n[2,x]\n"line"\n[3\n'),
    (JSONC, b'// c\n{"a":[1,2,],/* b\n*/"c":3,}'),
    (ALL5, b"{unquoted:'s\\'q\\x41\\\n',hex:0xdecaf,lead:.5,trail:5.,pos:+1,n:NaN,i:-Infinity,}"),
    (STRICTU, b'["\xff","\\ud800"]'),
]
CONFIGS = [0x00, 0x03, 0x10, 0x20, 0x40]  # chunk sizes, small limit, cancel, alloc failure


def write(outdir, data):
    name = hashlib.sha1(data).hexdigest()
    with open(os.path.join(outdir, name), 'wb') as f:
        f.write(data)


def main():
    outdir = sys.argv[1]
    os.makedirs(outdir, exist_ok=True)
    for flags, text in SAMPLES:
        for i, config in enumerate(CONFIGS):
            write(outdir, bytes([flags, config, (i * 7) & 0xff]) + text)
    for path in sys.argv[2:]:
        with open(path, 'rb') as f:
            text = f.read()
        if len(text) > 4096:
            continue
        for flags in (0, MULTI, ALL5):
            write(outdir, bytes([flags, 0x02, 0]) + text)


if __name__ == '__main__':
    main()
