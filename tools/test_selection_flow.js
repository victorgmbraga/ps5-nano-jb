// Exercise the direct silent Wobkot/Relapse runner in frontend/autoloader/app.js
// and verify the server holds no exploit-selection state.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');

const appSrc = fs.readFileSync('frontend/autoloader/app.js', 'utf8');

function loadRunner(options = {}) {
  let initCalls = 0;
  let relapseCalls = 0;
  let closeCalls = 0;
  let timeoutScheduled = 0;

  const sandbox = {
    document: { title: '' },
    setTimeout: () => { timeoutScheduled++; },
    close: () => { closeCalls++; },
    WKAL_DISABLE_AUTORUN: options.autorun ? false : true,
    WKAL_PAGE: options.page || { appName: 'kstuff-ng', payloadName: 'kstuff-ng', version: '0.9.1-test' },
    wobkot: options.noWobkot ? undefined : {
      initialize: async () => {
        initCalls++;
        if (options.initFails) throw new Error('init failed');
        return {
          chain: {
            syscall: async (nr) => {
              assert.equal(nr, 24, 'expected SYS_getuid (24)');
              return {
                low: options.jailbroken ? 0 : (options.uidLow !== undefined ? options.uidLow : 1000),
                hi: options.uidHi !== undefined ? options.uidHi : 0,
              };
            },
          },
        };
      },
      runRelapse: async () => {
        relapseCalls++;
        if (options.relapseFails) throw new Error('relapse failed');
      },
    },
  };
  sandbox.window = sandbox;
  sandbox.top = sandbox;
  vm.createContext(sandbox);
  vm.runInContext(appSrc, sandbox);
  return {
    sandbox,
    run: () => sandbox.WKAL_RUN_AUTOLOADER(),
    counts: () => ({ initCalls, relapseCalls, closeCalls, timeoutScheduled }),
  };
}

