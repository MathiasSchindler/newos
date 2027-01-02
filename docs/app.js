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
const assembly = byId('assembly');
const target = byId('target');
const example = byId('example');
const auto = byId('auto');
const copy = byId('copy');
const status = byId('status');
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

function numberLines(id, text) {
  const length = text.split('\n').length - (text.endsWith('\n') ? 1 : 0);
  byId(id).textContent = Array.from({ length }, (_, i) => i + 1).join('\n');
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
  numberLines('source-lines', text + '\n');
  cursor();
  syncSource();
}

function paintAssembly(text) {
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
  numberLines('assembly-lines', text);
  byId('assembly-lines').scrollTop = assembly.scrollTop;
  assembly.classList.remove('stale');
  copy.disabled = !text;
}

function fail(message) {
  clearTimeout(watchdog);
  worker?.terminate();
  worker = null;
  ready = busy = pending = false;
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
          if (data.ok) {
            paintAssembly(data.text);
            report('Compiled', 'ok');
          } else {
            report(data.text + (assembly.textContent ? ' · Showing previous output' : ''), 'error');
          }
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
  worker.postMessage({ id: revision, source: source.value, target: target.value });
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
  assembly.classList.add('stale');
  copy.disabled = true;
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
assembly.addEventListener('scroll', () => { byId('assembly-lines').scrollTop = assembly.scrollTop; });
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
    if (assembly.classList.contains('stale') && !busy) report('Not compiled');
  }
});
target.addEventListener('change', () => {
  paintAssembly('');
  changed(true);
});
example.addEventListener('change', () => {
  examples[current] = source.value;
  current = example.value;
  source.value = examples[current];
  source.setSelectionRange(0, 0);
  source.scrollTop = source.scrollLeft = 0;
  paintSource();
  paintAssembly('');
  changed(true);
  source.focus();
});
copy.addEventListener('click', async () => {
  try {
    await navigator.clipboard.writeText(assembly.textContent);
    report('Assembly copied', 'ok');
  } catch {
    report('Clipboard unavailable. Select and copy the assembly manually.', 'error');
  }
});

source.value = examples[current];
source.setSelectionRange(0, 0);
paintSource();
compile();
