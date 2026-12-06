#!/usr/bin/env node
// dot-art-gen: turns a local image into an ass dot grid.
//
// It runs the converter the browser runs (webui/dot-art.js), so what it prints
// is what the start page would draw. Nothing is fetched and nothing is
// installed: a PNG is decoded here with zlib, and any other format (JPEG,
// WebP, GIF, SVG, HEIC, TIFF) is first turned into a PNG by macOS's `sips`.
//
//   node scripts/dot-art-gen.mjs photo.jpg --format svg --out preview.svg
//   node scripts/dot-art-gen.mjs mark.svg --fit contain --aspect 16:10 --format js --name MARK
//   node scripts/dot-art-gen.mjs --demo --look stipple
//
// An SVG is rasterized at its own width and height, so give it a few hundred
// pixels of each.

import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { basename, extname, join } from 'node:path';
import { inflateSync } from 'node:zlib';

import {
  DOT_DENSITIES,
  DOT_LOOKS,
  demoScenePixels,
  dotGridFromPixels,
  eachGridDot,
  sanitizeDotGrid,
} from '../webui/dot-art.js';

const USAGE = `Usage: node scripts/dot-art-gen.mjs <image> [options]
       node scripts/dot-art-gen.mjs --demo [options]

  --look <name>       ${DOT_LOOKS.join(' | ')} (default halftone)
  --density <name>    ${Object.keys(DOT_DENSITIES).join(' | ')} (default balanced)
  --cols <n>          columns, instead of a density
  --aspect <w:h>      the grid's shape (default: the image's own)
  --fit <mode>        cover | contain (default cover)
  --contrast <0-100>  50 is neutral
  --invert            draw the negative
  --cutout <yes|no>   treat the image as a shape on a clear ground
                      (default: yes when it has transparent parts)
  --format <name>     json | js | svg (default json)
  --name <NAME>       the constant's name, for --format js
  --ink <#rrggbb>     preview ink (default #000000)
  --ground <#rrggbb>  preview ground (default #ffffff)
  --shape <name>      round | square, for the preview (default round)
  --width <px>        preview width (default 1440)
  --out <file>        write there instead of printing
  --demo              convert a built-in test scene instead of a file`;

const fail = (message) => {
  process.stderr.write(`dot-art-gen: ${message}\n`);
  process.exit(1);
};

// ---- Arguments ------------------------------------------------------------------
const VALUE_FLAGS = new Set([
  'look', 'density', 'cols', 'aspect', 'fit', 'contrast', 'cutout', 'format', 'name', 'ink', 'ground', 'shape',
  'width', 'out',
]);
const args = { format: 'json', ink: '#000000', ground: '#ffffff', shape: 'round', width: '1440' };
let input = null;
const argv = process.argv.slice(2);
for (let i = 0; i < argv.length; i++) {
  const a = argv[i];
  if (a === '--help' || a === '-h') {
    process.stdout.write(USAGE + '\n');
    process.exit(0);
  } else if (a === '--demo' || a === '--invert') {
    args[a.slice(2)] = true;
  } else if (a.startsWith('--') && VALUE_FLAGS.has(a.slice(2))) {
    if (i + 1 >= argv.length) fail(`${a} needs a value`);
    args[a.slice(2)] = argv[++i];
  } else if (a.startsWith('--')) {
    fail(`unknown option ${a}\n\n${USAGE}`);
  } else if (input === null) {
    input = a;
  } else {
    fail('one image at a time');
  }
}
if (!input && !args.demo) fail(`no image given\n\n${USAGE}`);

const isHex = (v) => /^#[0-9a-f]{6}$/i.test(v);
const oneOf = (name, list) => {
  if (args[name] !== undefined && !list.includes(args[name])) fail(`--${name} is one of: ${list.join(', ')}`);
};
oneOf('look', DOT_LOOKS);
oneOf('density', Object.keys(DOT_DENSITIES));
oneOf('fit', ['cover', 'contain']);
oneOf('format', ['json', 'js', 'svg']);
oneOf('shape', ['round', 'square']);
oneOf('cutout', ['yes', 'no']);
if (!isHex(args.ink) || !isHex(args.ground)) fail('--ink and --ground are #rrggbb');

