// Exercise cache completion, silent one-shot self-heal, failures, unsupported
// firmwares, auto-close, and the pointer without a PS5.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');

const FW = ['3.00', '3.10', '3.20', '4.00', '4.02', '4.03', '4.50', '4.51',
  '5.00', '5.02', '5.10', '5.50', '6.00', '6.72', '7.00', '7.61', '8.60', '9.00', '9.05', '9.60',
  '10.01', '11.00', '11.40', '12.00', '12.02', '12.70', '13.00', '13.60'];

function setup(file, options = {}) {
  const html = fs.readFileSync(file, 'utf8');
  const appName = options.appName || 'kstuff-ng';
  const code = html.match(/<script>([\s\S]*?)<\/script>/)[1]
    .replaceAll('[[VERSION_PLACEHOLDER]]', 'test-version')
    .replaceAll('[[APP_NAME_PLACEHOLDER]]', appName)
    .replaceAll('[[APP_NAME_JSON]]', JSON.stringify(appName));
  const nodes = { status: { hidden: true, textContent: '' } };
  const requests = [];
  const requestOptions = [];
  const listeners = {};
  let swaps = 0;
  let closed = 0;
  let target;
  let nextTimerId = 1;
  const timers = new Map();
  const sandbox = {
    URLSearchParams,
    document: { getElementById: key => nodes[key] },
    navigator: {
      userAgent: options.fw ? 'PlayStation 5/' + options.fw : (options.ua !== undefined ? options.ua : 'Mozilla/5.0'),
      onLine: options.onLine !== undefined ? options.onLine : true,
    },
    location: {
      search: options.search || '', pathname: '/', replace: path => { target = path; },
    },
    setTimeout: (fn, ms) => {
      const id = nextTimerId++;
      if (options.trackTimers) timers.set(id, { fn, ms });
      return id;
    },
    clearTimeout: id => { timers.delete(id); },
    close: () => { closed++; },
    fetch: async (path, init) => {
      requests.push(path);
      requestOptions.push(init || {});
      if (path.endsWith('__complete__')) {
        if (options.markerThrows) throw new Error('Load failed');
        return { text: async () => options.incomplete ? 'wrong' : 'test-version' };
      }
      return { ok: !options.requestFails };
    },
    applicationCache: options.noCache ? undefined : {
      // Real AppCache states. A re-run over an existing cache fires updateready
      // without necessarily leaving the cache in UPDATEREADY, and swapCache()
      // then throws InvalidStateError.
      UNCACHED: 0, CHECKING: 1, DOWNLOADING: 2, UPDATEREADY: 4, CACHED: 5, OBSOLETE: 3,
      status: options.status === undefined ? 4 : options.status,
      addEventListener: (event, fn) => { listeners[event] = fn; },
      swapCache() {
        if (this.status !== this.UPDATEREADY) {
          const error = new Error('The object is in an invalid state');
          error.name = 'InvalidStateError';
          throw error;
        }
        swaps++;
        this.status = this.CACHED;
      },
    },
  };
  sandbox.window = sandbox;
  vm.createContext(sandbox);
  vm.runInContext(code, sandbox);
  return {
    nodes,
    requests,
    requestOptions,
    listeners,
    timers,
    fireTimersByDelay: delayMs => {
      for (const [id, entry] of [...timers.entries()]) {
        if (entry.ms === delayMs) {
          timers.delete(id);
          entry.fn();
        }
      }
    },
    swaps: () => swaps,
    closed: () => closed,
    target: () => target,
  };
}

const flush = () => new Promise(resolve => setImmediate(resolve));

function assertAction(test, path) {
  const index = test.requests.indexOf(path);
  assert(index >= 0, 'expected request ' + path);
  const init = test.requestOptions[index] || {};
  assert.equal(init.method, 'POST', path + ' must use POST');
  assert.equal(init.headers && init.headers['X-WKALI-Request'], '1',
    path + ' must carry the action marker');
}

const runInstaller = options => setup('frontend/installer-page/index.html',
  { fw: '11.00', ...options });

