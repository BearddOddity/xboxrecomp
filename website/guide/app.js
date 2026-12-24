// The Wiki on the website: shows the same Markdown pages as the GitHub Wiki, and adds the menu,
// icons, search and versions. pages/versions.json lists the versions, newest first, and
// pages/<version>/ holds the pages of each (wiki/wiki.py puts them there).
// Addresses: #/Page is the newest version's page, #/v0.19.0/Page is that version's.

const $ = (s, el = document) => el.querySelector(s);
const slug = name => name.trim().replace(/[?]/g, '').replace(/\s+/g, '-');
const cache = {};
const DRAFT = 'next';        // only there in a preview on your own PC
let versions = [], version = '';
const versionName = v => v === DRAFT ? 'next update (draft)' : v;
const link = (page, anchor = '', v = version) => `#/${v === versions[0] ? '' : v + '/'}${page}${anchor}`;

// Small line icons, one per page. Unknown pages fall back to "doc".
const ICONS = {
  doc: '<path d="M6 3h8l4 4v14H6z"/><path d="M14 3v4h4M9 12h6M9 16h6"/>',
  home: '<path d="M3 11l9-7 9 7"/><path d="M5 10v10h14V10"/>',
  compass: '<circle cx="12" cy="12" r="9"/><path d="M15.5 8.5l-2 5-5 2 2-5z"/>',
  wrench: '<path d="M14.7 6.3a4 4 0 0 0 5 5L12 19a2.1 2.1 0 0 1-3-3z"/><path d="M14.7 6.3L17 4"/>',
  play: '<circle cx="12" cy="12" r="9"/><path d="M10 8.5v7l5.5-3.5z"/>',
  folder: '<path d="M3 6h6l2 2h10v11H3z"/>',
  rocket: '<path d="M12 15l-3-3c1-4 4-8 10-9-1 6-5 9-9 10z"/><path d="M9 12l-4 1-2 3 4 1M12 15l-1 4-3 2-1-4"/>',
  alert: '<path d="M12 3l10 18H2z"/><path d="M12 10v5M12 18h.01"/>',
  bug: '<rect x="7" y="8" width="10" height="12" rx="5"/><path d="M12 8V5M9 5l1.5 2M15 5l-1.5 2M3 13h4M17 13h4M4 19l3-2M20 19l-3-2M4 8l3 2M20 8l-3 2"/>',
  flag: '<path d="M5 21V4M5 4h11l-2 4 2 4H5"/>',
  chat: '<path d="M4 5h16v11H9l-5 4z"/>',
  gear: '<circle cx="12" cy="12" r="3"/><path d="M12 2v3M12 19v3M2 12h3M19 12h3M4.9 4.9L7 7M17 17l2.1 2.1M4.9 19.1L7 17M17 7l2.1-2.1"/>',
  target: '<circle cx="12" cy="12" r="9"/><circle cx="12" cy="12" r="5"/><circle cx="12" cy="12" r="1"/>',
  sliders: '<path d="M4 6h10M18 6h2M4 12h4M12 12h8M4 18h12M20 18h0"/><circle cx="16" cy="6" r="2"/><circle cx="10" cy="12" r="2"/><circle cx="18" cy="18" r="2"/>',
  box: '<path d="M3 7l9-4 9 4v10l-9 4-9-4z"/><path d="M3 7l9 4 9-4M12 11v10"/>',
  terminal: '<rect x="3" y="4" width="18" height="16" rx="2"/><path d="M7 9l3 3-3 3M13 15h4"/>',
  book: '<path d="M4 4h6a2 2 0 0 1 2 2v14a2 2 0 0 0-2-2H4zM20 4h-6a2 2 0 0 0-2 2v14a2 2 0 0 1 2-2h6z"/>',
  help: '<circle cx="12" cy="12" r="9"/><path d="M9.5 9a2.5 2.5 0 1 1 3.5 2.3c-.6.3-1 .9-1 1.7M12 17h.01"/>',
  heart: '<path d="M12 20s-8-5-8-11a4.5 4.5 0 0 1 8-2.5A4.5 4.5 0 0 1 20 9c0 6-8 11-8 11z"/>',
  clock: '<circle cx="12" cy="12" r="9"/><path d="M12 7v5l3 2"/>',
  level: '<path d="M5 20v-5M12 20V9M19 20V4"/>',
  list: '<path d="M9 6h12M9 12h12M9 18h12M4 6h.01M4 12h.01M4 18h.01"/>',
  info: '<circle cx="12" cy="12" r="9"/><path d="M12 11v6M12 7.5h.01"/>',
  check: '<circle cx="12" cy="12" r="9"/><path d="M8 12l3 3 5-6"/>',
  pin: '<path d="M12 21s-7-6.5-7-12a7 7 0 0 1 14 0c0 5.5-7 12-7 12z"/><circle cx="12" cy="9" r="2.5"/>',
  monitor: '<rect x="3" y="4" width="18" height="12" rx="1"/><path d="M9 20h6M12 16v4"/>',
  star: '<path d="M12 3l2.7 5.8 6.3.8-4.6 4.3 1.2 6.3L12 17l-5.6 3.2 1.2-6.3L3 9.6l6.3-.8z"/>',
};
const PAGE_ICON = {
  'Home': 'home', 'Is-This-For-Me': 'compass', 'Set-Up-Your-PC': 'wrench', 'Practice-Without-a-Game': 'play',
  'Pick-Your-Game': 'target', 'Recompile-Your-Game': 'rocket', 'Run-Your-Game': 'monitor', 'Get-to-the-Title-Screen': 'flag',
  'Put-Your-Port-on-GitHub': 'folder', 'Fix-a-Problem': 'alert', 'Find-Out-Why-It-Crashes': 'bug', 'Look-Up-a-Crash-Address': 'pin',
  'Ask-for-Help': 'chat', 'How-It-Works': 'gear', 'Lessons-From-17-Games': 'level', 'Game-Switches': 'sliders', 'What-Each-Tool-Does': 'box',
  'Build-With-xbr': 'terminal', 'Words-Explained': 'book', 'Common-Questions': 'help', 'Every-Doc-in-Plain-Words': 'list',
  'New-in-This-Release': 'star', 'Share-Your-Fixes': 'heart',
};
// Pages that had another name before v0.19.0's rewrite, so old links keep working.
const RENAMED = {
  'Check-Your-PC': 'Set-Up-Your-PC', 'Your-First-Run': 'Practice-Without-a-Game', 'Choosing-a-Game': 'Pick-Your-Game',
  'Getting-Started': 'Recompile-Your-Game', 'Road-to-the-Title-Screen': 'Get-to-the-Title-Screen',
  'What-17-Games-Taught-Us': 'Get-to-the-Title-Screen', 'Game-Repo-Workflow': 'Put-Your-Port-on-GitHub',
  'Common-Issues': 'Fix-a-Problem', 'Debugging': 'Find-Out-Why-It-Crashes', 'Crash-Address-Cheat-Sheet': 'Look-Up-a-Crash-Address',
  'Asking-for-Help': 'Ask-for-Help', 'Environment-Variables': 'Game-Switches', 'Tools': 'What-Each-Tool-Does',
  'xboxrecomp-CLI': 'Build-With-xbr', 'Glossary': 'Words-Explained', 'FAQ': 'Common-Questions', 'Contributing': 'Share-Your-Fixes',
};
const icon = (name, cls = '') => `<svg class="${cls}" viewBox="0 0 24 24" aria-hidden="true">${ICONS[name] || ICONS.doc}</svg>`;
const pageIcon = page => icon(PAGE_ICON[page] || 'doc');

