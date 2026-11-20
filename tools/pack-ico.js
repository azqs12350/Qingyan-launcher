'use strict';

const fs = require('node:fs');
const path = require('node:path');

const sizesDir = process.argv[2];
const outFile = process.argv[3];
if (!sizesDir || !outFile) {
  console.error('usage: node pack-ico.js <sizesDir> <out.ico>');
  process.exit(1);
}

const sizes = [256, 128, 64, 48, 32, 24, 16];
const images = sizes
  .map((size) => ({ size, file: path.join(sizesDir, `icon-${size}.png`) }))
  .filter((entry) => fs.existsSync(entry.file));

if (!images.length) throw new Error('no source pngs found');

const header = Buffer.alloc(6);
header.writeUInt16LE(0, 0);
header.writeUInt16LE(1, 2);
header.writeUInt16LE(images.length, 4);

const directory = Buffer.alloc(16 * images.length);
let offset = 6 + directory.length;
const payloads = [];

images.forEach((image, index) => {
  const data = fs.readFileSync(image.file);
  const entry = index * 16;
  directory[entry] = image.size >= 256 ? 0 : image.size;
  directory[entry + 1] = image.size >= 256 ? 0 : image.size;
  directory[entry + 2] = 0;
  directory[entry + 3] = 0;
  directory.writeUInt16LE(1, entry + 4);
  directory.writeUInt16LE(32, entry + 6);
  directory.writeUInt32LE(data.length, entry + 8);
  directory.writeUInt32LE(offset, entry + 12);
  offset += data.length;
  payloads.push(data);
});

fs.writeFileSync(outFile, Buffer.concat([header, directory, ...payloads]));
console.log(`wrote ${outFile} (${images.map((image) => image.size).join(', ')})`);
