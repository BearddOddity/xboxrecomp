// Shared by every page: theme button + site footer. Links are built from this file's own URL,
// so the same footer works at any depth (/, /contributors/, /guide/, 404).
(() => {
  const root = new URL('.', document.currentScript.src).href;
  const btn = document.getElementById('themeBtn');
  if (btn) btn.onclick = () => {
    const t = document.documentElement.dataset.theme === 'dark' ? 'light' : 'dark';
    document.documentElement.dataset.theme = t; localStorage.setItem('theme', t);
  };
  const f = document.getElementById('site-foot');
  if (!f) return;
  const a = (href, text) => `<a href="${/^https?:/.test(href) ? href : root + href}">${text}</a>`;
  f.innerHTML = `
    <div class="sf-top">
      <div class="sf-brand"><img src="${root}icon.svg" alt="" width="36" height="36">
        <div><b>xboxrecomp</b><small>Unofficial fan project. Not made by, affiliated with, or endorsed by Microsoft or Xbox.</small></div></div>
      <nav aria-label="Project"><h4>Project</h4>${a('', 'Home page')}${a('guide/', 'Wiki')}${a('games/', 'Games')}${a('contributors/', 'Contributors')}${a('https://github.com/sp00nznet/xboxrecomp', 'GitHub')}${a('https://discord.gg/CRpzGWZFcu', 'Discord')}</nav>
      <nav aria-label="Legal"><h4>Legal</h4>${a('license/', 'License')}${a('legal/', 'Legal')}${a('privacy/', 'Privacy')}</nav>
    </div>
    <p class="sf-bottom">© 2026 sp00nz and xboxrecomp contributors · Code: MIT, some files LGPL-2.1 · Xbox is a trademark of Microsoft.</p>`;
})();

// Games list = the "Projects Using This Toolkit" table in upstream README (that table is the source of truth).
// Cached 15 min like the rest. Used by the home page strip and /games/.
async function loadGames() {
  const key = 'gh:games', hit = JSON.parse(localStorage.getItem(key) || 'null');
  let sec = hit && Date.now() - hit.t < 15 * 60e3 ? hit.v : null;
  if (!sec) {
    const r = await fetch('https://raw.githubusercontent.com/sp00nznet/xboxrecomp/main/README.md');
    if (!r.ok) throw new Error(r.status);
    sec = ((await r.text()).split(/^## Projects Using This Toolkit/m)[1] || '').split(/^## /m)[0];
    try { localStorage.setItem(key, JSON.stringify({ t: Date.now(), v: sec })); } catch {}
  }
  const link = s => s.match(/\[([^\]]+)\]\((https:\/\/github\.com\/[^)\s]+)\)/) || [];
  return sec.split('\n').filter(l => /^\|/.test(l) && !/^\|\s*:?-/.test(l)).slice(1).map(l => {
    const [game, creator = '', repo = '', version = '', platforms = '', status = ''] = l.split('|').slice(1, -1).map(s => s.trim());
    const [, login = '', creatorUrl] = link(creator), [, repoName, repoUrl] = link(repo);
    return { game, login: login.replace(/^@/, ''), creatorUrl, repoName, repoUrl, version, platforms, status };
  }).filter(g => g.game);
}
