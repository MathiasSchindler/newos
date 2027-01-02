import { inspectObject, machineText, objectText } from './object.mjs';

const targets = ['linux-x86_64', 'linux-aarch64', 'macos-aarch64'];
const views = ['assembly', 'preprocessed', 'tokens', 'ast', 'ir', 'object'];
const encoder = new TextEncoder();
const decoder = new TextDecoder();

export async function createCompiler(bytes) {
  const { instance } = await WebAssembly.instantiate(bytes, {});
  const api = instance.exports;
  const capacity = api.ncc_capacity();

  function output(status, binary) {
    // Growing linear memory during compilation detaches earlier JS views.
    const result = new Uint8Array(api.memory.buffer, api.ncc_output(), api.ncc_output_size());
    if (!status && binary) return { ok: true, bytes: result.slice() };
    return { ok: status === 0, text: decoder.decode(result) };
  }

  function compile(source, target, view = 'assembly') {
    const id = targets.indexOf(target);
    if (id < 0) throw new RangeError(`Unknown ncc target: ${target}`);
    const mode = views.indexOf(view);
    if (mode < 0) throw new RangeError(`Unknown compiler view: ${view}`);
    const input = new Uint8Array(api.memory.buffer, api.ncc_input(), capacity);
    const { read, written } = encoder.encodeInto(source, input);
    if (read !== source.length) return { ok: false, text: `Source exceeds ${capacity} UTF-8 bytes.` };
    return output(api.ncc_compile(written, id, mode), view === 'object');
  }

  function explore(source, target, view) {
    const start = performance.now();
    const result = compile(source, target, view === 'machine' ? 'object' : view);
    const object = result.ok && view === 'assembly' ? output(api.ncc_emit_object(), true) : result;
    const elapsed = performance.now() - start;
    if (!object.ok && result.ok) return { ...result, elapsed, warning: object.text };
    if (!object.bytes) return { ...result, elapsed };
    const bytes = object.bytes;
    const info = inspectObject(bytes);
    const text = view === 'machine' ? machineText(bytes, info, target) :
      view === 'object' ? objectText(bytes, info) : result.text;
    return { ok: true, text, elapsed, bytes, codeSize: info.codeSize, format: info.format };
  }

  return { compile, explore, get memoryBytes() { return api.memory.buffer.byteLength; } };
}
