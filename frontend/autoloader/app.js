// Direct silent Wobkot/Relapse runner: bypasses remote-loader's socket/queue
// modules, renders no UI or logs, and closes the browser on completion.
(function () {
  'use strict';

  var NR_GETUID = 24;

  function closeBrowser() {
    function tryClose() {
      try { if (typeof window.close === 'function') window.close(); } catch (_) {}
      try {
        if (window.top && window.top !== window && typeof window.top.close === 'function') {
          window.top.close();
        }
      } catch (_) {}
    }
    tryClose();
    try { if (typeof setTimeout === 'function') setTimeout(tryClose, 150); } catch (_) {}
  }

  async function isJailbroken(chain) {
    try {
      var uid = await chain.syscall(NR_GETUID);
      return !!uid && (uid.low | 0) === 0 && (uid.hi | 0) === 0;
    } catch (_) {
      return false;
    }
  }

  var activeRun = null;

  function runAutoloader() {
    if (activeRun) return activeRun;
    activeRun = (async function () {
      // Silence logger and alert calls from the vendored Wobkot runtime.
      window.writeLog = function () {};
      window.alert = function () {};
      window.WKAL_CLOSE_BROWSER = closeBrowser;

      var config = window.WKAL_PAGE || {};
      var appName = config.appName || 'PS5 Nano JB';
      if (typeof document !== 'undefined' && config.version) {
        document.title = appName + ' v' + config.version +
          (config.buildTime ? ' (built ' + config.buildTime + ')' : '');
      }

      var wobkot = window.wobkot;
      if (!wobkot || typeof wobkot.initialize !== 'function' || typeof wobkot.runRelapse !== 'function') {
        throw new Error('Wobkot runtime is unavailable');
      }

      var runtime = await wobkot.initialize();
      if (await isJailbroken(runtime.chain)) {
        closeBrowser();
        return { skipped: true };
      }

      await wobkot.runRelapse();
      closeBrowser();
      return { skipped: false };
    })();
    return activeRun;
  }

  window.WKAL_RUN_AUTOLOADER = runAutoloader;

  if (!window.WKAL_DISABLE_AUTORUN) {
    runAutoloader().catch(function () {
      closeBrowser();
    });
  }
}());
