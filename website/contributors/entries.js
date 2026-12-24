// Reads the project's own two lists: who did what (CONTRIBUTORS.md), and what came out with each
// SDK release (the changelog in README.md). Put together, they say what each person did per release.

// "#12", and every number in "#110–#116".
const numbers = text => [...text.matchAll(/#(\d+)(?:\s*[-–]\s*#(\d+))?/g)]
  .flatMap(([, from, to]) => Array.from({ length: to ? to - from + 1 : 1 }, (_, i) => +from + i));

// A line in the changelog that credits someone: "*[@login](url)* (#12, #13)".
const CREDIT = /\[@[\w-]+\]\([^)]*\)[^\n(]*\n?[^\n(]*\(([^()]*#\d[^()]*)\)/g;

// The releases, newest first: [{ version, name, date, credited, named }].
// credited: the changes that came out with it. named: every change its section talks about.
export function releases(readme) {
  const log = (readme.split(/^## Changelog\s*$/m)[1] || '').split(/^## /m)[0];
  return log.split(/^### (?=v\d)/m).slice(1).map(section => {
    const [heading] = section.split('\n');
    return {
      version: heading.match(/^v[\d.]+/)[0],
      name: heading.match(/["“](.+?)["”]/)?.[1] || '',
      date: heading.match(/\(([^()]+)\)\s*$/)?.[1] || '',
      credited: [...section.matchAll(CREDIT)].flatMap(m => numbers(m[1])),
      named: numbers(section),
    };
  });
}

// "## Group", then "### Name — [@login](url)", then that person's text.
export function groups(contributors) {
  const all = [];
  let group, person;
  for (const line of contributors.split('\n')) {
    const g = line.match(/^## (.+)/), p = line.match(/^### (.+?)(?:\s+—\s+\[@([\w-]+)\]\([^)]*\))?\s*$/);
    if (g) { group = { name: g[1].trim(), people: [] }; person = null; all.push(group); }
    else if (p && group) { person = { name: p[1].trim(), login: p[2] || '', text: '' }; group.people.push(person); }
    else if (person && !/^---\s*$/.test(line)) person.text += line + '\n';
  }
  return all.filter(g => g.people.length);
}

// One person's text as [{ release, blocks }], newest release first. A block is one paragraph or list item.
// Which release a block belongs to:
//   1. the one its heading names (*v0.18.0*)
//   2. else the newest one that has a number from its bold words, or from its heading (*Flags (#8)*)
//   3. else the same as the block before it.
export function byRelease(text, list) {
  const release = new Map(), oldestFirst = [...list].reverse();     // change number -> the release it came out with
  for (const which of ['credited', 'named'])
    for (const r of oldestFirst) for (const n of r[which]) if (!release.has(n)) release.set(n, r);
  const releaseOf = n => {          // not in the changelog? Then the same as the closest number that is
    for (let d = 0; d < 50; d++) if (release.has(n - d) || release.has(n + d)) return release.get(n - d) || release.get(n + d);
  };
  const newest = found => list.find(r => found.map(releaseOf).includes(r));

  let named, topic, last;
  const blocks = [];
  for (let block of text.trim().split(/\n\s*\n|\n(?=- |\*[^*\s])/)) {
    const version = block.match(/^\*(v\d[\d.]*)/)?.[1];
    const heading = !version && /^\*[^*(][^*]*\*$/.test(block);
    if (version) {
      named = list.find(r => r.version === version); topic = null;
      block = block.replace(/^\*v[\d.]+(\*)?\s*(?:—\s*)?/, (_, closed) => closed ? '' : '*').replace(/^\*(.*)\*$/s, '$1').trim();
      if (!block) continue;
      block = block[0].toUpperCase() + block.slice(1);
    } else if (heading) {
      topic = newest(numbers(block));
      if (topic) named = null;
    }
    const bold = [...block.matchAll(/\*\*(.+?)\*\*/gs)].map(m => m[1]).join(' ');
    const at = named || newest(numbers(bold)) || topic || (heading || last ? null : newest(numbers(block))) || last;
    blocks.push({ text: block, heading, release: at });
    last = at || last;
  }
  blocks.reduceRight((next, b) => (b.release ||= next), undefined);     // an opening line goes with what follows it
  return [...new Set(blocks.map(b => b.release))]
    .sort((a, b) => list.indexOf(a) - list.indexOf(b))
    .map(r => ({ release: r, blocks: blocks.filter(b => b.release === r) }));
}
