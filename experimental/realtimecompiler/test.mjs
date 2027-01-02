import assert from 'node:assert/strict';
import { execFileSync, spawnSync } from 'node:child_process';
import { readFile } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';
import { createCompiler } from './build/compiler.mjs';
import { diffAssembly } from './build/diff.mjs';
import { inspectObject } from './build/object.mjs';

const original = diffAssembly(null, 'f:\n    mov w0, #1\n    ret\ng:\n    ret\n', 0);
const modified = diffAssembly(original, 'f:\n    mov w0, #2\n    ret\ng:\n    ret\n', 1);
const inserted = diffAssembly(modified, '.text\nf:\n    mov w0, #2\n    ret\ng:\n    ret\n', 4);
assert.deepEqual(inserted.counts, { added: 1, modified: 0, deleted: 0 });
assert.deepEqual(inserted.marks[0], { kind: 'added', stamp: 4 });
assert.deepEqual(inserted.marks[2], { kind: 'modified', stamp: 1 });
assert.equal(inserted.marks[3], undefined);
const deleted = diffAssembly(inserted, '.text\nf:\n    ret\n', 5);
assert.deepEqual(deleted.counts, { added: 0, modified: 0, deleted: 3 });
assert.equal(deleted.gaps[2].stamp, 5);
assert.equal(deleted.gaps[3].stamp, 5);
assert.equal(diffAssembly(deleted, '.text\nf:\n    ret\ng:\n', 6).gaps[3], undefined);
assert.equal(diffAssembly(original, '    nop\n'.repeat(200), 1).counts, undefined);
assert.equal(diffAssembly(original, '    nop\n'.repeat(9000), 1), null);

const root = fileURLToPath(new URL('../../', import.meta.url));
const ncc = process.argv[2];
const wasm = await readFile(new URL('./build/ncc.wasm', import.meta.url));
assert.deepEqual(WebAssembly.Module.imports(await WebAssembly.compile(wasm)), []);
const compiler = await createCompiler(wasm);
const initial = compiler.memoryBytes;
const cases = JSON.parse(execFileSync('python3', ['-B', '-c', `
import json, runpy
print(json.dumps(list(runpy.run_path('tests/compiler/differential.py')['programs']())))
`], { cwd: root, timeout: 10000 }));
cases.push(
  ['lp64', 'int widths(void) { return sizeof(long) + sizeof(void *) + sizeof(size_t); }'],
  ['offset', 'struct Entry { char a; long b; int *p; }; long field(struct Entry *e){return e->b;}'],
  ['constant', '#include <stdint.h>\nuint64_t f(uint64_t x){return x + 0x12345678abcdef01ULL;}'],
  ['headers', '#include <stddef.h>\n#include <stdbool.h>\nbool flag(size_t x){return x != 0;}'],
  ['target', '#ifdef __APPLE__\nint os(void){return 7;}\n#else\nint os(void){return 8;}\n#endif'],
  ['array products', 'static unsigned long table[65537][4]; unsigned long size(void){return sizeof(table);}'],
  ['loop kernels', await readFile(new URL('../../tests/compiler/arm64_loops.c', import.meta.url), 'utf8')],
);

function native(input, target, flag) {
  const reference = spawnSync(ncc, ['--strict-integrated', '-ffreestanding', '--target', target, flag, '-o', '-', '-'],
    { cwd: root, input, timeout: 10000, maxBuffer: 2 * 1024 * 1024 });
  if (reference.error) throw reference.error;
  assert.equal(reference.status, 0, `${target} ${flag}: ${reference.stderr}`);
  return reference.stdout;
}

