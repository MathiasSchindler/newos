// Read the little-endian relocatable objects emitted by ncc, not linked images.
const decoder = new TextDecoder();
const hex = (n, width) => n.toString(16).padStart(width, '0');

export function inspectObject(bytes) {
  const data = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const u16 = at => data.getUint16(at, true);
  const u32 = at => data.getUint32(at, true);
  const u64 = at => Number(data.getBigUint64(at, true));
  function region(at, size) {
    if (at + size > bytes.length) throw new RangeError('Object region exceeds file size');
    return bytes.subarray(at, at + size);
  }
  function name(at, size) {
    const field = region(at, size);
    const end = field.indexOf(0);
    return decoder.decode(end < 0 ? field : field.subarray(0, end));
  }

  const sections = [];
  const symbols = [];
  let format, relocations = 0;
  if (u32(0) === 0x464c457f && u16(4) === 0x0102 && u16(16) === 1) {
    format = 'ELF64';
    const table = u64(40), stride = u16(58), count = u16(60);
    if (stride !== 64 || u16(62) >= count) throw new Error('Invalid ELF section table');
    region(table, stride * count);
    const names = table + stride * u16(62);
    function string(section, index) {
      const size = u64(section + 32);
      if (index >= size) throw new Error('Invalid ELF name');
      return name(u64(section + 24) + index, size - index);
    }
    for (let i = 1; i < count; ++i) {
      const h = table + stride * i;
      const type = u32(h + 4), offset = u64(h + 24), size = u64(h + 32);
      if (type !== 8) region(offset, size);
      sections.push({ name: string(names, u32(h)), offset: type === 8 ? null : offset,
        size, code: type === 1 && !!(u32(h + 8) & 4) });
      if (type === 4) relocations += size / 24;
      if (type === 2) {
        const strings = table + stride * u32(h + 40);
        for (let p = offset + 24; p < offset + size; p += 24) {
          symbols.push({ name: string(strings, u32(p)), section: u16(p + 6), value: u64(p + 8) });
        }
      }
    }
  } else if (u32(0) === 0xfeedfacf && u32(12) === 1) {
    format = 'Mach-O 64';
    let cmd = 32;
    for (let i = 0; i < u32(16); ++i) {
      const length = u32(cmd + 4);
      if (length < 8) throw new Error('Invalid Mach-O load command');
      region(cmd, length);
      if (u32(cmd) === 0x19) {
        for (let j = 0; j < u32(cmd + 64); ++j) {
          const h = cmd + 72 + 80 * j;
          const flags = u32(h + 64), size = u64(h + 40);
          const offset = (flags & 255) === 1 ? null : u32(h + 48);
          if (offset !== null) region(offset, size);
          sections.push({ name: name(h, 16), offset, size, code: !!(flags & 0x80000000) });
          relocations += u32(h + 60);
        }
      } else if (u32(cmd) === 2) {
        const start = u32(cmd + 8), strings = u32(cmd + 16), size = u32(cmd + 20);
        region(start, u32(cmd + 12) * 16);
        for (let j = 0; j < u32(cmd + 12); ++j) {
          const p = start + j * 16, index = u32(p);
          if (index >= size) throw new Error('Invalid Mach-O name');
          symbols.push({ name: name(strings + index, size - index), section: bytes[p + 5], value: u64(p + 8) });
        }
      }
      cmd += length;
    }
  } else {
    throw new Error('Unrecognized ncc object format');
  }
  const codeSize = sections.reduce((sum, s) => sum + (s.code ? s.size : 0), 0);
  return { format, sections, symbols, relocations, codeSize };
}

function dump(bytes, width) {
  const lines = [];
  const limit = Math.min(bytes.length, 16384);
  for (let i = 0; i < limit; i += width) {
    const row = bytes.subarray(i, i + width);
    lines.push(`${hex(i, 8)}  ${Array.from(row, b => hex(b, 2)).join(' ')}`);
  }
  if (bytes.length > limit) lines.push(`… ${bytes.length - limit} more bytes in download`);
  return lines.join('\n');
}

export function machineText(bytes, info, target) {
  const code = info.sections.filter(s => s.code && s.size);
  if (!code.length) return 'No machine code in this translation unit.';
  return code.map(s => `${s.name} · ${s.size} B\n` +
    dump(bytes.subarray(s.offset, s.offset + s.size), target.endsWith('aarch64') ? 4 : 8)).join('\n\n');
}

export function objectText(bytes, info) {
  const count = (n, label) => `${n} ${label}${n === 1 ? '' : 's'}`;
  const lines = [`${info.format} · relocatable · ${bytes.length} B`,
    `${count(info.symbols.length, 'symbol')} · ${count(info.relocations, 'relocation')}`,
    '', 'Offset      Bytes  Section'];
  for (const s of info.sections) {
    const offset = s.offset === null ? 'zero-fill' : hex(s.offset, 8);
    lines.push(`${offset.padEnd(9)}${String(s.size).padStart(8)}  ${s.name}`);
  }
  if (info.symbols.length) lines.push('', 'Value     Section   Symbol');
  for (const s of info.symbols) {
    const section = s.section ? info.sections[s.section - 1].name : 'UND';
    lines.push(`${hex(s.value, 8)}  ${section.padEnd(8)}  ${s.name}`);
  }
  return [...lines, '', 'File bytes', dump(bytes, 8)].join('\n');
}
