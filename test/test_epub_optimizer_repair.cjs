'use strict';

// Regression tests for EPUB Optimizer malformed-XHTML repair (no npm dependencies).
// Run: node --test test/test_epub_optimizer_repair.cjs
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const {spawn} = require('node:child_process');
const test = require('node:test');
const vm = require('node:vm');

const root = path.resolve(__dirname, '..');
const optimizerSource = fs.readFileSync(
  path.join(root, 'src/network/html/js/epub-optimizer.js'),
  'utf8'
);
const wait = ms => new Promise(resolve => setTimeout(resolve, ms));

function loadOptimizerHelpers() {
  const context = {console, TextEncoder, TextDecoder};
  vm.createContext(context);
  vm.runInContext(optimizerSource, context, {filename: 'epub-optimizer.js'});
  return context;
}

function findBrowser() {
  return [
    process.env.WEBUI_TEST_BROWSER,
    '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
    '/Applications/Chromium.app/Contents/MacOS/Chromium',
    '/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge',
    'C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe',
    'C:\\Program Files\\Microsoft\\Edge\\Application\\msedge.exe',
    'C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe',
    '/usr/bin/chromium', '/usr/bin/chromium-browser',
    '/usr/bin/google-chrome', '/usr/bin/microsoft-edge'
  ].find(candidate => candidate && fs.existsSync(candidate));
}

class CDP {
  constructor(socket) {
    this.socket = socket;
    this.id = 0;
    this.pending = new Map();
    socket.addEventListener('message', event => {
      const data = JSON.parse(event.data);
      if (!data.id || !this.pending.has(data.id)) return;
      const {resolve, reject} = this.pending.get(data.id);
      this.pending.delete(data.id);
      if (data.error) reject(new Error(JSON.stringify(data.error)));
      else resolve(data.result);
    });
  }
  send(method, params = {}) {
    const id = ++this.id;
    return new Promise((resolve, reject) => {
      this.pending.set(id, {resolve, reject});
      this.socket.send(JSON.stringify({id, method, params}));
    });
  }
  async evaluate(expression) {
    const data = await this.send('Runtime.evaluate', {
      expression, returnByValue: true, awaitPromise: true
    });
    if (data.exceptionDetails) throw new Error(JSON.stringify(data.exceptionDetails));
    return data.result.value;
  }
  close() { this.socket.close(); }
}

async function connectCdp(port) {
  const response = await fetch('http://127.0.0.1:' + port + '/json/list');
  const targets = await response.json();
  const target = targets.find(item => item.type === 'page');
  assert.ok(target, 'browser page target missing');
  const socket = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((resolve, reject) => {
    socket.addEventListener('open', resolve, {once: true});
    socket.addEventListener('error', reject, {once: true});
  });
  return new CDP(socket);
}

test('prepareXhtmlForHtmlParser expands non-void self-closing tags and preserves void tags', () => {
  const {prepareXhtmlForHtmlParser} = loadOptimizerHelpers();

  assert.equal(
    prepareXhtmlForHtmlParser('<?xml version="1.0" encoding="utf-8"?>\n<head><title/><style type="text/css"/><meta charset="utf-8"/></head><body><a id="p1"/><div class="s" /><br/><img src="a.jpg"/></body>'),
    '<head><title></title><style type="text/css"></style><meta charset="utf-8"/></head><body><a id="p1"></a><div class="s"></div><br/><img src="a.jpg"/></body>'
  );

  // Quoted ">" or "/>" and unquoted trailing "/" in URLs must not be treated as self-closing
  assert.equal(
    prepareXhtmlForHtmlParser('<div title="a /> b">ok</div><a href=https://example.com/>link</a>'),
    '<div title="a /> b">ok</div><a href=https://example.com/>link</a>'
  );

  // Tags inside raw-text <script>/<style> bodies must not be rewritten
  assert.equal(
    prepareXhtmlForHtmlParser('<script>const s = "<div/>";</script><style>/* <span/> */</style>'),
    '<script>const s = "<div/>";</script><style>/* <span/> */</style>'
  );
});