const stages = { preprocessed: '-E', tokens: '--dump-tokens', ast: '--dump-ast', ir: '--dump-ir' };
const fixture = `#include <stdint.h>
#define scale 7
extern int g(int);
int data = 3;
int scratch[16];
int f(int32_t x) { return g(x * scale) + data; }
`;
for (const target of ['linux-x86_64', 'linux-aarch64', 'macos-aarch64']) {
  for (const [name, text] of [...cases, ['sections and relocations', fixture]]) {
    const input = text + '\n';
    const result = compiler.explore(input, target, 'assembly');
    assert.ok(result.ok, `${target}: ${name}: ${result.text}`);
    assert.ok(Buffer.from(result.text).equals(native(input, target, '-S')), `${target}: assembly differs for ${name}`);
    assert.ok(result.bytes, `${target}: ${name}: ${result.warning}`);
    assert.ok(Buffer.from(result.bytes).equals(native(input, target, '-c')), `${target}: object differs for ${name}`);
  }
  for (const [view, flag] of Object.entries(stages)) {
    const result = compiler.compile(fixture, target, view);
    assert.ok(result.ok, result.text);
    assert.equal(result.text, native(fixture, target, flag).toString(), `${target}: ${view}`);
  }
  const object = compiler.explore(fixture, target, 'object');
  const info = inspectObject(object.bytes);
  assert.ok(info.relocations > 0 && info.symbols.some(s => !s.section && /^_?g$/.test(s.name)));
  assert.ok(info.sections.some(s => s.offset === null && s.size === 64));
  assert.match(object.text, /File bytes/);
  const machine = compiler.explore('int f(void){return 42;}\n', target, 'machine');
  const expected = target.endsWith('aarch64') ? '400580d2c0035fd6' : '6a2a584863c0c3';
  assert.equal(machine.codeSize, expected.length / 2);
  assert.equal(machine.text.split('\n').slice(1).map(row => row.slice(10)).join('').replaceAll(' ', ''), expected);
  assert.ok(machine.elapsed >= 0);
  assert.ok(Buffer.from(object.bytes).equals(native(fixture, target, '-c')), 'object mutated on next edit');
  console.log(`${target}: ${cases.length + 1} identical assemblies and objects; four matching stage dumps`);
}

const target = 'linux-aarch64';
assert.match(compiler.compile('long f(void){return sizeof(void *);}', target).text, /movz x0, #8\b/);
const good = '#define value 42\nint f(void) { return value; }\n';
const invalid = 'int f(void) { return value; }\n';
const known = compiler.compile(good, target);
assert.ok(known.ok && known.text.includes('#42'));
assert.equal(compiler.compile('int bad;\0int more;', target).ok, false);
assert.equal(compiler.compile('x'.repeat(1024 * 1024), target).ok, false);
assert.equal(compiler.compile('#include "missing.h"\n', target).ok, false);
assert.throws(() => compiler.compile(good, 'unknown'), /target/);
assert.throws(() => compiler.compile(good, target, 'unknown'), /view/);
const broken = '#include <stdint.h>\nint f(void) {\nreturn unknown;\n}\n';
for (const view of ['assembly', 'ast', 'ir', 'object', 'machine']) {
  const error = compiler.explore(broken, target, view);
  assert.ok(!error.ok && !error.bytes);
  assert.match(error.text, /^main\.c:3:8: .*undeclared/);
}
assert.ok(compiler.compile(broken, target, 'tokens').ok);
assert.ok(compiler.compile(broken, target, 'preprocessed').ok);
assert.match(compiler.compile('#define v \\\n42\n' + invalid, target).text, /^main\.c:3:/);
assert.match(compiler.compile('int x;\n'.repeat(80000), target, 'tokens').text, /exceeds browser capacity/);
const before = compiler.memoryBytes;
for (let i = 0; i < 1000; ++i) {
  const error = compiler.compile(invalid, target);
  assert.ok(!error.ok && error.text.includes('undeclared'), 'stale macro or missing diagnostic');
  const edited = compiler.explore(good, target, 'assembly');
  assert.ok(edited.ok && edited.bytes && edited.text === known.text);
}
assert.equal(compiler.memoryBytes, before, 'linear memory grew during repeated edits');
console.log(`2,000 repeated edits passed; WASM ${wasm.length} bytes, memory ${initial} -> ${before} bytes`);