const options = { look: args.look, density: args.density, fit: args.fit, invert: args.invert === true };
if (args.cols !== undefined) {
  options.cols = Number(args.cols);
  if (!Number.isInteger(options.cols)) fail('--cols is a whole number');
}
if (args.contrast !== undefined) {
  options.contrast = Number(args.contrast);
  if (!(options.contrast >= 0 && options.contrast <= 100)) fail('--contrast is 0 to 100');
}
if (args.aspect !== undefined) {
  const [w, h = '1'] = String(args.aspect).split(':');
  options.aspect = Number(w) / Number(h);
  if (!(options.aspect > 0) || !Number.isFinite(options.aspect)) fail('--aspect is like 16:10 or 1.6');
}
if (args.cutout !== undefined) options.cutout = args.cutout === 'yes';
const previewWidth = Number(args.width);
if (!(previewWidth >= 64 && previewWidth <= 8192)) fail('--width is 64 to 8192');

// ---- PNG ------------------------------------------------------------------------
// 8 and 16 bit, every color type, not interlaced. Anything else goes to sips.
function decodePng(buf) {
  const SIGNATURE = [137, 80, 78, 71, 13, 10, 26, 10];
  if (buf.length < 8 || SIGNATURE.some((b, i) => buf[i] !== b)) throw new Error('not a PNG');
  let width = 0;
  let height = 0;
  let depth = 0;
  let type = 0;
  let palette = null;
  let paletteAlpha = null;
  const idat = [];
  for (let at = 8; at + 12 <= buf.length; ) {
    const length = buf.readUInt32BE(at);
    const name = buf.toString('latin1', at + 4, at + 8);
    const body = buf.subarray(at + 8, at + 8 + length);
    if (name === 'IHDR') {
      width = body.readUInt32BE(0);
      height = body.readUInt32BE(4);
      depth = body[8];
      type = body[9];
      if (body[12] !== 0) throw new Error('interlaced');
    } else if (name === 'PLTE') palette = body;
    else if (name === 'tRNS') paletteAlpha = body;
    else if (name === 'IDAT') idat.push(body);
    else if (name === 'IEND') break;
    at += 12 + length;
  }
  const channels = { 0: 1, 2: 3, 3: 1, 4: 2, 6: 4 }[type];
  if (!channels || (depth !== 8 && depth !== 16) || (type === 3 && (depth !== 8 || !palette))) {
    throw new Error('unsupported PNG layout');
  }
  if (!(width > 0 && height > 0) || width * height > 64e6) throw new Error('unsupported PNG size');
  const bytes = depth / 8;
  const bpp = channels * bytes;
  const stride = width * bpp;
  const raw = inflateSync(Buffer.concat(idat));
  if (raw.length < (stride + 1) * height) throw new Error('truncated PNG');
  const out = new Uint8ClampedArray(width * height * 4);
  let prev = new Uint8Array(stride);
  let line = new Uint8Array(stride);
  for (let y = 0; y < height; y++) {
    const filter = raw[y * (stride + 1)];
    const src = y * (stride + 1) + 1;
    for (let i = 0; i < stride; i++) {
      const a = i >= bpp ? line[i - bpp] : 0;
      const b = prev[i];
      const c = i >= bpp ? prev[i - bpp] : 0;
      let predicted = 0;
      if (filter === 1) predicted = a;
      else if (filter === 2) predicted = b;
      else if (filter === 3) predicted = (a + b) >> 1;
      else if (filter === 4) {
        const p = a + b - c;
        const pa = Math.abs(p - a);
        const pb = Math.abs(p - b);
        const pc = Math.abs(p - c);
        predicted = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
      }
      line[i] = (raw[src + i] + predicted) & 255;
    }
    for (let x = 0; x < width; x++) {
      const s = x * bpp; // the high byte of each sample
      const o = (y * width + x) * 4;
      if (type === 3) {
        const index = line[s];
        out[o] = palette[index * 3];
        out[o + 1] = palette[index * 3 + 1];
        out[o + 2] = palette[index * 3 + 2];
        out[o + 3] = paletteAlpha && index < paletteAlpha.length ? paletteAlpha[index] : 255;
      } else if (type === 0 || type === 4) {
        out[o] = out[o + 1] = out[o + 2] = line[s];
        out[o + 3] = type === 4 ? line[s + bytes] : 255;
      } else {
        out[o] = line[s];
        out[o + 1] = line[s + bytes];
        out[o + 2] = line[s + 2 * bytes];
        out[o + 3] = type === 6 ? line[s + 3 * bytes] : 255;
      }
    }
    [prev, line] = [line, prev];
  }
  return { data: out, width, height };
}