test('prepareXhtmlForHtmlParser preserves CDATA and declines lossy constructs', () => {
  const {prepareXhtmlForHtmlParser} = loadOptimizerHelpers();

  assert.equal(
    prepareXhtmlForHtmlParser('<p><![CDATA[Important <passage> & more]]></p>'),
    '<p>Important &lt;passage&gt; &amp; more</p>'
  );
  assert.equal(
    prepareXhtmlForHtmlParser('<title><![CDATA[A </title> & B]]></title>'),
    '<title>A &lt;/title&gt; &amp; B</title>'
  );
  assert.equal(
    prepareXhtmlForHtmlParser('<style>/*<![CDATA[*/ p > span { color: red; } /*]]>*/</style>'),
    '<style>/**/ p > span { color: red; } /**/</style>'
  );

  // Constructs HTML5 cannot parse losslessly must return null
  assert.equal(prepareXhtmlForHtmlParser('<p><![CDATA[unclosed</p>'), null);
  assert.equal(prepareXhtmlForHtmlParser('<style><![CDATA[</style>]]></style>'), null);
  assert.equal(prepareXhtmlForHtmlParser('<head><title>unclosed</head><body><p>text</p></body>'), null);
  assert.equal(prepareXhtmlForHtmlParser('<head><style>p{}</head><body><p>text</p></body>'), null);
  assert.equal(prepareXhtmlForHtmlParser('<!-- unclosed comment<p>text</p>'), null);
  assert.equal(prepareXhtmlForHtmlParser('<!DOCTYPE html [<!ENTITY x "y">]><html><body><p>&x;</p></body></html>'), null);
  assert.equal(prepareXhtmlForHtmlParser('<body><plaintext><p>text</p></body>'), null);
});

