import { createCompiler } from './compiler.mjs';

try {
  const response = await fetch(new URL('./ncc.wasm', import.meta.url));
  if (!response.ok) throw new Error(`Loading ncc.wasm failed (HTTP ${response.status})`);
  const compiler = await createCompiler(await response.arrayBuffer());
  self.onmessage = ({ data: { id, source, panes } }) => {
    try {
      const results = panes.map(({ target, view }) => compiler.explore(source, target, view));
      self.postMessage({ id, results }, results.filter(r => r.bytes).map(r => r.bytes.buffer));
    } catch (error) {
      // A trapped instance may have an invalid stack pointer. Never reuse it.
      self.postMessage({ id, fatal: `Compiler stopped: ${error.message}` });
    }
  };
  self.postMessage({ ready: true });
} catch (error) {
  self.postMessage({ fatal: `Cannot initialize the compiler: ${error.message}` });
}
