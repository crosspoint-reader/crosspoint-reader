// Run: node --test test/settings_page.test.js
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const test = require('node:test');

const page = fs.readFileSync(path.join(__dirname, '../src/network/html/SettingsPage.html'), 'utf8');

function pageFunction(name) {
  const start = page.indexOf('  async function ' + name + '(');
  assert.notEqual(start, -1, name + ' not found');
  return page.slice(start, page.indexOf('\n  }\n', start) + 5);
}

// Saves a new dictionary on a page that lists Look Up, and returns the toast and the rows left.
async function saveDictionary(refreshResponse) {
  const toasts = [];
  const rows = { 'row-setting-longPressLookupAction': true };
  const settings = [{ key: 'dictionaryName', value: 0 }, { key: 'longPressLookupAction', value: 1 }];
  const document = {
    getElementById(id) {
      if (id === 'saveBtn') return {};
      return rows[id] ? { remove() { delete rows[id]; } } : null;
    },
  };
  const fetch = async (url, options) => (options ? { ok: true } : refreshResponse());
  const run = new Function('document', 'fetch', 'showWebToast', 'allSettings', 'console', `
    const originalValues = { dictionaryName: 0, longPressLookupAction: 1 };
    const getValue = (s) => (s.key === 'dictionaryName' ? 1 : s.value);
    const findSetting = (key) => allSettings.find((s) => s.key === key);
    ${pageFunction('refreshLookUpRow')}
    ${pageFunction('saveSettings')}
    return saveSettings();`);
  const saved = await run(document, fetch, (text, isError) => toasts.push({ text, isError }), settings, { error() {} });
  return { saved, toasts, lookUpListed: Boolean(rows['row-setting-longPressLookupAction']) };
}

test('a refreshed Look Up row reports a plain save', async () => {
  const result = await saveDictionary(() => ({ ok: true, json: async () => [] }));
  assert.equal(result.saved, true);
  assert.equal(result.lookUpListed, false);
  assert.deepEqual(result.toasts, [{ text: 'Settings saved successfully!', isError: false }]);
});

for (const [name, response] of [
  ['an error status', () => ({ ok: false, status: 500 })],
  ['a lost connection', () => { throw new Error('offline'); }],
]) {
  test('a Look Up refresh that fails with ' + name + ' is reported', async () => {
    const result = await saveDictionary(response);
    assert.equal(result.saved, true, 'the settings themselves were saved');
    assert.equal(result.toasts.length, 1);
    assert.equal(result.toasts[0].isError, true);
    assert.match(result.toasts[0].text, /saved, but .*Look Up.*Reload/);
  });
}
