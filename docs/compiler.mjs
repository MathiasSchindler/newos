const targets = ['linux-x86_64', 'linux-aarch64', 'macos-aarch64'];
const encoder = new TextEncoder();
const decoder = new TextDecoder();

export async function createCompiler(bytes) {
  const { instance } = await WebAssembly.instantiate(bytes, {});
  const api = instance.exports;
  const capacity = api.ncc_capacity();

  function compile(source, target) {
    const id = targets.indexOf(target);
    if (id < 0) throw new RangeError(`Unknown ncc target: ${target}`);
    const input = new Uint8Array(api.memory.buffer, api.ncc_input(), capacity);
    const { read, written } = encoder.encodeInto(source, input);
    if (read !== source.length) return { ok: false, text: `Source exceeds ${capacity} UTF-8 bytes.` };
    const status = api.ncc_compile(written, id);
    // Growing linear memory during compilation detaches earlier JS views.
    const result = new Uint8Array(api.memory.buffer, api.ncc_output(), api.ncc_output_size());
    return { ok: status === 0, text: decoder.decode(result) };
  }

  return { compile, get memoryBytes() { return api.memory.buffer.byteLength; } };
}
