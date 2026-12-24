// Shared by every page: the theme button, the footer, and the lists that come live from GitHub.

// Folder this file is served from = site root, at any page depth.
const SITE_ROOT = new URL('.', document.currentScript.src).href;
const SDK = 'sp00nznet/xboxrecomp';

// What the browser remembers for this site. Some people block that, and then even reading it fails.
const kept = key => { try { return localStorage.getItem(key); } catch {} };
const keep = (key, value) => { try { localStorage.setItem(key, value); } catch {} };

// Keeps an answer from GitHub for a while, so visitors stay well under its limit of 60 calls an hour.
async function cached(key, minutes, ask) {
  const hit = JSON.parse(kept(key) || 'null');
  if (hit && Date.now() - hit.t < minutes * 60e3) return hit.v;
  const v = await ask();
  keep(key, JSON.stringify({ t: Date.now(), v }));
  return v;
}
async function answer(url) {
  const r = await fetch(url);
  if (!r.ok) throw new Error(r.status);
  return r;
}
const fromApi = (path, repo = SDK) => cached('gh:' + repo + path, 15, async () => (await answer(`https://api.github.com/repos/${repo}${path}`)).json());
const fromMain = async file => (await answer(`https://raw.githubusercontent.com/${SDK}/main/${file}`)).text();

// "3 weeks ago"
function ago(date) {
  const s = (Date.now() - new Date(date)) / 1000, say = new Intl.RelativeTimeFormat('en', { numeric: 'auto' });
  for (const [unit, n] of [['year', 31536e3], ['month', 2592e3], ['week', 6048e2], ['day', 864e2], ['hour', 3600], ['minute', 60]])
    if (s >= n) return say.format(-Math.floor(s / n), unit);
  return 'just now';
}
const esc = s => String(s).replace(/[&<>"]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));

// Theme button and footer. Links are built from this file's own address, so the same footer works at
// any depth (/, /contributors/, /guide/, 404).
(() => {
  const root = SITE_ROOT;
  const btn = document.getElementById('themeBtn');
  if (btn) btn.onclick = () => {
    const t = document.documentElement.dataset.theme === 'dark' ? 'light' : 'dark';
    document.documentElement.dataset.theme = t; keep('theme', t);
  };
  const f = document.getElementById('site-foot');
  if (!f) return;
  const a = (href, text) => `<a href="${/^https?:/.test(href) ? href : root + href}">${text}</a>`;
  f.innerHTML = `
    <div class="sf-top">
      <div class="sf-brand"><img src="${root}icon.svg" alt="" width="36" height="36">
        <div><b>xboxrecomp</b><small>Unofficial open-source project. Not made by, affiliated with, or endorsed by Microsoft or Xbox.</small>
        <small class="sf-maint">Website: ${a('https://github.com/sp00nznet', '@sp00nznet')} (owner) and ${a('https://github.com/BearddOddity', '@BearddOddity')} (maintainer)</small></div></div>
      <nav aria-label="Project"><h4>Project</h4>${a('', 'Home page')}${a('guide/', 'Wiki')}${a('games/', 'Games')}${a('contributors/', 'Contributors')}${a('https://github.com/sp00nznet/xboxrecomp', 'GitHub')}${a('https://discord.gg/CRpzGWZFcu', 'Discord')}</nav>
      <nav aria-label="Legal"><h4>Legal</h4>${a('license/', 'License')}${a('legal/', 'Legal')}${a('privacy/', 'Privacy')}</nav>
    </div>
    <p class="sf-bottom">© 2026 sp00nz and xboxrecomp contributors · Code: MIT, some files LGPL-2.1 · Xbox is a trademark of Microsoft.</p>`;
})();

// Games list = the "Projects Using This Toolkit" table in upstream README (that table is the source of truth).
// Used by the home page and /games/.
async function loadGames() {
  const sec = await cached('gh:games', 15, async () =>
    ((await fromMain('README.md')).split(/^## Projects Using This Toolkit/m)[1] || '').split(/^## /m)[0]);
  // Our hand-checked levels (games/status.json) beat the README's three words. ponytail: static file, edited by a maintainer.
  const checked = await fetch(SITE_ROOT + 'games/status.json').then(r => r.ok ? r.json() : {}).catch(() => ({}));
  const link = s => s.match(/\[([^\]]+)\]\((https:\/\/github\.com\/[^)\s]+)\)/) || [];
  return sec.split('\n').filter(l => /^\|/.test(l) && !/^\|\s*:?-/.test(l)).slice(1).map(l => {
    const [game, creator = '', repo = '', version = '', platforms = '', status = ''] = l.split('|').slice(1, -1).map(s => s.trim());
    const [, login = '', creatorUrl] = link(creator), [, repoName, repoUrl] = link(repo);
    const c = checked[(repoName || '').toLowerCase()] || {};
    const level = c.level || { playable: 'playable', booting: 'booting', early: 'early' }[status.toLowerCase()] || 'early';
    return { game, login: login.replace(/^@/, ''), creatorUrl, repoName, repoUrl, version, platforms, status, level,
      summary: c.summary || '', checked: c.checked || '', inactive: !!c.inactive };
  }).filter(g => g.game);
}

// Game covers come from xemu's Xbox Database (xdb), found by Xbox title ID.
// Title ID: the port's own game.toml first (xboxrecomp-cli's [xbe] title_id), else this list.
// ponytail: hand list for ports without a game.toml title_id (ids from redump/xdb); a port can add title_id to drop out of it.
const TITLE_IDS = { '007: nightfire': '45410026', 'amped 2': '4d530041', 'blinx 2': '4d530065', 'blood wake': '4d530010',
  'burnout 3': '4541005b', 'dead or alive xtreme beach volleyball': '54430007', 'def jam: fight for ny': '45410049',
  'jet set radio future': '49470018', 'kung fu chaos': '4d530031', 'mortal kombat: deadly alliance': '4d57000c',
  'ssx 3': '4541003c', 'ssx tricky': '45410004', 'wreckless': '4156000a' };
const xdbCover = tid => { const n = parseInt(tid, 16);
  return `https://raw.githubusercontent.com/xemu-project/xdb/master/titles/${String.fromCharCode(n >>> 24, (n >>> 16) & 255)}/${String(n & 0xffff).padStart(3, '0')}/cover_front_thumbnail.jpg`; };
async function titleId(g) {
  const tid = g.repoUrl && await cached('gh:tid:' + g.repoUrl, 24 * 60, async () => {
    const r = await fetch(g.repoUrl.replace('https://github.com/', 'https://raw.githubusercontent.com/') + '/HEAD/game.toml');
    return r.ok ? ((await r.text()).match(/^\s*title_id\s*=\s*["']?(?:0x)?([0-9a-f]{8})\b/im) || [, ''])[1].toLowerCase() : '';
  }).catch(() => '');
  const name = g.game.toLowerCase().replace(/^jsrf: /, '');
  return tid || Object.entries(TITLE_IDS).find(([k]) => name.startsWith(k))?.[1] || '';
}
