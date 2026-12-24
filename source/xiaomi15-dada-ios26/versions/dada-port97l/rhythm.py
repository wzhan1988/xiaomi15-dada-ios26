#!/usr/bin/env python3
"""Frame rhythm from the tl: timeline of a run booted with fb_vsync_trace=1.

The kernel prints, for every swap of a frame within 850 ms of a touch:

  tl: begin ID at US          the swap reached the framebuffer's user client
  tl: w ID start US stale US fence US gpu US surf S0 S1 S2 S3
                            start: the presenter took it; fence: its surfaces'
                            GPU work done (stale: after waiting for a newer
                            submission of a surface whose picture was shown);
                            gpu: latest GPU submission timestamp of its surfaces
                            (MiniIOSurface.drawnAt); surf: their surface IDs
  tl: v ID ready US shown US done US     (only with touch_lat=1)

and for every GPU submission handed to the 3D core in that window:

  tl: g FENCE at US pid P comm NAME bos N cmds N words W surf S0 S1 S2 S3
  tl: q FENCE took US         GPU execution time, when the core's end stamp is read

A gap between swap a's start and swap b's is accounted to the millisecond as

  gap = (presenter waiting on a's frame) + (after a's fence done, until b's draw
         reaches the GPU: render server / CoreAnimation / Turnip user space)
      + (b's draw submission until b's swap reaches the presenter)

and b's GPU execution (tl: q of b's draw) runs after b's swap arrived.
A gap whose swap ID is the next one means CoreAnimation handed nothing over in
between; one over many IDs means other clients were swapping meanwhile.

  python3 rhythm.py t22-live.log [threshold_ms]
"""
import re
import sys
from collections import Counter

W = re.compile(r'tl: w (\d+) start (\d+) stale (\d+) fence (\d+)'
               r'(?: gpu (\d+) surf (\d+) (\d+) (\d+) (\d+))?')
V = re.compile(r'tl: v (\d+) ready (\d+) shown (\d+) done (\d+)')
G = re.compile(r'tl: g (\d+) at (\d+) pid (\d+) comm (\S+) bos (\d+) cmds (\d+) words (\d+) '
               r'surf (\d+) (\d+) (\d+) (\d+)')
Q = re.compile(r'tl: q (\d+) took (\d+)')


def load(path):
    text = open(path, 'rb').read().decode('utf-8', 'replace')
    w, v, g, q = [], {}, [], {}
    for line in text.splitlines():
        m = W.search(line)
        if m:
            sid, start, stale, fence = (int(x) for x in m.groups()[:4])
            if m.group(5) is not None:
                gpu = int(m.group(5))
                surfs = tuple(int(x) for x in m.groups()[5:9])
            else:
                gpu, surfs = 0, ()
            w.append((sid, start, stale, fence, gpu, surfs))
            continue
        m = V.search(line)
        if m:
            v.setdefault(int(m.group(1)), tuple(int(x) for x in m.groups()[1:]))
            continue
        m = G.search(line)
        if m:
            g.append((int(m.group(1)), int(m.group(2)), int(m.group(3)), m.group(4),
                      int(m.group(5)), int(m.group(6)), int(m.group(7)),
                      tuple(int(m.group(i)) for i in (8, 9, 10, 11))))
            continue
        m = Q.search(line)
        if m:
            q.setdefault(int(m.group(1)), int(m.group(2)))
    w.sort(key=lambda r: r[1])
    g.sort(key=lambda r: r[1])
    return w, v, g, q


def short(name, width=12):
    return name if len(name) <= width else name[:width - 1] + '…'


def gap_info(a, b, g, q):
    """What filled the gap from swap a's start to swap b's, in GPU terms."""
    t0, t1 = a[1], b[1]
    gap_us = t1 - t0
    subs = [x for x in g if t0 < x[1] <= t1]
    surfs = {s for s in (b[5] if len(b) > 5 else ()) if s}
    named = [x for x in subs if surfs and surfs & set(x[7])]
    gpu_at = b[4] if len(b) > 4 else 0
    if gpu_at == 0:
        kind = 'N'                      # no GPU submission has ever named this surface
    elif gpu_at <= t0:
        kind = 'S'                      # drawn before the gap: no new picture for this swap
    elif gpu_at <= t1:
        kind = 'D'                      # draw reached the GPU inside the gap
    else:
        kind = 'L'                      # draw arrived after the swap reached the presenter
    draw = None
    if gpu_at:
        cand = [x for x in g if x[1] == gpu_at and (not surfs or surfs & set(x[7]))]
        if not cand:
            cand = [x for x in g if x[1] == gpu_at]
        if cand:
            draw = cand[-1]
    took = q.get(draw[0]) if draw else None
    prev_wait = (a[3] - a[1]) / 1000.0
    prev_gpu = (a[3] - a[2]) / 1000.0
    ca = (gpu_at - a[3]) / 1000.0 if gpu_at else None      # a's fence done -> b's draw reaches GPU
    sub = (t1 - gpu_at) / 1000.0 if gpu_at else None        # b's draw reaches GPU -> b's swap arrives
    return dict(t0=t0, t1=t1, gap_ms=gap_us / 1000.0, subs=subs, named=named,
                kind=kind, gpu_at=gpu_at, draw=draw, took=took, ready_at=b[3],
                prev_wait=prev_wait, prev_gpu=prev_gpu, ca=ca, sub=sub,
                after_swap=(b[3] - b[1]) / 1000.0)


