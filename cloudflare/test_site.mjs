// Behavioral tests for the pairing page (cloudflare/site/index.html): loads the REAL
// inline app script in jsdom with a stubbed fetch and drives it through the DOM.
// Run: node --test cloudflare/test_site.mjs
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import path from 'node:path';

import { JSDOM } from 'jsdom';

const here = path.dirname(fileURLToPath(import.meta.url));
const html = readFileSync(path.join(here, 'site', 'index.html'), 'utf8');

// The page pulls Tailwind + fonts from CDNs; strip external refs so the test is offline.
const localHtml = html
  .replace(/<script src="https:\/\/[^"]*"><\/script>/g, '')
  .replace(/<link href="https:\/\/[^"]*"[^>]*>/g, '');

function boot({ url = 'https://ytmusic-esp32.pages.dev/', fetchImpl } = {}) {
  const calls = [];
  const dom = new JSDOM(localHtml, {
    url,
    runScripts: 'dangerously',
    beforeParse(window) {
      window.matchMedia = () => ({ matches: false, addListener() {}, removeListener() {} });
      window.fetch = async (u, opts = {}) => {
        calls.push({ url: String(u), method: opts.method || 'GET', body: opts.body });
        return fetchImpl(String(u), opts, calls);
      };
    },
  });
  return { dom, win: dom.window, doc: dom.window.document, calls };
}

const tick = (ms = 25) => new Promise((r) => setTimeout(r, ms));

const DEMO_CFG = {
  schema: 1,
  configVersion: 1,
  settings: { volume: 55, shuffle: true, repeat: 'all', resolvers: ['https://pipedapi.kavin.rocks', ''] },
  wifi: { ssid: 'Home', pass: 'secret' },
  bt: { auto: true, mac: '', name: '' },
  library: [{ name: 'My Mix', items: [{ name: 'Mix list', kind: 'youtube', url: 'https://youtube.com/playlist?list=PLdemo', enabled: true }] }],
  stations: [{ name: 'Radio', items: [{ name: 'Deep Focus', kind: 'youtube', url: 'https://youtube.com/watch?v=LIVE1234567', enabled: false }] }],
  cloud: { host: '', code: '', sync: false, rev: 7 },
};

test('deep link ?code= loads the device list and restores settings', async () => {
  const { doc, calls } = boot({
    url: 'https://ytmusic-esp32.pages.dev/?code=ab12cd',
    fetchImpl: async (u) => {
      if (u.endsWith('/api/AB12CD')) return { status: 200, ok: true, json: async () => DEMO_CFG };
      return { status: 404, ok: false, json: async () => ({}) };
    },
  });
  await tick();
  assert.equal(calls[0].url, '/api/AB12CD');  // relative: works on any host
  assert.match(doc.getElementById('yt-folders-list').textContent, /My Mix/);
  assert.match(doc.getElementById('yt-folders-list').textContent, /Mix list/);
  assert.match(doc.getElementById('radio-folders-list').textContent, /Deep Focus/);
  assert.equal(doc.getElementById('volume-slider').value, '55');
  assert.equal(doc.getElementById('volume-readout').textContent, '55%');
  assert.equal(doc.getElementById('repeat-select').value, 'all');
  assert.equal(doc.getElementById('wifi-ssid-input').value, 'Home');
  // shuffle toggle reflects settings
  assert.equal(doc.getElementById('shuffle-toggle').getAttribute('aria-checked'), 'true');
  // list address reflects the code
  assert.match(doc.getElementById('list-address-text').textContent, /\?code=AB12CD$/);
});

test('unknown code starts fresh with the right message', async () => {
  const { doc, win } = boot({
    url: 'https://ytmusic-esp32.pages.dev/?code=zz9zz9',
    fetchImpl: async () => ({ status: 404, ok: false, json: async () => ({}) }),
  });
  await tick();
  assert.match(doc.getElementById('toast-message').textContent, /No list yet for this code/);
  // empty state copy invites YouTube live links for stations
  assert.match(doc.getElementById('radio-folders-list').textContent, /YouTube live/);
});