test('repairMalformedXhtml preserves chapter content across real browser DOMParser + XMLSerializer', {
  timeout: 25000
}, async t => {
  const browser = findBrowser();
  if (!browser) {
    t.skip('Chrome/Edge unavailable; use WEBUI_TEST_BROWSER');
    return;
  }

  const profile = fs.mkdtempSync(path.join(os.tmpdir(), 'crosspoint-epub-repair-'));
  const child = spawn(browser, [
    '--headless=new', '--disable-gpu', '--no-first-run',
    '--no-default-browser-check', '--disable-extensions',
    '--remote-debugging-port=0', '--user-data-dir=' + profile, 'about:blank'
  ], {stdio: 'ignore', windowsHide: true});

  let cdp;
  try {
    let port;
    for (let i = 0; i < 100; i++) {
      try {
        const activePort = fs.readFileSync(path.join(profile, 'DevToolsActivePort'), 'utf8');
        port = Number(activePort.split(/\r?\n/)[0]);
        if (port > 0) break;
      } catch {}
      await wait(100);
    }
    assert.ok(port > 0, 'headless browser DevToolsActivePort not ready');

    cdp = await connectCdp(port);
    await cdp.evaluate(optimizerSource);

    const results = await cdp.evaluate(`(() => {
      const parser = new DOMParser();
      const run = (xhtml) => {
        const stripped = stripComments(xhtml).text;
        const initial = parser.parseFromString(stripped, 'application/xhtml+xml');
        const hadError = Boolean(initial.querySelector('parsererror'));
        const res = repairMalformedXhtml(stripped, xhtml, parser);
        if (!res) return {hadError, repaired: false};
        const body = res.doc.querySelector('body');
        const title = res.doc.querySelector('title');
        const style = res.doc.querySelector('style');
        return {
          hadError,
          repaired: true,
          text: res.text,
          bodyText: body ? body.textContent.replace(/\\s+/g, ' ').trim() : null,
          titleText: title ? title.textContent : null,
          styleText: style ? style.textContent : null,
          imgCount: res.doc.querySelectorAll('img').length,
          pTexts: Array.from(res.doc.querySelectorAll('p')).map(p => p.textContent),
          scriptCount: res.doc.querySelectorAll('script').length,
          anchorText: res.doc.querySelector('a#ch1')?.textContent ?? null,
          spacerText: res.doc.querySelector('div.spacer')?.textContent ?? null,
          pTitleAttr: res.doc.querySelector('p')?.getAttribute('title') ?? null,
          svgImageHref: res.doc.querySelector('image')?.getAttribute('xlink:href') ?? null,
          hasXmlDecl: /^\\s*<\\?xml\\b/.test(res.text),
          epubType: res.doc.querySelector('section')?.getAttribute('epub:type') || null
        };
      };
      return {
        missingDiv: run('<?xml version="1.0" encoding="utf-8"?><html xmlns="http://www.w3.org/1999/xhtml"><head><title>Copyright</title></head><body><div class="calibre3"><p>Copyright 2026</p></body></html>'),
        selfClosingTitle: run('<?xml version="1.0" encoding="utf-8"?><html xmlns="http://www.w3.org/1999/xhtml"><head><title/></head><body><p>A & B</p></body></html>'),
        uppercaseSelfClosingTitle: run('<html xmlns="http://www.w3.org/1999/xhtml"><head><TITLE/><STYLE/></head><body><p>A & B</p></body></html>'),
        selfClosingStyleAndAnchor: run('<html xmlns="http://www.w3.org/1999/xhtml"><head><style type="text/css"/><script src="a.js"/></head><body><a id="ch1"/><div class="spacer" /><textarea/><iframe src="x.html"/><p>First & second</p><p>Third</p></body></html>'),
        cdataInBody: run('<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Ch1</title></head><body><p><![CDATA[Important passage: 1 < 2 & 3 > 0 </p><script>]]></p><p>A & B</p></body></html>'),
        cdataInTitleAndStyle: run('<html xmlns="http://www.w3.org/1999/xhtml"><head><title><![CDATA[Book & Guide]]></title><style>/*<![CDATA[*/ p > span { color: red; } /*]]>*/</style></head><body><p>Body & text</p></body></html>'),
        xhtml11Doctype: run('<?xml version="1.0" encoding="utf-8"?><!DOCTYPE html PUBLIC "-//W3C//DTD XHTML 1.1//EN" "http://www.w3.org/TR/xhtml11/DTD/xhtml11.dtd"><html xmlns="http://www.w3.org/1999/xhtml"><head><title/></head><body><div><p>Hello & world</p></body></html>'),
        quotedSlashAttr: run('<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Q</title></head><body><p title="a /> b > c">Keep & text</p></body></html>'),
        svgWithImage: run('<html xmlns="http://www.w3.org/1999/xhtml" xmlns:xlink="http://www.w3.org/1999/xlink"><head><title/></head><body><svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 600 800"><image width="600" height="800" xlink:href="cover.jpg"/></svg><p>Caption & note</p></body></html>'),
        unclosedBrAndEntities: run('<html xmlns="http://www.w3.org/1999/xhtml"><head><title>T</title></head><body><p>Line 1<br>Line 2&nbsp;&mdash;&nbsp;end</p></body></html>'),
        malformedWithImg: run('<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Img</title></head><body><div><img src="pic.jpg" width="100" height="200"><p>A & B</p></body></html>'),
        epubNamespace: run('<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"><head><title>Ns</title></head><body><section epub:type="chapter"><p>A & B</p></section></body></html>'),
        undeclaredPrefix: run('<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Bad</title></head><body><p foo:bar="1">A & B</p></body></html>'),
        unclosedTitle: run('<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Oops</head><body><p>A & B</p></body></html>'),
        unclosedStyle: run('<html xmlns="http://www.w3.org/1999/xhtml"><head><style>p{color:red}</head><body><p>A & B</p></body></html>'),
        unclosedCdata: run('<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Bad</title></head><body><p><![CDATA[Important</p></body></html>'),
        internalDtdSubset: run('<!DOCTYPE html [<!ENTITY copy "Copyright">]><html xmlns="http://www.w3.org/1999/xhtml"><head><title>DTD</title></head><body><p>&copy; & more</p></body></html>'),
        plaintextTag: run('<html xmlns="http://www.w3.org/1999/xhtml"><head><title>P</title></head><body><plaintext><p>A & B</p></body></html>')
      };
    })()`);

    // 1. Missing </div> before </body>
    assert.equal(results.missingDiv.hadError, true);
    assert.equal(results.missingDiv.repaired, true);
    assert.equal(results.missingDiv.hasXmlDecl, true);
    assert.equal(results.missingDiv.bodyText, 'Copyright 2026');

    // 2. Self-closing <title/> (and uppercase <TITLE/><STYLE/>) with bare & must NOT empty <body>
    assert.equal(results.selfClosingTitle.hadError, true);
    assert.equal(results.selfClosingTitle.repaired, true);
    assert.equal(results.selfClosingTitle.bodyText, 'A & B');
    assert.equal(results.selfClosingTitle.titleText, '');
    assert.equal(results.uppercaseSelfClosingTitle.repaired, true);
    assert.equal(results.uppercaseSelfClosingTitle.bodyText, 'A & B');

    // 3. Self-closing <style/>, <script/>, <a/>, <div/>, <textarea/>, <iframe/> must not swallow siblings
    assert.equal(results.selfClosingStyleAndAnchor.hadError, true);
    assert.equal(results.selfClosingStyleAndAnchor.repaired, true);
    assert.deepEqual(results.selfClosingStyleAndAnchor.pTexts, ['First & second', 'Third']);
    assert.equal(results.selfClosingStyleAndAnchor.anchorText, '');
    assert.equal(results.selfClosingStyleAndAnchor.spacerText, '');

    // 4. CDATA passage with bare & elsewhere must remain readable text (not a comment or tags)
    assert.equal(results.cdataInBody.hadError, true);
    assert.equal(results.cdataInBody.repaired, true);
    assert.deepEqual(results.cdataInBody.pTexts, ['Important passage: 1 < 2 & 3 > 0 </p><script>', 'A & B']);
    assert.equal(results.cdataInBody.scriptCount, 0);
    assert.equal(results.cdataInBody.text.includes('<!--[CDATA['), false);

    // 5. CDATA inside <title> and <style> must stay intact
    assert.equal(results.cdataInTitleAndStyle.hadError, true);
    assert.equal(results.cdataInTitleAndStyle.repaired, true);
    assert.equal(results.cdataInTitleAndStyle.titleText, 'Book & Guide');
    assert.ok(results.cdataInTitleAndStyle.styleText.includes('p > span'));
    assert.equal(results.cdataInTitleAndStyle.bodyText, 'Body & text');

    // 6. Standard XHTML 1.1 DOCTYPE + quoted "/>" / ">" attributes + SVG <image/>
    assert.equal(results.xhtml11Doctype.repaired, true);
    assert.equal(results.xhtml11Doctype.bodyText, 'Hello & world');
    assert.equal(results.quotedSlashAttr.repaired, true);
    assert.equal(results.quotedSlashAttr.pTitleAttr, 'a /> b > c');
    assert.equal(results.quotedSlashAttr.bodyText, 'Keep & text');
    assert.equal(results.svgWithImage.repaired, true);
    assert.equal(results.svgWithImage.svgImageHref, 'cover.jpg');
    assert.equal(results.svgWithImage.bodyText, 'Caption & note');

    // 7. Unclosed <br> and HTML named entities
    assert.equal(results.unclosedBrAndEntities.hadError, true);
    assert.equal(results.unclosedBrAndEntities.repaired, true);
    assert.equal(results.unclosedBrAndEntities.bodyText, 'Line 1Line 2 — end');

    // 8. Malformed XHTML containing <img> keeps <img> accessible for DOM image pass
    assert.equal(results.malformedWithImg.hadError, true);
    assert.equal(results.malformedWithImg.repaired, true);
    assert.equal(results.malformedWithImg.imgCount, 1);
    assert.equal(results.malformedWithImg.bodyText, 'A & B');

    // 9. Declared xmlns:epub and epub:type preserved
    assert.equal(results.epubNamespace.hadError, true);
    assert.equal(results.epubNamespace.repaired, true);
    assert.equal(results.epubNamespace.epubType, 'chapter');
    assert.equal(results.epubNamespace.bodyText, 'A & B');

    // 10. Lossy or invalid XML cases must safely decline repair (return null)
    assert.equal(results.undeclaredPrefix.repaired, false);
    assert.equal(results.unclosedTitle.repaired, false);
    assert.equal(results.unclosedStyle.repaired, false);
    assert.equal(results.unclosedCdata.repaired, false);
    assert.equal(results.internalDtdSubset.repaired, false);
    assert.equal(results.plaintextTag.repaired, false);
  } finally {
    if (cdp) cdp.close();
    child.kill();
    await new Promise(resolve => {
      child.once('exit', resolve);
      setTimeout(resolve, 1000).unref();
    });
    try { fs.rmSync(profile, {recursive: true, force: true, maxRetries: 5, retryDelay: 50}); } catch {}
  }
});
