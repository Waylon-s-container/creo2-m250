import { createHash } from 'node:crypto';
import { open, unlink } from 'node:fs/promises';
import { pipeline } from 'node:stream/promises';
import { createDeflateRaw } from 'node:zlib';

const crcTable = Uint32Array.from({ length: 256 }, (_, index) => {
  let crc = index;
  for (let bit = 0; bit < 8; bit++) crc = (crc >>> 1) ^ ((crc & 1) ? 0xedb88320 : 0);
  return crc;
});

function words(...values) {
  const bytes = Buffer.alloc(values.length * 2);
  values.forEach((value, index) => bytes.writeUInt16LE(value, index * 2));
  return bytes;
}

function dwords(...values) {
  const bytes = Buffer.alloc(values.length * 4);
  values.forEach((value, index) => bytes.writeUInt32LE(value, index * 4));
  return bytes;
}

export async function writeZip(path, entries, onEntry) {
  const output = await open(path, 'wx');
  const names = new Set();
  const central = [];
  const now = new Date();
  const time = (now.getHours() << 11) | (now.getMinutes() << 5) | (now.getSeconds() >> 1);
  const date = ((now.getFullYear() - 1980) << 9) | ((now.getMonth() + 1) << 5) | now.getDate();
  const options = words(20, 0x0808, 8, time, date);
  let offset = 0;
  async function append(chunk) {
    offset += chunk.length;
    if (offset >= 0xffffffff) throw new Error('Archive exceeds the ZIP32 size limit.');
    await output.writeFile(chunk);
  }
  try {
    for await (const { name, data } of entries) {
      if (names.size >= 65534 || names.has(name.toLowerCase()) || Buffer.byteLength(name) > 65535 ||
          /[\\:\u0000-\u001f]/.test(name) || name.split('/').some(part => !part || part === '.' || part === '..')) {
        throw new Error('Invalid or duplicate ZIP entry.');
      }
      names.add(name.toLowerCase());
      const key = Buffer.from(name);
      const nameSize = words(key.length, 0);
      const start = offset;
      await append(Buffer.concat([dwords(0x04034b50), options, dwords(0, 0, 0), nameSize, key]));
      const dataStart = offset;
      const hash = onEntry && createHash('sha256');
      let crc = 0xffffffff;
      let bytes = 0;
      const source = typeof data === 'string' || Buffer.isBuffer(data) ? [Buffer.from(data)] : data;
      await pipeline(source, async function* (stream) {
        for await (const chunk of stream) {
          bytes += chunk.length;
          if (bytes >= 0xffffffff) throw new Error('Entry exceeds the ZIP32 size limit.');
          hash?.update(chunk);
          for (let index = 0; index < chunk.length; index++) crc = (crc >>> 8) ^ crcTable[(crc ^ chunk[index]) & 255];
          yield chunk;
        }
      }, createDeflateRaw(), async stream => {
        for await (const chunk of stream) await append(chunk);
      });
      const sizes = dwords((crc ^ 0xffffffff) >>> 0, offset - dataStart, bytes);
      await append(Buffer.concat([dwords(0x08074b50), sizes]));
      central.push(Buffer.concat([dwords(0x02014b50), words(20), options, sizes, nameSize,
        words(0, 0, 0), dwords(0, start), key]));
      if (onEntry) onEntry({ name, bytes, sha256: hash.digest('hex') });
    }
    const start = offset;
    await append(Buffer.concat(central));
    await append(Buffer.concat([dwords(0x06054b50), words(0, 0, central.length, central.length),
      dwords(offset - start, start), words(0)]));
    await output.close();
  } catch (error) {
    await output.close().catch(() => {});
    await unlink(path).catch(() => {});
    throw error;
  }
}