(async () => {
  // Installer page must render no visible UI elements.
  const installerHtml = fs.readFileSync('frontend/installer-page/index.html', 'utf8');
  for (const forbidden of ['<main', '<h1', '<footer', 'logo.svg', 'progressBar', 'cacheCorruptOverlay']) {
    assert(!installerHtml.includes(forbidden), 'installer page must not contain visible UI: ' + forbidden);
  }

  // Cache completion is enough to install automatically and request closing the browser.
  for (const event of ['cached', 'noupdate', 'updateready']) {
    for (const status of [4, 5]) {
      const test = runInstaller({ status });
      test.listeners[event]();
      test.listeners[event]();
      await flush();
      assert.deepEqual(test.requests, ['/app/test-version/__complete__', '/install'],
        event + ' at status ' + status + ': should install');
      assertAction(test, '/install');
      assert.equal(test.swaps(), event === 'updateready' && status === 4 ? 1 : 0,
        event + ' at status ' + status + ': unexpected number of swaps');
      assert.equal(test.closed(), 1, 'installer should request closing the browser after install');
      // Late cache events must be ignored after completion.
      test.listeners.cached();
      await flush();
      assert.equal(test.requests.length, 2, 'late cache events must not re-trigger /install');
    }
  }

  // Supported firmware starts caching on bare load without user interaction.
  for (const fw of FW) {
    const bare = runInstaller({ fw });
    assert.equal(typeof bare.listeners.cached, 'function', fw + ' must start caching');
    assert.deepEqual(bare.requests, [], fw + ' must wait for the cache to complete');
  }

  // Unsupported firmware exits cleanly before starting the cache.
  for (const options of [{ fw: '2.50' }, { fw: '14.00' }, { fw: null, search: '?fw=2.50' }]) {
    const unsupported = runInstaller(options);
    assert.deepEqual(Object.keys(unsupported.listeners), []);
    assertAction(unsupported, '/exit');
    assert.equal(unsupported.closed(), 1, 'unsupported firmware should request closing the browser');
  }

  // Silent one-shot self-heal on mid-download cache error (initial attempt).
  {
    const heal = runInstaller();
    heal.listeners.downloading();
    heal.listeners.error();
    await flush();
    assert.deepEqual(heal.requests, ['/clear-webkit-data']);
    assertAction(heal, '/clear-webkit-data');
    assert.equal(heal.closed(), 0, 'native installer re-launches browser after self-heal');
  }

  // Silent one-shot self-heal on incomplete marker (initial attempt).
  {
    const heal = runInstaller({ incomplete: true });
    heal.listeners.cached();
    await flush();
    assert.deepEqual(heal.requests, ['/app/test-version/__complete__', '/clear-webkit-data']);
    assertAction(heal, '/clear-webkit-data');
    assert.equal(heal.closed(), 0);
  }

  // Silent one-shot self-heal when __complete__ fetch rejects (corrupt offline cache).
  {
    const healReject = runInstaller({ markerThrows: true });
    healReject.listeners.cached();
    await flush();
    assert.deepEqual(healReject.requests, ['/app/test-version/__complete__', '/clear-webkit-data']);
    assertAction(healReject, '/clear-webkit-data');
    assert.equal(healReject.closed(), 0);
  }

  // If AppCache was already DOWNLOADING before listeners attached, error still self-heals.
  {
    const lateAttach = runInstaller({ status: 2 });
    lateAttach.listeners.error();
    await flush();
    assert.deepEqual(lateAttach.requests, ['/clear-webkit-data']);
    assertAction(lateAttach, '/clear-webkit-data');
  }

  // On ?retry=1, persistent corruption must NOT loop: exit cleanly and close browser.
  for (const scenario of ['download-error', 'incomplete-marker']) {
    const retry = runInstaller({
      search: '?v=test-version&retry=1',
      incomplete: scenario === 'incomplete-marker',
    });
    if (scenario === 'download-error') {
      retry.listeners.downloading();
      retry.listeners.error();
    } else {
      retry.listeners.cached();
    }
    await flush();
    assert(!retry.requests.includes('/clear-webkit-data'),
      scenario + ' on retry=1 must never trigger another WebKit clear');
    assertAction(retry, '/exit');
    assert.equal(retry.closed(), 1);
  }

  // If /clear-webkit-data itself fails, exit cleanly so the screen does not hang.
  {
    const healFails = runInstaller({ requestFails: true });
    healFails.listeners.downloading();
    healFails.listeners.error();
    await flush();
    assert.deepEqual(healFails.requests, ['/clear-webkit-data', '/exit']);
    assertAction(healFails, '/exit');
    assert.equal(healFails.closed(), 1);
  }

  // A failed /install request exits cleanly.
  {
    const test = runInstaller({ requestFails: true });
    test.listeners.cached();
    await flush();
    assert.deepEqual(test.requests, ['/app/test-version/__complete__', '/install', '/exit']);
    assertAction(test, '/exit');
    assert.equal(test.closed(), 1);
  }

  // Manifest-check error (before downloading) or obsolete exits without clearing WebKit data.
  for (const event of ['error', 'obsolete']) {
    const test = runInstaller();
    test.listeners[event]();
    test.listeners.cached();
    await flush();
    assert.deepEqual(test.requests, ['/exit'], event + ' before download must exit without clearing cache');
    assertAction(test, '/exit');
    assert.equal(test.closed(), 1);
  }

  // Without AppCache, exit cleanly.
  const absent = runInstaller({ noCache: true });
  assert.deepEqual(absent.requests, ['/exit']);
  assertAction(absent, '/exit');
  assert.equal(absent.closed(), 1);

  // Missed AppCache event recovery (already UPDATEREADY before listeners attached).
  {
    const missed = runInstaller({ status: 4, trackTimers: true });
    assert.deepEqual(missed.requests, []);
    missed.fireTimersByDelay(5000);
    await flush();
    assert.deepEqual(missed.requests, ['/app/test-version/__complete__', '/install']);
    assert.equal(missed.swaps(), 1);
    assert.equal(missed.closed(), 1);
    assert.equal(missed.timers.size, 0, 'all timers must be cleared after install');
  }

  // Missed OBSOLETE status settles cleanly at 5s instead of waiting 60s.
  {
    const obs = runInstaller({ status: 3, trackTimers: true });
    obs.fireTimersByDelay(5000);
    await flush();
    assertAction(obs, '/exit');
    assert.equal(obs.closed(), 1);
  }

  // Stall timeout mid-download triggers one-shot self-heal; progress resets timer.
  {
    const stalled = runInstaller({ status: 2, trackTimers: true });
    stalled.listeners.downloading();
    const beforeProgress = [...stalled.timers.keys()];
    stalled.listeners.progress();
    const afterProgress = [...stalled.timers.keys()];
    assert.notDeepEqual(beforeProgress, afterProgress, 'progress event must reset stall timer');
    stalled.fireTimersByDelay(60000);
    await flush();
    assert.deepEqual(stalled.requests, ['/clear-webkit-data']);
    assertAction(stalled, '/clear-webkit-data');
  }

  // Stall timeout without downloading exits cleanly instead of hanging forever.
  {
    const hung = runInstaller({ status: 1, trackTimers: true });
    hung.fireTimersByDelay(60000);
    await flush();
    assert.deepEqual(hung.requests, ['/exit']);
    assertAction(hung, '/exit');
    assert.equal(hung.closed(), 1);
  }

  // The pointer renders no visible loading text and redirects on a complete cache.
  const pointerHtml = fs.readFileSync('frontend/pointer/index.html', 'utf8');
  assert(!pointerHtml.includes('Loading...'), 'pointer page must not display Loading... text');
  assert(pointerHtml.includes('<p id="status" hidden></p>'), 'pointer status element must stay hidden');
  for (const options of [{}, { onLine: false }, { incomplete: true }]) {
    const pointer = setup('frontend/pointer/index.html', { fw: '11.00', ...options });
    await flush();
    assert.equal(pointer.target(), options.incomplete ? undefined : '/app/test-version/index.html');
    if (options.incomplete) {
      assert.match(pointer.nodes.status.textContent, /incomplete/);
      assert.equal(pointer.nodes.status.hidden, false, 'pointer must reveal error status on incomplete cache');
    } else {
      assert.equal(pointer.nodes.status.hidden, true, 'pointer must keep status hidden on normal redirect');
    }
  }

  for (const options of [{ fw: '2.50' }, { fw: '14.00' }, { search: '?fw=2.50' }, { search: '?fw=invalid' }]) {
    const unsupported = setup('frontend/pointer/index.html', options);
    await flush();
    assert.equal(unsupported.target(), undefined);
    assert.match(unsupported.nodes.status.textContent, /Unsupported/);
    assert.equal(unsupported.nodes.status.hidden, false, 'pointer must reveal error status on unsupported firmware');
  }

  // Desktop preview testing via ?fw= query parameter:
  const pDesk = setup('frontend/pointer/index.html', { ua: 'Mozilla/5.0', search: '?fw=11.00' });
  await flush();
  assert.equal(pDesk.target(), '/app/test-version/index.html?fw=11.00', '?fw=11.00 desktop preserves fw parameter');

  console.log('Installer checks passed: silent UI, self-heal, retry guard, cache events, close and pointer.');
})().catch(error => { console.error(error); process.exitCode = 1; });
