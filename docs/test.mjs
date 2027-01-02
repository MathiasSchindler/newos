import assert from 'node:assert/strict';
import { execFileSync, spawnSync } from 'node:child_process';
import { readFile } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';
import { createCompiler } from './build/compiler.mjs';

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

for (const target of ['linux-x86_64', 'linux-aarch64', 'macos-aarch64']) {
  for (const [name, text] of cases) {
    const input = text + '\n';
    const reference = spawnSync(ncc, ['--strict-integrated', '-ffreestanding', '--target', target, '-S', '-o', '-', '-'],
      { cwd: root, input, timeout: 10000 });
    if (reference.error) throw reference.error;
    assert.equal(reference.status, 0, `${target}: native ncc rejected ${name}: ${reference.stderr}`);
    const result = compiler.compile(input, target);
    assert.ok(result.ok, `${target}: ${name}: ${result.text}`);
    assert.ok(Buffer.from(result.text).equals(reference.stdout), `${target}: assembly differs for ${name}`);
  }
  console.log(`${target}: ${cases.length} identical assemblies`);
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
const before = compiler.memoryBytes;
for (let i = 0; i < 1000; ++i) {
  const error = compiler.compile(invalid, target);
  assert.ok(!error.ok && error.text.includes('undeclared'), 'stale macro or missing diagnostic');
  assert.deepEqual(compiler.compile(good, target), known);
}
assert.equal(compiler.memoryBytes, before, 'linear memory grew during repeated edits');
console.log(`2,000 repeated edits passed; WASM ${wasm.length} bytes, memory ${initial} -> ${before} bytes`);