// Any image macOS can read, as a PNG in a folder of its own.
function viaSips(file) {
  const dir = mkdtempSync(join(tmpdir(), 'dot-art-gen-'));
  try {
    const png = join(dir, 'image.png');
    try {
      execFileSync('/usr/bin/sips', ['-s', 'format', 'png', file, '--out', png], { stdio: 'ignore' });
    } catch {
      throw new Error(`${basename(file)} is not a PNG, and sips (macOS) could not convert it`);
    }
    return decodePng(readFileSync(png));
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
}

function loadPixels(file) {
  if (extname(file).toLowerCase() === '.png') {
    try {
      return decodePng(readFileSync(file));
    } catch (err) {
      if (err.code === 'ENOENT') throw err;
      // An interlaced or low bit depth PNG: sips writes one this reads.
    }
  }
  return viaSips(file);
}

// ---- Output ---------------------------------------------------------------------
const luminance = (hex) => {
  const lin = (i) => {
    const c = parseInt(hex.slice(i, i + 2), 16) / 255;
    return c <= 0.04045 ? c / 12.92 : ((c + 0.055) / 1.055) ** 2.4;
  };
  return 0.2126 * lin(1) + 0.7152 * lin(3) + 0.0722 * lin(5);
};

function previewSvg(grid) {
  const rise = grid.look === 'halftone' ? Math.sqrt(3) / 2 : 1;
  const w = previewWidth;
  const h = Math.round((w * grid.rows * rise) / grid.cols);
  const n = (v) => String(Math.round(v * 100) / 100);
  const dots = [];
  eachGridDot(grid, w, h, luminance(args.ink) > luminance(args.ground), (x, y, r) => {
    dots.push(
      args.shape === 'square'
        ? `<rect x="${n(x - r * 0.88)}" y="${n(y - r * 0.88)}" width="${n(r * 1.76)}" height="${n(r * 1.76)}"/>`
        : `<circle cx="${n(x)}" cy="${n(y)}" r="${n(r)}"/>`,
    );
  });
  return (
    `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 ${w} ${h}" width="${w}" height="${h}">\n` +
    `<rect width="${w}" height="${h}" fill="${args.ground}"/>\n` +
    `<g fill="${args.ink}">\n${dots.join('\n')}\n</g>\n</svg>\n`
  );
}

function presetJs(grid, from) {
  const name = /^[A-Za-z_$][\w$]*$/.test(args.name || '') ? args.name : 'DOT_GRID';
  const fields = [`cols: ${grid.cols}`, `rows: ${grid.rows}`, `look: '${grid.look}'`, `contrast: ${grid.contrast}`];
  if (grid.invert) fields.push('invert: true');
  if (grid.cutout) fields.push('cutout: true');
  return (
    `// ${grid.cols} x ${grid.rows} ${grid.look}, from ${from} (scripts/dot-art-gen.mjs).\n` +
    `export const ${name} = Object.freeze({\n  ${fields.join(',\n  ')},\n  data:\n    '${grid.data}',\n});\n`
  );
}

// ---- Run ------------------------------------------------------------------------
let pixels;
try {
  pixels = args.demo ? { data: demoScenePixels(640, 400), width: 640, height: 400 } : loadPixels(input);
} catch (err) {
  fail(err.code === 'ENOENT' ? `no such file: ${input}` : err.message);
}
const grid = sanitizeDotGrid(dotGridFromPixels(pixels.data, pixels.width, pixels.height, options));
if (!grid) fail('the converter returned a grid outside the limits');

const from = args.demo ? 'the demo scene' : basename(input);
const text =
  args.format === 'svg' ? previewSvg(grid) : args.format === 'js' ? presetJs(grid, from) : JSON.stringify(grid) + '\n';
if (args.out) {
  writeFileSync(args.out, text);
  process.stderr.write(`dot-art-gen: ${grid.cols} x ${grid.rows} ${grid.look} -> ${args.out}\n`);
} else {
  process.stdout.write(text);
}
