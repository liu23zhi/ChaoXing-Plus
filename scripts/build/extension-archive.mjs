import { crc32, deflateRawSync } from 'node:zlib';
import { readFileSync, readdirSync } from 'node:fs';
import { join } from 'node:path';

// Store relative UTF-8 names, no parent folder, extra attributes or local
// timestamps. The same ZIP can be inspected or uploaded without repacking.
export function extensionArchive(directory) {
  const files = [], headers = [];
  let offset = 0;
  function visit(folder, prefix) {
    for (const entry of readdirSync(folder, { withFileTypes: true }).sort((a, b) => a.name < b.name ? -1 : a.name > b.name ? 1 : 0)) {
      const path = join(folder, entry.name);
      if (entry.isDirectory()) { visit(path, prefix + entry.name + '/'); continue; }
      if (!entry.isFile()) throw new Error('Unexpected non-file in extension output');
      const name = Buffer.from(prefix + entry.name);
      const raw = readFileSync(path);
      const data = deflateRawSync(raw);
      const local = Buffer.alloc(30);
      local.writeUInt32LE(0x04034b50);
      local.writeUInt16LE(20, 4);
      local.writeUInt16LE(0x800, 6);
      local.writeUInt16LE(8, 8);
      local.writeUInt16LE(33, 12); // DOS epoch
      local.writeUInt32LE(crc32(raw), 14);
      local.writeUInt32LE(data.length, 18);
      local.writeUInt32LE(raw.length, 22);
      local.writeUInt16LE(name.length, 26);
      const header = Buffer.alloc(46);
      header.writeUInt32LE(0x02014b50);
      header.writeUInt16LE(20, 4);
      local.copy(header, 6, 4);
      header.writeUInt32LE(offset, 42);
      headers.push(header, name);
      files.push(local, name, data);
      offset += local.length + name.length + data.length;
    }
  }
  visit(directory, '');
  const table = Buffer.concat(headers);
  const end = Buffer.alloc(22);
  end.writeUInt32LE(0x06054b50);
  end.writeUInt16LE(headers.length / 2, 8);
  end.writeUInt16LE(headers.length / 2, 10);
  end.writeUInt32LE(table.length, 12);
  end.writeUInt32LE(offset, 16);
  return Buffer.concat([...files, table, end]);
}
