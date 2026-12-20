# flashstat.py - PC side: flicker numbers of a PanelAppsAuto run (Claude, 2026-12-12).
# Usage: python flashstat.py <run folder> [...]
# Counts the SwitchIdd flash catcher lines inside the auto input window
# (swidd-autoinput.txt start .. end) and the panel frames shown in it.
import re, sys, os, glob

def t2s(t):
    h, m, s = t.split(':')
    return int(h) * 3600 + int(m) * 60 + float(s)

def one(d):
    ai = os.path.join(d, 'swidd-autoinput.txt')
    pl = os.path.join(d, 'swidd-swidd-P.log')
    if not os.path.exists(ai) or not os.path.exists(pl):
        return '%s: no auto input or panel log' % d
    a = open(ai, errors='replace').read().splitlines()
    st = [l.split()[0] for l in a if 'auto input start' in l]
    en = [l for l in a if 'auto input end' in l]
    if not st:
        return '%s: auto input never started' % d
    t0 = t2s(st[0])
    t1 = t2s(en[-1].split()[0]) if en else 1e9
    cyc = re.search(r'after (\d+) cycles', en[-1]).group(1) if en else '?'
    fl = big = old = later = never = 0
    frames = []
    for l in open(pl, errors='replace'):
        m = re.match(r'(\d\d:\d\d:\d\d\.\d+)\s', l)
        if not m:
            continue
        t = t2s(m.group(1))
        if t < t0 or t > t1:
            continue
        m2 = re.search(r'flash #\d+ at panel frame \d+: (\d+) tiles', l)
        if m2:
            fl += 1
            if int(m2.group(1)) >= 6:
                big += 1
        if 'an OLD frame' in l: old += 1
        if 'shown again' in l and 'later' in l: later += 1
        if 'never shown before or after' in l: never += 1
        m3 = re.search(r'stat \d+ s: frames (\d+) total', l)
        if m3:
            frames.append(int(m3.group(1)))
    n = frames[-1] - frames[0] if len(frames) > 1 else 0
    flags = '?'
    rl = os.path.join(d, 'SwitchWOA-Render.txt')
    if os.path.exists(rl):
        for l in open(rl, errors='replace'):
            m4 = re.search(r'FLICKER AUTO: flags (\S+)', l)
            if m4:
                flags = m4.group(1).replace('swidd-flash.txt', '').strip(',') or 'none'
    rate = 100.0 * fl / n if n else 0
    return '[%s] %s: %d cycles, %d frames, %d flashes (%.1f %%), >=6 tiles %d, never seen %d, old %d, later %d' % (
        flags, os.path.basename(os.path.dirname(d.rstrip('/\\'))) + '/' + os.path.basename(d.rstrip('/\\')), int(cyc) if cyc != '?' else -1,
        n, fl, rate, big, never, old, later)

for arg in sys.argv[1:]:
    for d in sorted(glob.glob(arg)):
        print(one(d))