// CSS variables don't work inside SVG presentation attributes, so move those into style="".
const cssify = svg => svg.replace(/<[a-z][^>]*>/g, tag => {
  const css = [];
  tag = tag.replace(/\s(fill|stroke|stop-color|font-family)="(var\([^"]+\))"/g, (_, k, v) => { css.push(`${k}:${v}`); return ''; });
  return css.length ? tag.replace(/\s*(\/?)>$/, ` style="${css.join(';')}"$1>`) : tag;
});

// Picture for How It Works, with the words of the table below it.
function pipelineSvg() {
  const steps = [['.xbe', 'your game'], ['Read', 'xbe_parser'], ['Find', 'disasm'], ['Recognise', 'func_id'],
    ['Work out', 'abi_analysis'], ['Translate', 'recomp'], ['Build', 'CMake'], ['Your port', 'on your PC']];
  const w = 96, gap = 14;
  const boxes = steps.map(([t, s], i) => {
    const x = i * (w + gap), last = i === steps.length - 1, first = i === 0;
    const fill = last ? 'var(--accent)' : 'var(--bg-2)', col = last ? 'var(--on-accent)' : 'var(--text)';
    return `<g transform="translate(${x} 10)">
      <rect width="${w}" height="64" rx="12" fill="${fill}" stroke="${first || last ? 'var(--accent)' : 'var(--line)'}" stroke-width="2"/>
      <text x="${w / 2}" y="30" text-anchor="middle" font-family="var(--font)" font-weight="700" font-size="16" fill="${col}">${t}</text>
      <text x="${w / 2}" y="50" text-anchor="middle" font-family="var(--mono)" font-size="11" fill="${last ? 'var(--on-accent)' : 'var(--muted)'}">${s}</text>
      ${last ? '' : `<path d="M${w + 3} 32h${gap - 6}" stroke="var(--accent)" stroke-width="2.5" stroke-linecap="round"/>`}
    </g>`;
  }).join('');
  const total = steps.length * (w + gap) - gap;
  return cssify(`<svg class="pipeline" viewBox="0 0 ${total} 84" role="img" aria-label="The steps: ${steps.map(s => s[0]).join(', then ')}">${boxes}</svg>`);
}

