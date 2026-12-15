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
      <nav aria-label="Project"><h4>Project</h4>${a('', 'Home page')}${a('guide/', 'Wiki')}${a('contributors/', 'Contributors')}${a('https://github.com/sp00nznet/xboxrecomp', 'GitHub')}${a('https://discord.gg/CRpzGWZFcu', 'Discord')}</nav>
      <nav aria-label="Legal"><h4>Legal</h4>${a('license/', 'License')}${a('legal/', 'Legal')}${a('privacy/', 'Privacy')}</nav>
    </div>
    <p class="sf-bottom">© 2026 sp00nz and xboxrecomp contributors · Code: MIT, some files LGPL-2.1 · Xbox is a trademark of Microsoft.</p>`;
})();
