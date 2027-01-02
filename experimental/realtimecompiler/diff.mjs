// Bounded Myers search. Keep matching runs, not a copy of the full frontier
// at every distance. A wholesale rewrite becomes a fresh baseline.
function matches(before, after) {
  const limit = 128;
  if (Math.abs(before.length - after.length) > limit) return null;
  const frontier = new Map([[1, { x: 0, run: null }]]);
  for (let d = 0; d <= limit; ++d) {
    for (let k = -d; k <= d; k += 2) {
      const left = frontier.get(k - 1), down = frontier.get(k + 1);
      const insert = k === -d || (k !== d && left.x < down.x);
      const path = insert ? down : left;
      const start = path.x + (insert ? 0 : 1);
      let x = start, y = x - k;
      while (x < before.length && y < after.length && before[x] === after[y]) {
        ++x;
        ++y;
      }
      const run = x === start ? path.run :
        { old: start, next: start - k, length: x - start, previous: path.run };
      if (x === before.length && y === after.length) {
        const runs = [];
        for (let r = run; r; r = r.previous) runs.push(r);
        return runs.reverse();
      }
      frontier.set(k, { x, run });
    }
  }
  return null;
}

export function diffAssembly(previous, text, stamp) {
  if (text.length > 65536) return null;
  const lines = text.match(/[^\n]*\n|[^\n]+$/g) || [];
  const marks = [], gaps = [];
  const next = { lines, marks, gaps };
  if (!previous) return next;
  const runs = matches(previous.lines, lines);
  if (!runs) return next;

  let old = 0, current = 0;
  const counts = { added: 0, modified: 0, deleted: 0 };
  runs.push({ old: previous.lines.length, next: lines.length, length: 0 });
  for (const run of runs) {
    const paired = Math.min(run.old - old, run.next - current);
    counts.modified += paired;
    counts.added += run.next - current - paired;
    counts.deleted += run.old - old - paired;
    for (let i = current; i < run.next; ++i) {
      marks[i] = { kind: i < current + paired ? 'modified' : 'added', stamp };
    }
    // A deletion belongs to a gap, including the gap after the last line.
    if (run.old - old > paired) gaps[run.next] = { kind: 'deleted', stamp };
    for (let i = 0; i < run.length; ++i) {
      marks[run.next + i] = previous.marks[run.old + i];
    }
    if (old === run.old && current === run.next) gaps[current] = previous.gaps[old];
    for (let i = 1; i < run.length; ++i) {
      gaps[run.next + i] = previous.gaps[run.old + i];
    }
    old = run.old + run.length;
    current = run.next + run.length;
  }
  next.counts = counts;
  return next;
}
