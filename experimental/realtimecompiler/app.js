import { highlightSyntax } from './syntax.js';
import { diffAssembly } from './diff.mjs';

const examples = {
  dot: `#include <stdint.h>

// Dot product of two integer vectors
int32_t dot_product(
    const int32_t *a,
    const int32_t *b,
    unsigned n
) {
    int32_t sum = 0;

    for (unsigned i = 0; i < n; ++i) {
        sum += a[i] * b[i];
    }

    return sum;
}
`,
  bits: `// Multiply by nine with a shift and add
unsigned mix(unsigned x) {
    x ^= x >> 16;
    x *= 9U;
    return x ^ (x >> 5);
}
`,
  scan: `#include <stddef.h>

// Find the first newline or NUL byte
size_t line_end(const unsigned char *s, size_t n) {
    for (size_t i = 0; i < n; ++i)
        if (s[i] == '\\n' || s[i] == 0) return i;
    return n;
}
`,
  layout: `// The selected target uses 64-bit pointers,
// even when the compiler runs in wasm32.
struct Record {
    char tag;
    long value;
    void *next;
};

unsigned long record_size(void) {
    return sizeof(struct Record);
}

long read_value(const struct Record *p) {
    return p->value;
}
`,
  blank: '',
};

const byId = id => document.getElementById(id);
const source = byId('source');
const highlight = byId('highlight');
const main = document.querySelector('main');
const compare = byId('compare');
const fade = byId('fade');
let edits = 0;
const example = byId('example');
const auto = byId('auto');
const status = byId('status');
const panes = [createPane(1, 'macos-aarch64'), createPane(2, 'linux-x86_64')];
let worker;
let ready = false;
let busy = false;
let pending = false;
let revision = 0;
let debounce;
let watchdog;
let current = example.value;

function report(text, state = '') {
  status.textContent = text;
  status.dataset.state = state;
}

function numberLines(gutter, text) {
  const length = text.split('\n').length - (text.endsWith('\n') ? 1 : 0);
  gutter.textContent = Array.from({ length }, (_, i) => i + 1).join('\n');
}

function cursor() {
  const start = source.value.slice(0, source.selectionStart);
  byId('cursor').textContent = `Ln ${start.split('\n').length}, Col ${start.length - start.lastIndexOf('\n')}`;
}

function syncSource() {
  // Reserve the textarea's actual scrollbars on systems without overlay scrollbars.
  highlight.style.width = `${source.clientWidth}px`;
  highlight.style.height = `${source.clientHeight}px`;
  highlight.scrollTop = source.scrollTop;
  highlight.scrollLeft = source.scrollLeft;
  byId('source-lines').scrollTop = source.scrollTop;
}

function paintSource() {
  const text = source.value;
  // Avoid tokenizing a very large paste on the UI thread.
  if (text.length > 65536) highlight.textContent = text + '\n';
  else highlight.innerHTML = highlightSyntax('main.c', text) + '\n';
  numberLines(byId('source-lines'), text + '\n');
  cursor();
  syncSource();
}