(async () => {
  // Flow A: Already jailbroken (uid 0) -> skips Relapse and closes browser.
  {
    const env = loadRunner({ jailbroken: true });
    const res = await env.run();
    assert.equal(res.skipped, true);
    assert.equal(env.counts().initCalls, 1);
    assert.equal(env.counts().relapseCalls, 0, 'Must not run Relapse if already jailbroken');
    assert.equal(env.counts().closeCalls, 1, 'Must request closing the browser when already jailbroken');
    assert.equal(env.counts().timeoutScheduled, 1);
    assert.equal(typeof env.sandbox.writeLog, 'function', 'Must install silent writeLog');
    assert.equal(typeof env.sandbox.alert, 'function', 'Must install silent alert');
  }

  // Flow B: Normal boot (uid 1000) -> runs Wobkot Relapse once and closes browser.
  {
    const env = loadRunner({
      page: { appName: 'PSWloader', payloadName: 'PSWloader', version: '0.9.1-test', buildTime: 'now' },
    });
    const res = await env.run();
    assert.equal(res.skipped, false);
    assert.equal(env.counts().initCalls, 1);
    assert.equal(env.counts().relapseCalls, 1, 'Must execute Wobkot Relapse once');
    assert.equal(env.counts().closeCalls, 1, 'Must request closing the browser after Relapse');
    assert.equal(env.sandbox.document.title, 'PSWloader v0.9.1-test (built now)');
  }

  // Flow C: A failed kernel exploit must reject without closing the browser.
  {
    const env = loadRunner({ relapseFails: true });
    await assert.rejects(env.run(), /relapse failed/);
    assert.equal(env.counts().initCalls, 1);
    assert.equal(env.counts().relapseCalls, 1);
    assert.equal(env.counts().closeCalls, 0, 'Must not close browser if exploit failed');
  }

  // Flow D: Missing Wobkot runtime must reject without closing the browser.
  {
    const env = loadRunner({ noWobkot: true });
    await assert.rejects(env.run(), /unavailable/);
    assert.equal(env.counts().closeCalls, 0);
  }

  // Flow E: Autorun failure closes the blank browser instead of leaving it stuck.
  {
    const env = loadRunner({ autorun: true, relapseFails: true });
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(env.counts().relapseCalls, 1);
    assert.equal(env.counts().closeCalls, 1, 'Autorun catch must close browser on unhandled failure');
  }

  // Flow F: Concurrent calls are single-flight and non-zero uid.hi is NOT treated as uid 0.
  {
    const env = loadRunner({ uidLow: 0, uidHi: 1 });
    const [r1, r2] = await Promise.all([env.run(), env.run()]);
    assert.equal(r1.skipped, false, 'non-zero uid.hi must not be mistaken for root uid 0');
    assert.equal(r2.skipped, false);
    assert.equal(env.counts().initCalls, 1, 'Concurrent runAutoloader calls must be single-flight');
    assert.equal(env.counts().relapseCalls, 1, 'Relapse must execute only once');
  }

  // Modular AppCache build architecture:
  const makefile = fs.readFileSync('Makefile', 'utf8');
  assert(makefile.includes('build/autoloader'),
    'Makefile must stage the modular autoloader');
  assert(!makefile.includes('build/autoloader/$$chain.html'),
    'Makefile should not build separate chain pages');

  // The server holds no selection state and gates manifest per request:
  const httpServer = fs.readFileSync('src/http_server.c', 'utf8');
  for (const gone of ['selected_exploit', 'active_exploit', '# selected exploit']) {
    assert(!httpServer.includes(gone), 'src/http_server.c still references ' + gone);
  }
  assert(!/^static atomic_int .*exploit/m.test(httpServer),
    'the server must not keep a remembered choice');
  for (const present of [
    'static int firmware_supported(struct MHD_Connection *conn) {',
    'return fw >= 3.00f && fw <= 13.60f;',
    'int cache_allowed = firmware_supported(conn);',
    'if (entry_page && !cache_allowed) {',
  ]) {
    assert(httpServer.includes(present),
      'src/http_server.c should still gate the manifest per request: ' + present);
  }

  // DNS host countdown page firmware gate (3.00-13.60):
  const countdownHtml = fs.readFileSync('dns-host/countdown.html', 'utf8');
  const scriptMatch = /<script>([\s\S]*?)<\/script>/.exec(countdownHtml);
  assert(scriptMatch, 'dns-host/countdown.html must contain an inline script');
  function runCountdown(ua) {
    let intervals = 0;
    let tickFn = null;
    let redirected = null;
    const els = {
      timer: { textContent: '5', style: {} },
      msg: { textContent: '' },
      btnCancel: { className: 'btn-cancel', focus: () => {} },
    };
    const sb = {
      navigator: { userAgent: ua },
      location: { search: '', replace: (u) => { redirected = u; } },
      URLSearchParams,
      document: { getElementById: (id) => els[id] },
      setInterval: (fn) => { intervals++; tickFn = fn; return 1; },
      clearInterval: () => {},
    };
    sb.window = sb;
    vm.createContext(sb);
    vm.runInContext(scriptMatch[1], sb);
    return { intervals, tickFn, redirected: () => redirected, els };
  }
  const cdUnsupported = runCountdown('Mozilla/5.0 (PlayStation; PlayStation 5/14.00)');
  assert.equal(cdUnsupported.intervals, 0, 'Unsupported FW must not start countdown');
  assert(cdUnsupported.els.msg.textContent.includes('Unsupported PS5 firmware 14.00'),
    'Unsupported FW must show clear message in countdown.html');
  assert.equal(cdUnsupported.redirected(), null, 'Unsupported FW must not redirect');

  const cdSupported = runCountdown('Mozilla/5.0 (PlayStation; PlayStation 5/11.60)');
  assert.equal(cdSupported.intervals, 1, 'Supported FW must start countdown');
  for (let i = 0; i < 5; i++) cdSupported.tickFn();
  assert.equal(cdSupported.redirected(), '/run/index.html', 'Countdown must redirect to /run/index.html');

  console.log('Direct runner checks passed: silent Wobkot/Relapse dispatch, auto-close, and per-request manifest gate.');
})().catch(error => { console.error(error); process.exitCode = 1; });
