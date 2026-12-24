#!/usr/bin/env python3
"""Panel-level look at a 1:1 recording (rec_step=1): the frames as the display read them.

Per frame: when it was shown (tag), how much of the picture changed since the one
before, whether the change sits in a band of rows rather than all over the screen
(a frame built from two pictures), and whether two frames are the same picture
(the panel had to show it twice).
"""
import struct
import sys

import numpy as np


def read_header(f):
    magic, w, h, frames, oldest, began = struct.unpack('<8sIIIIQ', f.read(32))
    assert magic == b'RWREC003', magic
    return w, h, frames, oldest, began


def main(path):
    f = open(path, 'rb')
    w, h, frames, oldest, began = read_header(f)
    size = w * h * 3
    print('%s: %dx%d, %d frames, oldest %d, began %d' % (path, w, h, frames, oldest, began))
    order = [(oldest + i) % frames for i in range(frames)]
    paths = []
    for n, idx in enumerate(order):
        f.seek(32 + idx * (8 + size))
        tag, = struct.unpack('<Q', f.read(8))
        ns = tag & ((1 << 40) - 1)
        sid = (tag >> 40) & 0xffff
        drawn = (tag >> 56) & 0xff
        paths.append((ns, sid, drawn, idx))
        print('frame %2d (slot %2d) at %8.1f ms  surface %-5d submission %3d' % (n, idx, ns / 1e6, sid, drawn))

    def rows(idx, step):
        f.seek(32 + idx * (8 + size))
        f.read(8)
        data = np.frombuffer(f.read(size), dtype=np.uint8).reshape(h, w, 3)
        return data[::step, ::max(1, w // 300), :].astype(np.int16)

    prev = None
    prev_ns = None
    stat = []
    for n, (ns, sid, drawn, idx) in enumerate(paths):
        img = rows(idx, 4)
        if prev is not None:
            d = np.abs(img - prev).mean(axis=2)          # rows x columns
            per_row = d.mean(axis=1)
            total = per_row.mean()
            # where the change sits: the share in the busiest third of the rows
            k = max(1, len(per_row) // 3)
            busiest = np.sort(per_row)[-k:].mean()
            same = total < 0.35
            stat.append((n, ns, total, busiest, same))
            flag = ''
            if same:
                flag = '  <-- the same picture as the one before'
            elif busiest > 6 * total and total > 0.6:
                flag = '  <-- changed in a band of rows only'
            print('frame %2d  dt %6.1f ms  change %5.2f  busiest third %5.2f%s'
                  % (n, (ns - prev_ns) / 1e6, total, busiest, flag))
        prev = img
        prev_ns = ns
    if stat:
        changes = np.array([s[2] for s in stat])
        print('\nchange: median %.2f  min %.2f  max %.2f; same-picture frames %d of %d'
              % (np.median(changes), changes.min(), changes.max(),
                 sum(1 for s in stat if s[4]), len(stat)))


if __name__ == '__main__':
    main(sys.argv[1])
