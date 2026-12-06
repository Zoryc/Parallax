#!/usr/bin/env python3
"""Summarise a scan's logcat (adb logcat -v threadtime): fusion rate, job stages, draw rate.

Usage: python tools/scan_log_stats.py logcat.txt [more.txt ...] [--json out.json]

Per app process that logged 3DScanDepth (one scan session), it reports:
- seconds with depth motion ("moving": at least 1 new raw depth frame/s and >= 20 fps),
  the median new raw depth frames/s and fused frames/s over those seconds, and the
  share of new depth frames that were fused (sum fused / sum new over those seconds);
- 3DScanJob: number of fused frames and the median of each stage (ms), the writer queue
  (step 4 builds only);
- texture-frame JPEG time (arcore_app "texture frame N: ... jpeg X ms");
- 3DScanDraw (step 4 builds): median and minimum fps, median of the per-second
  average and the maximum OnDrawFrame time; else the fps field of 3DScanDepth.
"""
import json
import re
import statistics
import sys
from collections import defaultdict

LINE = re.compile(r'^(\d\d-\d\d \d\d:\d\d:\d\d\.\d+)\s+(\d+)\s+(\d+)\s+([VDIWEF])\s+(\S+?)\s*:\s(.*)$')
DEPTH = re.compile(r'fps ([\d.]+) .*raw depth new ([\d.]+)/s fused ([\d.]+)/s')
JOB = re.compile(r'frame (\d+): (\d+) points, total (\d+) ms = retango (\d+), yuv (\d+), tango3dr (\d+), '
                 r'texture frame (\d+), merge (\d+), pcl (\d+), post (\d+)(?:; writer queue (\d+))?')
DRAW = re.compile(r'([\d.]+) fps, OnDrawFrame avg ([\d.]+) ms max ([\d.]+) ms, (\d+) block draws/frame, '
                  r'(\d+) blocks in GPU buffers, (\d+) uploads \(([\d.]+) MB\)')
JPEG = re.compile(r'texture frame \d+: \d+x\d+, jpeg (\d+) ms')
STAGES = ['total', 'retango', 'yuv', 'tango3dr', 'texture', 'merge', 'pcl', 'post']


def med(values):
    return round(statistics.median(values), 1) if values else None


def summarise(path):
    sessions = defaultdict(lambda: defaultdict(list))
    first = {}
    last = {}
    with open(path, encoding='utf-8', errors='replace') as f:
        for raw in f:
            m = LINE.match(raw.rstrip('\n'))
            if not m:
                continue
            time, pid, _, _, tag, msg = m.groups()
            s = sessions[pid]
            if tag == '3DScanDepth':
                d = DEPTH.search(msg)
                if d:
                    fps, new, fused = map(float, d.groups())
                    s['depth'].append((fps, new, fused))
                    first.setdefault(pid, time)
                    last[pid] = time
            elif tag == '3DScanJob':
                j = JOB.search(msg)
                if j:
                    g = j.groups()
                    s['job'].append([int(x) for x in g[2:10]])
                    if g[10] is not None:
                        s['queue'].append(int(g[10]))
            elif tag == '3DScanDraw':
                d = DRAW.search(msg)
                if d:
                    s['draw'].append([float(x) for x in d.groups()])
            elif tag == 'arcore_app':
                j = JPEG.search(msg)
                if j:
                    s['jpeg'].append(int(j.group(1)))
    out = []
    for pid, s in sessions.items():
        if not s['depth']:
            continue
        moving = [x for x in s['depth'] if x[1] >= 1.0 and x[0] >= 20]
        r = {'file': path, 'pid': pid, 'from': first[pid], 'to': last[pid],
             'depth_seconds': len(s['depth']), 'moving_seconds': len(moving),
             'new_per_s_median': med([x[1] for x in moving]),
             'fused_per_s_median': med([x[2] for x in moving]),
             'fused_share': round(sum(x[2] for x in moving) / sum(x[1] for x in moving), 3) if moving else None,
             'fused_frames': len(s['job'])}
        for i, name in enumerate(STAGES):
            r['job_%s_ms_median' % name] = med([j[i] for j in s['job']])
        r['writer_queue_median'] = med(s['queue'])
        r['writer_queue_max'] = max(s['queue']) if s['queue'] else None
        r['jpeg_ms_median'] = med(s['jpeg'])
        if s['draw']:
            # leave out the first second (start-up)
            draw = s['draw'][1:] or s['draw']
            r['draw_fps_median'] = med([d[0] for d in draw])
            r['draw_fps_min'] = min(d[0] for d in draw)
            r['ondraw_avg_ms_median'] = med([d[1] for d in draw])
            r['ondraw_max_ms_max'] = max(d[2] for d in draw)
            r['blocks_in_gpu_max'] = int(max(d[4] for d in draw))
        else:
            r['depth_fps_median'] = med([x[0] for x in s['depth']])
            r['depth_fps_min'] = min(x[0] for x in s['depth'])
        out.append(r)
    return out


def main():
    args = sys.argv[1:]
    json_out = None
    if '--json' in args:
        i = args.index('--json')
        json_out = args[i + 1]
        del args[i:i + 2]
    if not args:
        print(__doc__)
        return 2
    results = []
    for path in args:
        results.extend(summarise(path))
    for r in results:
        print('%s pid %s (%s .. %s)' % (r['file'], r['pid'], r['from'], r['to']))
        for k, v in r.items():
            if k not in ('file', 'pid', 'from', 'to'):
                print('  %-24s %s' % (k, v))
    if json_out:
        with open(json_out, 'w', encoding='utf-8') as f:
            json.dump(results, f, indent=1)
    return 0


if __name__ == '__main__':
    sys.exit(main())
