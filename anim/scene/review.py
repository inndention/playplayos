# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Annotatable review timeline: serve renders for timed notes, and read the notes back into the pipeline.

  playplay-studio scene review RENDERS_DIR [--port 8790] [--host 127.0.0.1]
      Opens review/review.html for every video in the folder. Notes save next to each video as
      <video>.review.json (and in the browser). Seeking works (HTTP range requests).
  playplay-studio scene notes-by-shot NOTES.json SHOTLIST.json      notes grouped by shot / world, for re-rendering
  playplay-studio scene notes-to-starproj NOTES.json PROJECT.starproj   notes -> Star Edit markers (+ full notes kept)
  playplay-studio scene notes-vtt NOTES.json OUT.vtt               notes as captions

Notes file format (playplay-review/1):
  {"format": "playplay-review/1", "video": "...", "fps": 30, "duration": 12.5, "shots": [...],
   "notes": [{"id", "t", "t2" (range end or null), "frame", "end_frame", "timecode", "cat" (timing|content|context|look|audio|other),
              "pri" (1 must, 2 should, 3 idea), "text", "author", "created", "done", "replies": [{"author","text","at"}],
              "shot", "world"}]}
"""
import os, sys, json, re, zipfile, shutil, tempfile, mimetypes
from http.server import ThreadingHTTPServer, SimpleHTTPRequestHandler
from urllib.parse import urlparse, parse_qs, unquote

PAGE = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'review.html')
VIDEO_EXT = ('.mp4', '.mov', '.mkv', '.webm', '.m4v', '.wav', '.mp3', '.m4a')
SAFE = re.compile(r'^[^/\\]+$')


def load(path):
    with open(path) as f:
        d = json.load(f)
    if d.get('format') != 'playplay-review/1':
        raise ValueError(f'{path} is not a review notes file')
    return d


def notes_at(doc, t, slack=0.):
    """notes that cover time t (point notes within slack seconds)."""
    out = []
    for n in doc['notes']:
        t2 = n.get('t2')
        if (t2 is not None and n['t'] - slack <= t <= t2 + slack) or abs(n['t'] - t) <= slack:
            out.append(n)
    return out


def shots_from_shotlist(path):
    sl = json.load(open(path)); fps = sl['fps']; out = []; cur = None
    for i, fr in enumerate(sl['frames']):
        s = fr.get('shot', {}); k = (s.get('world'), s.get('var'), s.get('seed'))
        if cur is None or cur['k'] != k:
            cur = dict(k=k, index=len(out), start=i / fps, end=(i + 1) / fps, start_frame=i, end_frame=i + 1,
                       world=s.get('world'), var=s.get('var')); out.append(cur)
        else:
            cur['end'] = (i + 1) / fps; cur['end_frame'] = i + 1
    for s in out: s.pop('k')
    return out


def by_shot(doc, shots, open_only=True):
    """{shot index: {'shot': shot, 'notes': [...]}} so a re-render can target just the shots with notes."""
    res = {}
    for n in doc['notes']:
        if open_only and n.get('done'): continue
        t0, t1 = n['t'], n.get('t2') if n.get('t2') is not None else n['t']
        for s in shots:
            if s['start'] <= t1 and t0 < s['end']:
                res.setdefault(s['index'], dict(shot=s, notes=[]))['notes'].append(n)
    return dict(sorted(res.items()))


def to_vtt(doc, path):
    def f(t):
        ms = int(round(t * 1000)); return f'{ms // 3600000:02d}:{ms // 60000 % 60:02d}:{ms // 1000 % 60:02d}.{ms % 1000:03d}'
    lines = ['WEBVTT', '']
    for i, n in enumerate(sorted(doc['notes'], key=lambda n: n['t'])):
        end = n.get('t2') if n.get('t2') is not None else min(doc.get('duration', n['t'] + 2), n['t'] + 2)
        lines += [str(i + 1), f'{f(n["t"])} --> {f(end)}', f'[{n["cat"]}] {n["text"]}', '']
    open(path, 'w').write('\n'.join(lines))


def to_starproj(doc, proj_path, offset_s=0.):
    """Add the notes to a Star Edit project: one marker per note (label "[cat] text") plus the full notes under the
    project's top-level "reviewNotes" key, which Star Edit keeps on save. A backup of the project is written first."""
    is_zip = zipfile.is_zipfile(proj_path)
    if is_zip:
        with zipfile.ZipFile(proj_path) as z:
            names = z.namelist(); project = json.loads(z.read('project.json')); others = {n: z.read(n) for n in names if n != 'project.json'}
    else:
        project = json.load(open(proj_path))
    shutil.copy2(proj_path, proj_path + '.before-notes')
    markers = [m for m in project.get('markers', []) if not str(m.get('label', '')).startswith('[note ')]
    for n in doc['notes']:
        if n.get('done'): continue
        at = int(round((n['t'] + offset_s) * 1e6))
        txt = n['text'].replace('\n', ' ')
        markers.append(dict(at=at, label=f'[note {n["cat"]}] {txt[:120]}'))
    project['markers'] = sorted(markers, key=lambda m: m['at'])
    project['reviewNotes'] = doc['notes']
    if is_zip:
        fd, tmp = tempfile.mkstemp(dir=os.path.dirname(os.path.abspath(proj_path)), suffix='.starproj'); os.close(fd)
        with zipfile.ZipFile(tmp, 'w', zipfile.ZIP_DEFLATED) as z:
            z.writestr('project.json', json.dumps(project, indent=1))
            for n, data in others.items(): z.writestr(n, data)
        os.replace(tmp, proj_path)
    else:
        json.dump(project, open(proj_path, 'w'), indent=1)
    return len(project['markers'])


