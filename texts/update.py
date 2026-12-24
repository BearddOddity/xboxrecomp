"""update.py OUT [--write]: give #474 to #480 their new text. Only the text; title, code and state stay.
Keeps each PR as it was in OUT, and leaves one alone whose text is not the one that was sent."""
import json, os, subprocess, sys
here, out, write = os.path.dirname(os.path.abspath(__file__)), sys.argv[1], '--write' in sys.argv
os.makedirs(out, exist_ok=True)
norm = lambda s: '\n'.join(l.rstrip() for l in (s or '').replace('\r\n', '\n').split('\n')).strip()
text = lambda n, k: norm(open(os.path.join(here, f'{n}.{k}.md'), encoding='utf-8').read())
def gh(*a, body=None):
    r = subprocess.run(['gh', 'api', *a], input=body, capture_output=True)
    if r.returncode: raise SystemExit(f'gh {a}: {r.stderr.decode(errors="replace")}')
    return json.loads(r.stdout.decode('utf-8'))
for n in range(474, 481):
    url = f'repos/sp00nznet/xboxrecomp/pulls/{n}'; was = gh(url); now = norm(was['body'])
    keep = os.path.join(out, f'{n}.before.json')
    if not os.path.exists(keep): json.dump({k: was[k] for k in ('number', 'title', 'state', 'body', 'updated_at')}, open(keep, 'w'))
    if now == text(n, 'new'): print(n, 'has the new text already'); continue
    if was['user']['login'] != 'BearddOddity' or was['state'] != 'open' or now != text(n, 'old'):
        print(n, 'LEFT ALONE:', was['user']['login'], was['state'], 'text as sent' if now == text(n, 'old') else 'text was changed since'); continue
    if not write: print(n, 'would change', len(now), '->', len(text(n, 'new')), 'characters'); continue
    gh('-X', 'PATCH', url, '--input', '-', body=json.dumps({'body': text(n, 'new')}).encode())
    is_ = gh(url); print(n, 'updated' if norm(is_['body']) == text(n, 'new') and is_['title'] == was['title'] and is_['state'] == 'open' else 'WRONG AFTER UPDATE', is_['html_url'])
