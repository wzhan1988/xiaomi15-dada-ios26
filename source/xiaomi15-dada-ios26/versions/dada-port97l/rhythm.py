#!/usr/bin/env python3
"""Frame rhythm from the tl: timeline (fb_vsync_trace=1).

For every frame put on the panel (`tl: v ID ready SHOWN done`) the gap to the
previous one is split into what the kernel can name:

  idle   previous done -> this swap's arrival (tl: w ... start): nothing to show
         yet, so the window server / GPU had not handed a frame over
  wait   start -> fence: waited for the GPU, or for a newer submission of a
         surface whose picture was the one already shown
  beat   fence -> shown: paced to the refresh
  driver shown -> done: programming the display controller
"""
import re
import sys

W = re.compile(r'tl: w (\d+) start (\d+) stale (\d+) fence (\d+)')
V = re.compile(r'tl: v (\d+) ready (\d+) shown (\d+) done (\d+)')
S = re.compile(r'tl: s (\d+) at (\d+)')


def load(path):
    text = open(path, 'rb').read().decode('utf-8', 'replace')
    w, v, s = {}, {}, []
    for line in text.splitlines():
        m = S.search(line)
        if m:
            s.append((int(m.group(2)), int(m.group(1))))
            continue
        m = W.search(line)
        if m:
            w.setdefault(int(m.group(1)), (int(m.group(2)), int(m.group(3)), int(m.group(4))))
            continue
        m = V.search(line)
        if m:
            v.setdefault(int(m.group(1)), (int(m.group(2)), int(m.group(3)), int(m.group(4))))
    return w, v, s


def main(path, threshold_ms=16.0):
    w, v, arrivals = load(path)
    order = sorted(v.items(), key=lambda kv: kv[1][1])
    print('%d frames on the panel, %d swap arrivals, %d traced swaps' % (len(order), len(arrivals), len(w)))
    gaps, named = [], 0
    prev_done = None
    for sid, (ready, shown, done) in order:
        if prev_done is not None:
            gap = (shown - prev_done) / 1000.0
            gaps.append(gap)
            if gap >= threshold_ms:
                a = w.get(sid)
                if a is None:
                    print('  gap %6.1f ms  swap %-6d (no trace line)' % (gap, sid))
                else:
                    start, stale, fence = a
                    named += 1
                    print('  gap %6.1f ms  swap %-6d idle %6.1f  wait %6.1f (stale %5.1f)  beat %5.1f  driver %5.1f'
                          % (gap, sid, (start - prev_done) / 1000.0, (fence - start) / 1000.0,
                             (fence - stale) / 1000.0, (shown - fence) / 1000.0, (done - shown) / 1000.0))
        prev_done = done
    if not gaps:
        print('no frames')
        return
    gaps.sort()
    n = len(gaps)
    p = lambda q: gaps[min(n - 1, int(q * n))]
    print('\ninterval ms: median %.1f  p90 %.1f  p99 %.1f  max %.1f' % (p(0.5), p(0.9), p(0.99), gaps[-1]))
    big = [g for g in gaps if g >= threshold_ms]
    print('gaps >= %.0f ms: %d of %d (%.1f%%), %d of them traced' %
          (threshold_ms, len(big), n, 100.0 * len(big) / n, named))


if __name__ == '__main__':
    main(sys.argv[1], float(sys.argv[2]) if len(sys.argv) > 2 else 16.0)