// ---------- Markdown ----------
const headingIds = new Map();
function ghSlug(text) {
  return text.toLowerCase().replace(/<[^>]+>/g, '').replace(/[^\w\s-]/g, '').trim().replace(/\s/g, '-');
}
marked.use({
  gfm: true,
  renderer: {
    heading(text, level, raw) {
      if (level === 1) return `<h1>${text}</h1>`;
      let id = ghSlug(raw), n = headingIds.get(id) || 0;
      headingIds.set(id, n + 1);
      if (n) id += '-' + n;
      return `<h${level} id="${id}">${text}<a class="anchor" href="${link(current)}#${id}" aria-label="Link to this section">#</a></h${level}>`;
    },
  },
});
const wikiLinks = md => md.replace(/\[\[([^\]|]+)(?:\|([^\]]+))?\]\]/g, (_, a, b) => {
  const [text, page] = b ? [a, b] : [a, a];
  return `[${text}](${link(slug(page))})`;
});

async function load(page, v = version) {
  const key = v + '/' + page;
  if (!(key in cache)) {
    const r = await fetch(`pages/${key}.md`, { cache: 'no-cache' });
    cache[key] = r.ok ? await r.text() : null;
  }
  return cache[key];
}

function enhance(root) {
  // GitHub alerts: > [!TIP] ...
  root.querySelectorAll('blockquote').forEach(bq => {
    const p = bq.querySelector('p');
    const m = p && p.innerHTML.match(/^\[!(TIP|NOTE|IMPORTANT|WARNING|CAUTION)\]\s*/);
    if (m) {
      const kind = m[1].toLowerCase();
      p.innerHTML = p.innerHTML.slice(m[0].length);
      if (!p.innerHTML.trim()) p.remove();
      const div = document.createElement('div');
      div.className = `callout ${kind}`;
      div.innerHTML = icon(kind === 'tip' ? 'rocket' : kind === 'note' ? 'info' : 'alert') +
        `<div class="ttl">${{ tip: 'Tip', note: 'Note', important: 'Important', warning: 'Warning', caution: 'Careful' }[kind]}</div>` + bq.innerHTML;
      bq.replaceWith(div);
      return;
    }
    // "> **Level:** Beginner · **Read:** 3 min" -> pills
    if (p && /^<strong>Level:<\/strong>/.test(p.innerHTML.trim())) {
      const parts = p.innerHTML.split(' · ');
      const meta = document.createElement('div');
      meta.className = 'meta';
      meta.innerHTML = parts.map(part => {
        const km = part.match(/<strong>(\w+):<\/strong>\s*(.*)/);
        if (!km) return `<span class="pill">${part}</span>`;
        const [, k, v] = km;
        if (k === 'Level') return `<span class="pill lv-${v.toLowerCase().split(/\W/)[0]}">${icon('level')}${v}</span>`;
        return `<span class="pill">${icon('clock')}${k}: ${v}</span>`;
      }).join('');
      bq.replaceWith(meta);
    }
  });
  root.querySelectorAll('table').forEach(t => {
    const w = document.createElement('div');
    w.className = 'table-wrap';
    t.replaceWith(w);
    w.appendChild(t);
  });
  // Long names of switches may break after an underscore, so tables fit on a phone.
  root.querySelectorAll('td code').forEach(c => { c.innerHTML = c.innerHTML.replace(/_/g, '_<wbr>'); });
  root.querySelectorAll('pre').forEach(pre => {
    const b = document.createElement('button');
    b.className = 'copy';
    b.textContent = 'Copy';
    b.onclick = async () => {
      await navigator.clipboard.writeText(pre.querySelector('code').innerText);
      b.textContent = 'Copied'; b.classList.add('done');
      setTimeout(() => { b.textContent = 'Copy'; b.classList.remove('done'); }, 1500);
    };
    pre.appendChild(b);
  });
  // In-page anchors (#1-setup) -> keep them on this page.
  root.querySelectorAll('a[href^="#"]:not([href^="#/"])').forEach(a => a.setAttribute('href', link(current, a.getAttribute('href'))));
  // Page links as GitHub wikis write them (Fix-a-Problem, Fix-a-Problem#the-graphics-wait) -> site routes.
  root.querySelectorAll('a[href]').forEach(a => {
    const m = a.getAttribute('href').match(/^([\w-]+)(#[\w-]*)?$/);
    if (m) a.setAttribute('href', link(m[1], m[2]));
  });
  root.querySelectorAll('a[href^="http"]').forEach(a => { a.target = '_blank'; a.rel = 'noopener'; });
}

// ---------- Menu ----------
// Its first line names the version. With more than one version, that becomes a picker.
let order = [];
async function buildSidebar() {
  const md = await load('_Sidebar') || '';
  let html = versions.length > 1
    ? `<label class="version">xboxrecomp version<select id="version">${versions.map((v, i) =>
        `<option value="${v}"${v === version ? ' selected' : ''}>${versionName(v)}${v === versions.find(x => x !== DRAFT) ? ' (newest)' : ''}</option>`).join('')}</select></label>`
    : `<span class="version">For xboxrecomp <b>${versionName(version)}</b></span>`;
  order = [];
  for (const line of md.split('\n').slice(1)) {
    const group = line.match(/^\*\*(.+)\*\*\s*$/), item = line.match(/^-\s*\[\[(.+?)\]\]/);
    if (group) html += `<h4>${group[1]}</h4>`;
    else if (item) {
      const page = slug(item[1]), label = page === 'Home' ? 'Wiki home' : item[1];     // "Home page" is the website's
      order.push([page, label]);
      html += `<a href="${link(page)}" data-page="${page}">${pageIcon(page)}<span>${label}</span></a>`;
    } else if (line.startsWith('[')) html += `<div class="side-links">${marked.parseInline(line)}</div>`;
  }
  $('#sidebar').innerHTML = html;
  $('#sidebar').querySelectorAll('a[href^="http"]').forEach(a => { a.target = '_blank'; a.rel = 'noopener'; });
  $('#version')?.addEventListener('change', async e => {
    const v = e.target.value;
    location.hash = link(await load(current, v) == null ? 'Home' : current, '', v);     // the same page, if it has one
  });
  $('#foot').innerHTML = marked.parse(wikiLinks(await load('_Footer') || ''));
  $('#foot').querySelectorAll('a[href^="http"]').forEach(a => { a.target = '_blank'; a.rel = 'noopener'; });
}

// The Wiki's home: its "All pages" lists become rows with an icon, a name and what the page is for.
function indexRows(root) {
  for (let el = root.querySelector('#all-pages')?.nextElementSibling; el && el.tagName !== 'H2'; el = el.nextElementSibling) {
    if (el.tagName === 'P') el.className = 'index-name';
    if (el.tagName !== 'UL') continue;
    const list = document.createElement('div');
    list.className = 'index-list';
    for (const li of el.children) {
      const a = li.querySelector('a'), name = a.textContent;
      const row = document.createElement('a');
      row.href = a.getAttribute('href');
      a.remove();
      row.innerHTML = `${pageIcon(row.hash.split('/').pop())}<b>${name}</b><span>${li.innerHTML.replace(/^:\s*/, '')}</span>`;
      list.append(row);
    }
    el.replaceWith(list);
    el = list;
  }
}

// ---------- Router ----------
let current = '';
async function route() {
  const [path, anchor] = location.hash.replace(/^#\/?/, '').split('#');
  const parts = path.split('/').filter(Boolean);
  const v = versions.includes(parts[0]) ? parts.shift() : versions[0];
  const page = parts[0] || 'Home';
  if (RENAMED[page] && await load(page, v) == null) { location.replace(link(RENAMED[page], '', v)); return; }
  const changed = page !== current || v !== version;
  current = page;
  if (v !== version) { version = v; await buildSidebar(); }
  document.body.classList.remove('nav-open');
  $('#scrim').hidden = true;
  if (changed) {
    const md = await load(page), root = $('#content');
    headingIds.clear();
    if (md == null) {
      root.innerHTML = `<h1>Page not found</h1><p>There is no page called “${esc(page)}” for xboxrecomp ${versionName(v)}. Try the search, or start at the <a href="${link('Home')}">Wiki's home</a>.</p>`;
    } else {
      // The boxes below the page lead to the next one, so the page's own "Next:" line can go.
      const next = md.match(/\n\*\*Next:\*\* \[\[(.+?)\]\]\s*$/);
      root.innerHTML = marked.parse(wikiLinks(next ? md.slice(0, next.index) : md));
      enhance(root);
      if (page === 'Home') indexRows(root);
      if (page === 'How-It-Works') $('#from-xbe-to-exe')?.insertAdjacentHTML('afterend', pipelineSvg());
      pager(page, next && slug(next[1]));
    }
    if (v !== versions.find(x => x !== DRAFT)) root.insertAdjacentHTML('afterbegin', v === DRAFT
      ? `<div class="callout note">${icon('info')}<div class="ttl">This is a draft</div><p>It describes the next update of xboxrecomp. Nobody else can see it on the website yet. vNEXT stands for that update's version number.</p></div>`
      : `<div class="callout warning">${icon('info')}<div class="ttl">These pages are for an older version, ${v}</div><p>The newest one is ${versionName(versions.find(x => x !== DRAFT))}: <a href="${link('Home', '', versions.find(x => x !== DRAFT))}">go to its pages</a>.</p></div>`);
    document.title = `${$('#content h1').textContent} · ${page === 'Home' ? 'xboxrecomp' : 'xboxrecomp Wiki'}`;
    document.querySelectorAll('.sidebar a').forEach(a => a.classList.toggle('active', a.dataset.page === page));
  }
  const target = anchor && document.getElementById(decodeURIComponent(anchor));
  if (target) target.scrollIntoView();
  else if (changed) window.scrollTo(0, 0);
}

function pager(page, next) {
  const i = order.findIndex(([p]) => p === page);
  const before = order[i - 1], after = order.find(([p]) => p === next) || order[i + 1];
  $('#pager').innerHTML = i < 0 ? '' :
    (before ? `<a class="prev" href="${link(before[0])}"><small>← Previous</small><b>${before[1]}</b></a>` : '') +
    (after ? `<a class="next" href="${link(after[0])}"><small>Next →</small><b>${after[1]}</b></a>` : '');
}

// ---------- Search ----------
const buildIndex = () => Promise.all(order.map(([p]) => load(p)));
const strip = md => md
  .replace(/```[\s\S]*?```|<!--[\s\S]*?-->|<[^>]+>/g, ' ')                      // code, notes, tags
  .replace(/\[\[([^\]]+)\]\]|\[([^\]]+)\]\([^)]+\)/g, '$1$2')                   // links: keep their words
  .replace(/^\s*[-#>]+\s|[*`|]+|:?-{3,}:?/gm, ' ').replace(/\s+/g, ' ');
// Every word has to be on the page. Pages with them in the title come first, then pages with the exact phrase.
function search(q) {
  const box = $('#results'), words = q.trim().toLowerCase().split(/\s+/), phrase = words.join(' ');
  if (phrase.length < 2) { box.hidden = true; return; }
  const hits = [];
  for (const [p, name] of order) {
    const text = strip(cache[version + '/' + p] || ''), low = text.toLowerCase(), title = name.toLowerCase();
    if (!words.every(w => low.includes(w) || title.includes(w))) continue;
    const at = Math.max(0, low.includes(phrase) ? low.indexOf(phrase) : low.indexOf(words[0]));
    const snip = esc(text.slice(Math.max(0, at - 45), at + 75))
      .replace(new RegExp(words.map(w => esc(w).replace(/[.*+?^${}()|[\]\\]/g, '\\$&')).join('|'), 'ig'), m => `<mark>${m}</mark>`);
    hits.push({ p, name, snip, score: words.every(w => title.includes(w)) ? 0 : low.includes(phrase) ? 1 : 2 });
  }
  hits.sort((a, b) => a.score - b.score);
  box.innerHTML = hits.length
    ? hits.slice(0, 8).map((h, i) => `<a href="${link(h.p)}" class="${i ? '' : 'sel'}" role="option"><b>${esc(h.name)}</b><small>…${h.snip}…</small></a>`).join('')
    : '<a><small>No page has that. Try fewer or shorter words, or ask on Discord.</small></a>';
  box.hidden = false;
}

// ---------- Wiring ----------
(async () => {
  versions = await fetch('pages/versions.json', { cache: 'no-cache' }).then(r => r.json());
  window.addEventListener('hashchange', () => { $('#results').hidden = true; route(); });
  await route();
})().catch(() => {
  $('#content').innerHTML = '<h1>The Wiki did not load</h1><p>Check your connection and reload the page. The same pages are on the <a href="https://github.com/BearddOddity/xboxrecomp/wiki">GitHub Wiki</a>.</p>';
});

const input = $('#search');
input.addEventListener('focus', buildIndex);
input.addEventListener('input', async () => { await buildIndex(); search(input.value); });
input.addEventListener('keydown', e => {
  const items = [...$('#results').querySelectorAll('a[href]')];
  const sel = items.findIndex(a => a.classList.contains('sel'));
  if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
    e.preventDefault();
    const n = (sel + (e.key === 'ArrowDown' ? 1 : -1) + items.length) % items.length;
    items.forEach((a, i) => a.classList.toggle('sel', i === n));
  } else if (e.key === 'Enter' && items[sel]) {
    location.hash = items[sel].getAttribute('href');
    input.value = ''; $('#results').hidden = true; input.blur();
  } else if (e.key === 'Escape') { $('#results').hidden = true; input.blur(); }
});
$('#results').addEventListener('click', () => { input.value = ''; $('#results').hidden = true; });
document.addEventListener('click', e => { if (!e.target.closest('.search')) $('#results').hidden = true; });
document.addEventListener('keydown', e => {
  if (e.key === '/' && document.activeElement !== input) { e.preventDefault(); input.focus(); }
});
$('#menuBtn').onclick = () => {
  const open = document.body.classList.toggle('nav-open');
  $('#scrim').hidden = !open;
  $('#menuBtn').setAttribute('aria-expanded', open);
};
$('#scrim').onclick = () => $('#menuBtn').click();
