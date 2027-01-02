import { highlightSyntax } from './syntax.js';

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

function paintAssembly(assembly, text) {
  assembly.replaceChildren();
  if (text.length > 65536) {
    assembly.textContent = text;
  } else {
    const tokens = /^[.\w$]+:|^\.[\w.]+|(?<=^    )[a-z][\w.]*|%\w+|\b(?:[xwvdqs]\d+|sp|[xw]zr)\b|(?:[#$]-?|-|\b)(?:0x[\da-f]+|\d+)\b/gmi;
    let pos = 0;
    for (const match of text.matchAll(tokens)) {
      assembly.append(text.slice(pos, match.index));
      const span = document.createElement('span');
      const token = match[0];
      span.className = token.endsWith(':') ? 'label' : token.startsWith('.') ? 'directive' :
        /^[#$\d-]/.test(token) ? 'immediate' : /^(%|[xwvdqs]\d|sp|[xw]zr)/.test(token) ? 'register' : 'opcode';
      span.textContent = token;
      assembly.append(span);
      pos = match.index + token.length;
    }
    assembly.append(text.slice(pos));
  }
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
  let bytes;
  target.value = initialTarget;
  const settings = () => ({ target: target.value, view: view.value });

  function invalidate(clear) {
    result.classList.add('stale');
    diagnostic.hidden = download.hidden = copy.disabled = true;
    bytes = null;
    time.textContent = size.textContent = '';
    if (clear) {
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
    if (view.value === 'assembly') paintAssembly(result, data.text);
    else if (view.value === 'preprocessed' && data.text.length <= 65536)
      result.innerHTML = highlightSyntax('main.c', data.text);
    else result.textContent = data.text;
    result.classList.remove('stale');
    numberLines(gutter, data.text);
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
  return { section, settings, invalidate, render };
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