function paintTokens(parent, text) {
  const tokens = /^[.\w$]+:|^\.[\w.]+|(?<=^    )[a-z][\w.]*|%\w+|\b(?:[xwvdqs]\d+|sp|[xw]zr)\b|(?:[#$]-?|-|\b)(?:0x[\da-f]+|\d+)\b/gmi;
  let pos = 0;
  for (const match of text.matchAll(tokens)) {
    parent.append(text.slice(pos, match.index));
    const span = document.createElement('span');
    const token = match[0];
    span.className = token.endsWith(':') ? 'label' : token.startsWith('.') ? 'directive' :
      /^[#$\d-]/.test(token) ? 'immediate' : /^(%|[xwvdqs]\d|sp|[xw]zr)/.test(token) ? 'register' : 'opcode';
    span.textContent = token;
    parent.append(span);
    pos = match.index + token.length;
  }
  parent.append(text.slice(pos));
}

function marker(mark, stamp) {
  if (!mark) return null;
  const age = stamp - mark.stamp;
  const timed = fade.value === 'time';
  if (age >= (timed ? 3000 : 8)) return null;
  const span = document.createElement('span');
  span.className = `change ${mark.kind} ${fade.value}`;
  if (timed) span.style.animationDelay = `${-age}ms`;
  else span.style.setProperty('--born', mark.stamp);
  return span;
}

function paintAssembly(result, gutter, text, diff, stamp) {
  const code = document.createDocumentFragment();
  const numbers = document.createDocumentFragment();
  if (!diff) {
    if (text.length > 65536) code.append(text);
    else paintTokens(code, text);
    numberLines(gutter, text);
  } else {
    diff.lines.forEach((line, i) => {
      const gap = marker(diff.gaps[i], stamp);
      if (gap) numbers.append(gap);
      numbers.append(`${i + 1}\n`);
      const mark = marker(diff.marks[i], stamp);
      if (mark) {
        paintTokens(mark, line.endsWith('\n') ? line.slice(0, -1) : line);
        code.append(mark);
        if (line.endsWith('\n')) code.append('\n');
      } else paintTokens(code, line);
    });
    const end = marker(diff.gaps[diff.lines.length], stamp);
    if (end) numbers.append(end);
    gutter.replaceChildren(numbers);
  }
  result.replaceChildren(code);
}

function jumpToLine(line) {
  let start = 0;
  for (let i = 1; i < line; ++i) {
    const newline = source.value.indexOf('\n', start);
    if (newline === -1) break;
    start = newline + 1;
  }
  const end = source.value.indexOf('\n', start);
  source.focus();
  source.setSelectionRange(start, end < 0 ? source.value.length : end);
  source.scrollTop = (line - 1) * parseFloat(getComputedStyle(source).lineHeight) - source.clientHeight / 2;
  source.scrollLeft = 0;
  syncSource();
}

function showDiagnostic(element, text) {
  element.hidden = false;
  const location = /^main\.c:(\d+)(?::\d+)?/.exec(text);
  if (!location) {
    element.textContent = text;
    return;
  }
  const link = document.createElement('button');
  link.textContent = location[0];
  link.title = 'Select source line';
  link.onclick = () => jumpToLine(Number(location[1]));
  element.replaceChildren(link, text.slice(location[0].length));
}

function createPane(index, initialTarget) {
  const section = byId('output-template').content.firstElementChild.cloneNode(true);
  section.setAttribute('aria-label', `Output ${index}`);
  main.append(section);
  const get = name => section.querySelector('.' + name);
  const target = get('target'), view = get('view'), result = get('result');
  const copy = get('copy'), download = get('download'), gutter = get('numbers');
  const diagnostic = get('diagnostic'), time = get('time'), size = get('size');
  const changes = get('changes');
  let bytes, history, lastText, lastSize;
  target.value = initialTarget;
  const settings = () => ({ target: target.value, view: view.value });

  function changeFade() {
    history = fade.value !== 'off' && lastText !== undefined ? diffAssembly(null, lastText) : null;
    changes.hidden = true;
    for (const span of section.querySelectorAll('.change')) span.className = '';
  }

  function invalidate(clear) {
    result.classList.add('stale');
    diagnostic.hidden = download.hidden = copy.disabled = true;
    bytes = null;
    time.textContent = size.textContent = '';
    if (clear) {
      history = lastText = lastSize = undefined;
      changes.hidden = true;
      result.textContent = gutter.textContent = '';
      result.scrollTop = result.scrollLeft = 0;
    }
  }

  function render(data) {
    invalidate(false);
    const elapsed = data.elapsed.toFixed(1);
    time.textContent = elapsed === '0.0' ? '<0.1 ms' : `${elapsed} ms`;
    if (!data.ok) {
      showDiagnostic(diagnostic, data.text + (result.textContent ? ' · Previous output' : ''));
      return;
    }
    if (data.warning) showDiagnostic(diagnostic, data.warning);
    if (view.value === 'assembly' && lastText === data.text) {
      // Leave active fades, scroll position and text selection alone.
      changes.hidden = true;
    } else if (view.value === 'assembly') {
      const stamp = fade.value === 'time' ? performance.now() : edits;
      const diff = fade.value === 'off' ? null : diffAssembly(history, data.text, stamp);
      const counts = diff?.counts;
      changes.hidden = !counts || !(counts.added || counts.modified || counts.deleted);
      if (!changes.hidden) {
        const delta = data.codeSize - lastSize;
        const bytesChanged = delta ? ` · ${delta > 0 ? '+' : ''}${delta} B` : '';
        changes.textContent = `+${counts.added} ~${counts.modified} −${counts.deleted}${bytesChanged}`;
        changes.title = 'Assembly lines added, modified and deleted; change in code size';
      }
      paintAssembly(result, gutter, data.text, diff, stamp);
      history = diff;
      lastText = data.text;
    } else {
      if (view.value === 'preprocessed' && data.text.length <= 65536)
        result.innerHTML = highlightSyntax('main.c', data.text);
      else result.textContent = data.text;
      numberLines(gutter, data.text);
    }
    lastSize = data.codeSize;
    result.classList.remove('stale');
    gutter.scrollTop = result.scrollTop;
    copy.disabled = !data.text;
    if (data.bytes) {
      bytes = data.bytes;
      size.textContent = `${data.codeSize} B code · ${bytes.length} B ${data.format}`;
      download.hidden = false;
    }
  }

  for (const select of [target, view]) {
    select.addEventListener('change', () => {
      invalidate(true);
      changed(true);
    });
  }
  result.addEventListener('scroll', () => { gutter.scrollTop = result.scrollTop; });
  copy.addEventListener('click', async () => {
    const id = revision;
    try {
      await navigator.clipboard.writeText(result.textContent);
      if (id === revision) report(`Output ${index} copied`, 'ok');
    } catch {
      if (id === revision) report('Clipboard unavailable. Select and copy the output manually.', 'error');
    }
  });
  download.addEventListener('click', () => {
    if (!bytes) return;
    const link = document.createElement('a');
    link.download = `main-${target.value}.o`;
    link.href = URL.createObjectURL(new Blob([bytes], { type: 'application/octet-stream' }));
    link.click();
    setTimeout(() => URL.revokeObjectURL(link.href), 1000);
  });
  return { section, settings, invalidate, render, changeFade };
}

function fail(message) {
  clearTimeout(debounce);
  clearTimeout(watchdog);
  worker?.terminate();
  worker = null;
  ready = busy = pending = false;
  for (const pane of panes) pane.invalidate(false);
  report(`${message} Press Compile to retry.`, 'error');
}

function dispatch() {
  if (!pending || busy) return;
  if (!worker) {
    report('Loading compiler…');
    try {
      worker = new Worker(new URL('./worker.js', import.meta.url), { type: 'module' });
    } catch (error) {
      fail(error.message);
      return;
    }
    worker.onerror = event => fail(event.message || 'Worker failed to load.');
    worker.onmessage = ({ data }) => {
      clearTimeout(watchdog);
      if (data.fatal) return fail(data.fatal);
      if (data.ready) {
        ready = true;
      } else {
        busy = false;
        if (data.id === revision) {
          data.results.forEach((result, i) => panes[i].render(result));
          const errors = data.results.filter(r => !r.ok || r.warning).length;
          if (errors) report(errors === 2 ? 'Diagnostics in both panes' : 'See output diagnostic', 'error');
          else report(data.results.every(r => r.bytes) ? 'Compiled' : 'Views updated', 'ok');
        }
      }
      dispatch();
    };
    watchdog = setTimeout(() => fail('Compiler loading timed out.'), 15000);
  }
  if (!ready) return;
  busy = true;
  pending = false;
  report('Compiling…');
  const visible = panes.filter(p => !p.section.hidden);
  worker.postMessage({ id: revision, source: source.value, panes: visible.map(p => p.settings()) });
  watchdog = setTimeout(() => fail('Compilation timed out.'), 3000);
}

function compile() {
  clearTimeout(debounce);
  pending = true;
  dispatch();
}

function changed(immediate = false) {
  ++revision;
  pending = false;
  clearTimeout(debounce);
  for (const pane of panes) pane.invalidate(false);
  if (immediate) return compile();
  report(auto.checked ? 'Editing…' : 'Not compiled');
  if (auto.checked) debounce = setTimeout(compile, 140);
}

source.addEventListener('input', () => {
  if (fade.value === 'edits') main.style.setProperty('--edits', ++edits);
  paintSource();
  changed();
});
source.addEventListener('scroll', syncSource);
new ResizeObserver(syncSource).observe(source);
source.addEventListener('selectionchange', cursor);
source.addEventListener('keydown', event => {
  if (event.key !== 'Tab' || event.shiftKey) return;
  event.preventDefault();
  source.setRangeText('    ', source.selectionStart, source.selectionEnd, 'end');
  source.dispatchEvent(new Event('input'));
});
document.addEventListener('keydown', event => {
  if ((event.metaKey || event.ctrlKey) && event.key === 'Enter') {
    event.preventDefault();
    compile();
  }
});
if (/Mac|iPhone|iPad/.test(navigator.platform)) byId('shortcut').textContent = '⌘ ↵';
byId('compile').addEventListener('click', compile);
fade.addEventListener('change', () => {
  for (const pane of panes) pane.changeFade();
});
auto.addEventListener('change', () => {
  if (auto.checked) compile();
  else {
    clearTimeout(debounce);
    if (main.querySelector('.output:not([hidden]) .stale') && !busy) report('Not compiled');
  }
});
compare.addEventListener('change', () => {
  main.classList.toggle('compare', compare.checked);
  panes[1].section.hidden = !compare.checked;
  changed(true);
});
example.addEventListener('change', () => {
  examples[current] = source.value;
  current = example.value;
  source.value = examples[current];
  source.setSelectionRange(0, 0);
  source.scrollTop = source.scrollLeft = 0;
  paintSource();
  for (const pane of panes) pane.invalidate(true);
  changed(true);
  source.focus();
});

source.value = examples[current];
source.setSelectionRange(0, 0);
paintSource();
compile();