test('adding folders + links and saving PUTs the real config schema', async () => {
  const { doc, win, calls } = boot({
    fetchImpl: async () => ({ status: 200, ok: true, json: async () => ({ rev: 3 }) }),
  });
  await tick();
  doc.getElementById('pairing-code-input').value = 'ab12cd';
  doc.getElementById('pairing-code-input').dispatchEvent(new win.Event('input', { bubbles: true }));

  // create a stations folder
  doc.getElementById('btn-add-radio-folder').click();
  doc.getElementById('input-new-radio-folder').value = 'Late Night';
  doc.getElementById('form-new-radio-folder').dispatchEvent(new win.Event('submit', { cancelable: true, bubbles: true }));

  // add a YouTube live link to it
  const card = doc.getElementById('radio-folders-list').querySelector('div.rounded');
  const form = card.querySelector('form');
  form.querySelector('input[type=url]').value = 'https://www.youtube.com/watch?v=LIVE1234567';
  form.dispatchEvent(new win.Event('submit', { cancelable: true, bubbles: true }));

  // settings
  doc.getElementById('volume-slider').value = '42';
  doc.getElementById('volume-slider').dispatchEvent(new win.Event('input', { bubbles: true }));
  doc.getElementById('resolver-2-input').value = '';

  doc.getElementById('btn-save-top').click();
  await tick();

  const put = calls.find((c) => c.method === 'PUT');
  assert.ok(put, 'a PUT call was made');
  assert.equal(put.url, '/api/AB12CD');  // relative: works on any host
  const body = JSON.parse(put.body);
  assert.equal(body.schema, 1);
  assert.equal(body.settings.volume, 42);
  assert.deepEqual(body.settings.resolvers, ['https://pipedapi.kavin.rocks']);
  assert.equal(body.stations.length, 1);
  assert.equal(body.stations[0].name, 'Late Night');
  assert.deepEqual(body.stations[0].items[0], {
    name: 'youtube.com/watch?v=LIVE1234567',
    kind: 'youtube',
    url: 'https://www.youtube.com/watch?v=LIVE1234567',
    enabled: true,
  });
  assert.deepEqual(body.library, []);
  assert.match(doc.getElementById('toast-message').textContent, /Saved \(revision 3\)/);
});

test('load -> save keeps kind and enabled flags of existing items', async () => {
  const { doc, win, calls } = boot({
    url: 'https://ytmusic-esp32.pages.dev/?code=ab12cd',
    fetchImpl: async (u, opts) => {
      if ((opts.method || 'GET') === 'GET') return { status: 200, ok: true, json: async () => DEMO_CFG };
      return { status: 200, ok: true, json: async () => ({ rev: 8 }) };
    },
  });
  await tick();
  doc.getElementById('btn-save-bottom').click();
  await tick();
  const body = JSON.parse(calls.find((c) => c.method === 'PUT').body);
  // the disabled station survives the round trip with its kind
  assert.equal(body.stations[0].items[0].enabled, false);
  assert.equal(body.stations[0].items[0].kind, 'youtube');
  assert.equal(body.stations[0].items[0].name, 'Deep Focus');
  assert.equal(body.wifi.ssid, 'Home');
  assert.equal(body.bt.auto, true);
});

test('upload stores the file via the API and adds a helper item', async () => {
  const { doc, win, calls } = boot({
    url: 'https://ytmusic-esp32.pages.dev/?code=ab12cd',
    fetchImpl: async (u, opts) => {
      if ((opts.method || 'GET') === 'GET') return { status: 200, ok: true, json: async () => DEMO_CFG };
      if (String(u).includes('/file/')) return { status: 200, ok: true, json: async () => ({ url: '/audio/AB12CD/track.mp3' }) };
      return { status: 200, ok: true, json: async () => ({ rev: 9 }) };
    },
  });
  await tick();

  const input = doc.getElementById('upload-file-input');
  const file = new win.File(['x'.repeat(16)], 'track.mp3', { type: 'audio/mpeg' });
  Object.defineProperty(input, 'files', { value: [file], configurable: true });
  input.dispatchEvent(new win.Event('change', { bubbles: true }));
  // target: first library folder
  doc.getElementById('upload-folder-select').selectedIndex = 0;
  doc.getElementById('btn-upload-add').click();
  await tick();

  const up = calls.find((c) => String(c.url).includes('/file/track.mp3'));
  assert.ok(up, 'file PUT sent');
  assert.equal(up.method, 'PUT');
  // the item lands in the folder with the real hosted URL and kind helper
  const rows = doc.getElementById('yt-folders-list').textContent;
  assert.match(rows, /track/);
  assert.match(rows, /\/audio\/AB12CD\/track\.mp3/);

  doc.getElementById('btn-save-bottom').click();
  await tick();
  const body = JSON.parse(calls.filter((c) => c.method === 'PUT').find((c) => !String(c.url).includes('/file/')).body);
  const helper = body.library.flatMap((f) => f.items).find((it) => it.kind === 'helper');
  assert.ok(helper, 'helper item saved');
  assert.equal(helper.url, 'https://ytmusic-esp32.pages.dev/audio/AB12CD/track.mp3');
});

test('theme toggle flips dark mode and remembers it', async () => {
  const { doc, win } = boot({ fetchImpl: async () => ({ status: 404, ok: false, json: async () => ({}) }) });
  await tick();
  const root = doc.documentElement;
  assert.equal(root.classList.contains('dark'), false);
  doc.getElementById('btn-theme').click();
  assert.equal(root.classList.contains('dark'), true);
  assert.equal(doc.getElementById('theme-icon').textContent, 'light_mode');
  assert.equal(win.localStorage.getItem('ytmusic-theme'), 'dark');
  doc.getElementById('btn-theme').click();
  assert.equal(root.classList.contains('dark'), false);
  assert.equal(win.localStorage.getItem('ytmusic-theme'), 'light');
});