def median(vals):
    if not vals:
        return float('nan')
    s = sorted(vals)
    m = len(s) // 2
    return s[m] if len(s) % 2 else (s[m - 1] + s[m]) / 2


def pct(vals, q):
    if not vals:
        return float('nan')
    s = sorted(vals)
    return s[min(len(s) - 1, int(q * len(s)))]


def stats(name, vals, unit='ms'):
    if not vals:
        return '      %-22s -' % name
    return '      %-22s median %.2f %s  p90 %.2f  max %.2f  min %.2f' % (
        name, median(vals), unit, pct(vals, 0.9), max(vals), min(vals))


def main(path, threshold_ms=20.0):
    w, v, g, q = load(path)
    if not w:
        print('no tl: w lines: boot with fb_vsync_trace=1 and touch the screen')
        return
    t0 = w[0][1]
    print('%s: %d swaps over %.1f s' % (path, len(w), (w[-1][1] - t0) / 1e6))
    gaps = [(gap_info(a, b, g, q), a, b) for a, b in zip(w, w[1:])]
    vals = sorted(info['gap_ms'] for info, _, _ in gaps)
    n = len(vals)
    print('interval ms: median %.2f  p90 %.2f  p99 %.2f  max %.1f' % (
        median(vals), pct(vals, 0.9), pct(vals, 0.99), vals[-1]))
    print('gaps >= %.0f ms: %d of %d' % (threshold_ms, sum(1 for x in vals if x >= threshold_ms), n))

    has_gpu = bool(g) or any(r[4] for r in w)
    if has_gpu:
        comms = Counter(x[3] for x in g)
        print('GPU submissions traced: %d (took known for %d fences): %s' % (
            len(g), len(q), ', '.join('%s %d' % (k, c) for k, c in comms.most_common())))

    hdr = '\n   at_s   gap_ms   idjump  prev_wait  prev_gpu'
    if has_gpu:
        hdr += '   ca_ms   sub_ms  took_ms  kind  subs(named)  comms_in_gap'
    if v:
        hdr += '   shown->done_us'
    print(hdr)
    for info, a, b in sorted(gaps, key=lambda x: -x[0]['gap_ms']):
        gap = info['gap_ms']
        if gap < threshold_ms or gap > 2000:
            continue
        line = '%7.2f %8.1f %8d %10.2f %9.2f' % (
            (b[1] - t0) / 1e6, gap, b[0] - a[0], info['prev_wait'], info['prev_gpu'])
        if has_gpu:
            ca = '        ' if info['ca'] is None else '%8.2f' % info['ca']
            sub = '        ' if info['sub'] is None else '%8.2f' % info['sub']
            took = '        ' if info['took'] is None else '%8.2f' % (info['took'] / 1000.0)
            cnt = Counter(short(x[3]) for x in info['subs'])
            comms_s = ','.join('%s×%d' % kv for kv in cnt.most_common())
            line += ' %s %s %s     %s %4d(%d)      %s' % (
                ca, sub, took, info['kind'], len(info['subs']), len(info['named']), comms_s)
        if b[0] in v:
            _, shown, d = v[b[0]]
            line += ' %12.1f' % ((d - shown) / 1000.0)
        print(line)

    multi = [x for x in gaps if x[0]['gap_ms'] >= threshold_ms and x[0]['gap_ms'] < 2000
             and x[2][0] - x[1][0] > 1]
    print('\nOf the gaps >= %.0f ms, %d jumped over more than one swap ID (other clients were swapping);'
          % (threshold_ms, len(multi)))
    print('the rest are one ID after a silence: CoreAnimation handed nothing over, and the')
    print("presenter's own waits above show whether it was waiting on the GPU meanwhile.")

    if has_gpu:
        for label, lo, hi in (('Gaps %.0f-400 ms' % threshold_ms, threshold_ms, 400.0),
                              ('Baseline gaps 3-20 ms', 3.0, 20.0)):
            sel = [info for info, _, _ in gaps if lo <= info['gap_ms'] <= hi]
            if not sel:
                continue
            print('\n%s: %d' % (label, len(sel)))
            print(stats('gap', [x['gap_ms'] for x in sel]))
            print(stats('prev presenter wait', [x['prev_wait'] for x in sel]))
            print(stats('prev GPU wait', [x['prev_gpu'] for x in sel]))
            print(stats('fence done->next draw', [x['ca'] for x in sel if x['ca'] is not None]))
            print(stats('draw->next swap start', [x['sub'] for x in sel if x['sub'] is not None]))
            print(stats('next draw GPU execution', [x['took'] / 1000.0 for x in sel if x['took'] is not None]))
            print(stats('next swap GPU wait', [x['after_swap'] for x in sel]))
            kinds = Counter(x['kind'] for x in sel)
            print('      kinds: %s  (S drawn before gap, D in gap, L after swap arrived, N no draw)'
                  % ', '.join('%s×%d' % (k, kinds[k]) for k in 'SDLN' if kinds[k]))
            by_comm = Counter(short(x['draw'][3]) if x['draw'] else '?' for x in sel)
            print('      draw submitted by: %s' % ', '.join(
                '%s×%d' % kv for kv in by_comm.most_common()))


if __name__ == '__main__':
    main(sys.argv[1], float(sys.argv[2]) if len(sys.argv) > 2 else 20.0)