class Handler(SimpleHTTPRequestHandler):
    root = '.'

    def log_message(self, *a): pass

    def _send_json(self, obj, code=200):
        b = json.dumps(obj).encode()
        self.send_response(code); self.send_header('Content-Type', 'application/json'); self.send_header('Content-Length', str(len(b)))
        self.end_headers(); self.wfile.write(b)

    def _video_arg(self, q):
        name = q.get('video', [''])[0]
        if not SAFE.match(name) or not os.path.isfile(os.path.join(self.root, name)): return None
        return name

    def do_GET(self):
        u = urlparse(self.path); q = parse_qs(u.query)
        if u.path in ('/', '/index.html', '/review.html'):
            return self._file(PAGE, 'text/html')
        if u.path == '/api/ping': return self._send_json(dict(ok=True))
        if u.path == '/api/list':
            return self._send_json(sorted(f for f in os.listdir(self.root) if f.lower().endswith(VIDEO_EXT)))
        if u.path == '/api/notes':
            v = self._video_arg(q)
            if not v: return self._send_json(dict(error='no such video'), 404)
            p = os.path.join(self.root, v + '.review.json')
            return self._send_json(json.load(open(p)) if os.path.exists(p) else dict(format='playplay-review/1', notes=[]))
        if u.path.startswith('/files/'):
            name = unquote(u.path[7:])
            if not SAFE.match(name): return self.send_error(404)
            return self._file(os.path.join(self.root, name))
        self.send_error(404)

    def do_PUT(self):
        u = urlparse(self.path); q = parse_qs(u.query)
        if u.path != '/api/notes': return self.send_error(404)
        v = self._video_arg(q)
        if not v: return self._send_json(dict(error='no such video'), 404)
        n = int(self.headers.get('Content-Length', 0))
        if n > 20 * 1024 * 1024: return self._send_json(dict(error='too big'), 413)
        doc = json.loads(self.rfile.read(n))
        if doc.get('format') != 'playplay-review/1': return self._send_json(dict(error='bad format'), 400)
        p = os.path.join(self.root, v + '.review.json')
        tmp = p + '.tmp'; json.dump(doc, open(tmp, 'w'), indent=1); os.replace(tmp, p)
        self._send_json(dict(ok=True, notes=len(doc.get('notes', []))))

    def _file(self, path, ctype=None):
        if not os.path.isfile(path): return self.send_error(404)
        size = os.path.getsize(path); ctype = ctype or mimetypes.guess_type(path)[0] or 'application/octet-stream'
        rng = self.headers.get('Range'); start, end = 0, size - 1; code = 200
        m = re.match(r'bytes=(\d*)-(\d*)', rng or '')
        if m:
            if m.group(1): start = int(m.group(1)); end = int(m.group(2)) if m.group(2) else size - 1
            else: start = size - int(m.group(2))
            end = min(end, size - 1); code = 206
        self.send_response(code); self.send_header('Content-Type', ctype); self.send_header('Accept-Ranges', 'bytes')
        self.send_header('Content-Length', str(end - start + 1))
        if code == 206: self.send_header('Content-Range', f'bytes {start}-{end}/{size}')
        self.end_headers()
        with open(path, 'rb') as f:
            f.seek(start); left = end - start + 1
            while left > 0:
                chunk = f.read(min(1 << 20, left))
                if not chunk: break
                try: self.wfile.write(chunk)
                except (BrokenPipeError, ConnectionResetError): return
                left -= len(chunk)


def serve(folder, port=8790, host='127.0.0.1'):
    Handler.root = os.path.abspath(folder)
    srv = ThreadingHTTPServer((host, port), Handler)
    print(f'review timeline: http://{host}:{port}/  (folder {Handler.root})', flush=True)
    srv.serve_forever()


def main():
    a = sys.argv[1:]
    if not a: print(__doc__); return
    def opt(name, d):
        return type(d)(a[a.index(name) + 1]) if name in a else d
    if a[0] == 'serve': serve(a[1] if len(a) > 1 and not a[1].startswith('--') else '.', opt('--port', 8790), opt('--host', '127.0.0.1'))
    elif a[0] == 'shots': print(json.dumps(by_shot(load(a[1]), shots_from_shotlist(a[2])), indent=1))
    elif a[0] == 'starproj': print('markers now', to_starproj(load(a[1]), a[2], opt('--offset', 0.)))
    elif a[0] == 'vtt': to_vtt(load(a[1]), a[2]); print('wrote', a[2])
    else: print(__doc__)


if __name__ == '__main__':
    main()
