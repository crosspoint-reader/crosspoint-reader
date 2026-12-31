const {test} = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

// The optimizer is a browser script. Load its top-level declarations into a vm
// context; no DOMParser exists here, so the regex fallback path runs.
const source = fs.readFileSync(path.join(__dirname, '../src/network/html/js/epub-optimizer.js'), 'utf8');
const {addOriginalDocumentHashMetadata, md5Hex, calculateKoreaderDocumentId} = vm.runInNewContext(
  `${source}\n({addOriginalDocumentHashMetadata, md5Hex, calculateKoreaderDocumentId});`, {});
const crypto = require('node:crypto');

const NAME = 'crosspoint:original-koreader-document-id';
const FIRST = '0123456789abcdef0123456789abcdef';
const SECOND = 'fedcba9876543210fedcba9876543210';
const opf = meta => `<package><metadata xmlns:dc="http://purl.org/dc/elements/1.1/">${meta}</metadata></package>`;

test('adds the ID to an EPUB that has none', () => {
  const result = addOriginalDocumentHashMetadata(opf(''), FIRST);
  assert.equal(result.fixed, true);
  assert.match(result.o, new RegExp(`name="${NAME}" content="${FIRST}"`));
});

test('keeps a valid ID that is already stored (EPUB optimized twice)', () => {
  const stored = opf(`<meta name="${NAME}" content="${FIRST}"/>`);
  const result = addOriginalDocumentHashMetadata(stored, SECOND);
  assert.equal(result.fixed, false);
  assert.equal(result.o, stored);
});

test('replaces a stored value that is not a valid ID', () => {
  const result = addOriginalDocumentHashMetadata(opf(`<meta name="${NAME}" content="garbage"/>`), SECOND);
  assert.equal(result.fixed, true);
  assert.match(result.o, new RegExp(`content="${SECOND}"`));
});

test('ignores an ID element outside <metadata>', () => {
  const stray = `<package><metadata></metadata><manifest><meta name="${NAME}" content="${FIRST}"/></manifest></package>`;
  const result = addOriginalDocumentHashMetadata(stray, SECOND);
  assert.equal(result.fixed, true);
  assert.match(result.o, new RegExp(`<meta name="${NAME}" content="${SECOND}"/>\\s*</metadata>`));
});

test('keeps a stored ID when the meta has spaces around "="', () => {
  const stored = opf(`<meta name = "${NAME}" content = "${FIRST}"/>`);
  const result = addOriginalDocumentHashMetadata(stored, SECOND);
  assert.equal(result.fixed, false);
  assert.equal(result.o, stored);
});

test('ignores an ID element inside an XML comment', () => {
  const commented = opf(`<!-- <meta name="${NAME}" content="${FIRST}"/> -->`);
  const result = addOriginalDocumentHashMetadata(commented, SECOND);
  assert.equal(result.fixed, true);
  assert.match(result.o, new RegExp(`<meta name="${NAME}" content="${SECOND}"/>\\s*</metadata>`));
});

test('does not treat an upper-case meta name as a stored ID (the firmware ignores it)', () => {
  const upper = opf(`<meta name="${NAME.toUpperCase()}" content="${FIRST}"/>`);
  const result = addOriginalDocumentHashMetadata(upper, SECOND);
  assert.equal(result.fixed, true);
  assert.match(result.o, new RegExp(`name="${NAME}" content="${SECOND}"`));
});

test('keeps a stored ID that sits next to an unrelated comment', () => {
  const stored = opf(`<!-- made by a tool --><meta name="${NAME}" content="${FIRST}"/>`);
  const result = addOriginalDocumentHashMetadata(stored, SECOND);
  assert.equal(result.fixed, false);
  assert.equal(result.o, stored);
});

test('does not read "$" in the metadata as a replacement pattern', () => {
  const stored = opf(`<dc:title>Making $$$</dc:title><meta name="${NAME}" content="garbage"/>`);
  const result = addOriginalDocumentHashMetadata(stored, SECOND);
  assert.match(result.o, /Making \$\$\$</);
});

test('md5Hex matches the MD5 of Node for every padding boundary', () => {
  for (const length of [0, 1, 3, 55, 56, 63, 64, 65, 119, 120, 1000, 12288]) {
    const bytes = Uint8Array.from({length}, (_, i) => (i * 7 + 3) & 0xff);
    assert.equal(md5Hex(bytes), crypto.createHash('md5').update(bytes).digest('hex'), `length ${length}`);
  }
});

// A File stand-in: only size and slice().arrayBuffer() are used.
const fileOf = bytes => ({size: bytes.length, slice: (a, b) => ({arrayBuffer: async () => bytes.slice(a, b).buffer})});

test('document ID of a repo EPUB equals the ID the firmware computed on a device', async () => {
  const bytes = new Uint8Array(fs.readFileSync(path.join(__dirname, 'epubs/test_br_section_break.epub')));
  assert.equal(await calculateKoreaderDocumentId(fileOf(bytes)), 'd4f99a48af27e0763797bc9285174c0d');
});

test('document ID samples later offsets of a file larger than 1 MiB', async () => {
  const bytes = Uint8Array.from({length: 5 * 1024 * 1024 + 123}, (_, i) => (i * 31 + (i >> 10)) & 0xff);
  const offsets = [0, 1024, 4096, 16384, 65536, 262144, 1048576, 4194304];
  const sampled = Buffer.concat(offsets.map(o => Buffer.from(bytes.slice(o, o + 1024))));
  assert.equal(await calculateKoreaderDocumentId(fileOf(bytes)), crypto.createHash('md5').update(sampled).digest('hex'));
});
