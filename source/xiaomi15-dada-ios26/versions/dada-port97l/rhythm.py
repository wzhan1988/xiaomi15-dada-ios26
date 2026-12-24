#!/usr/bin/env python3
"""Frame rhythm from the tl: timeline of a run booted with fb_vsync_trace=1.

The kernel prints, for every swap of a frame within 850 ms of a touch:

  tl: begin ID at US          the swap reached the framebuffer's user client
  tl: w ID start US stale US fence US
                            start: the presenter took it; fence: its surfaces'
                            GPU work done (stale: after waiting for a newer
                            submission of a surface whose picture was shown)
  tl: v ID ready US shown US done US     (only with touch_lat=1)

So the time from one frame to the next is split into what the kernel can name:
the presenter's own wait (start -> fence), and the time nothing was handed over
at all (the previous frame's start -> this one). A gap whose swap ID is the next
one means CoreAnimation produced nothing in between; a gap over many IDs means
other clients were swapping while this surface was not.

  python3 rhythm.py t22-live.log [threshold_ms]
"""
import re
import sys

W = re.compile(r'tl: w (\d+) start (\d+) stale (\d+) fence (\d+)')
V = re.compile(r'tl: v (\d+) ready (\d+) shown (\d+) done (\d+)')


def load(path):
    text = open(path, 'rb').read().decode('utf-8', 'replace')
    w, v = [], {}
    for line in text.splitlines():
        m = W.search(line)
        if m:
            w.append(tuple(int(x) for x in m.groups()))
            continue
        m = V.search(line)
        if m:
            v.setdefault(int(m.group(1)), tuple(int(x) for x in m.groups()[1:]))
    w.sort(key=lambda r: r[1])
    return w, v


def main(path, threshold_ms=20.0):
    w, v = load(path)
    if not w:
        print('no tl: w lines: boot with fb_vsync_trace=1 and touch the screen')
        return
    t0 = w[0][1]
    print('%s: %d swaps over %.1f s' % (path, len(w), (w[-1][1] - t0) / 1e6))
    gaps = []
    for a, b in zip(w, w[1:]):
        gap = (b[1] - a[1]) / 1000.0
        gaps.append((gap, a, b))
    vals = sorted(g[0] for g in gaps)
    n = len(vals)
    p = lambda q: vals[min(n - 1, int(q * n))]
    print('interval ms: median %.2f  p90 %.2f  p99 %.2f  max %.1f' % (p(0.5), p(0.9), p(0.99), vals[-1]))
    print('gaps >= %.0f ms: %d of %d' % (threshold_ms, sum(1 for x in vals if x >= threshold_ms), n))
    print('\n   at_s   gap_ms  swap_ids  waited_stale_us  waited_gpu_us   shown->done_us')
    for gap, a, b in sorted(gaps, key=lambda g: -g[0]):
        if gap < threshold_ms or gap > 2000:
            continue
        done = ''
        if b[0] in v:
            ready, shown, d = v[b[0]]
            done = '%8.1f' % ((d - shown) / 1000.0)
        print('%7.2f %8.1f %9d %15.1f %15.1f %s' % ((b[1] - t0) / 1e6, gap, b[0] - a[0],
              (b[2] - b[1]) / 1000.0, (b[3] - b[2]) / 1000.0, done))
    multi = [g for g in gaps if g[0] >= threshold_ms and g[0] < 2000 and g[2][0] - g[1][0] > 1]
    print('\nOf the gaps, %d jumped over more than one swap ID (other clients were swapping);' % len(multi))
    print('the rest are one ID after a silence: CoreAnimation handed nothing over, and the')
    print("presenter's own waits above show whether it was waiting on the GPU meanwhile.")


if __name__ == '__main__':
    main(sys.argv[1], float(sys.argv[2]) if len(sys.argv) > 2 else 20.0)
