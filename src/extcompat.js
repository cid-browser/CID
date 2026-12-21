// Chrome extensions in CID. CID's tabs have no Chrome toolbar, so to Chromium each one is
// a window of type "popup", while extensions look for the current tab in "normal"
// windows: their tabs and windows APIs show those windows as normal ones. In an
// extension's popup (a page of its own in CID) the "current window" is the tab it was
// opened from: CID_WINDOW, 0 elsewhere (service workers).
(() => {
  const c = globalThis.chrome;
  if (!c || !c.tabs || c.tabs.__cid) return;
  Object.defineProperty(c.tabs, '__cid', { value: true });
  const W = CID_WINDOW;

  // The original function, through its callback (MV2 and MV3 alike); the caller's
  // callback or promise gets the result.
  const wrap = (obj, name, before, after) => {
    const f = obj && obj[name];
    if (typeof f !== 'function') return;
    obj[name] = function (...args) {
      const cb = typeof args[args.length - 1] === 'function' ? args.pop() : null;
      if (before) args = before(args);
      const result = new Promise((resolve, reject) => f.call(obj, ...args, value => {
        const error = c.runtime && c.runtime.lastError;
        error ? reject(error) : resolve(after ? after(value) : value);
      }));
      if (!cb) return result;
      result.then(value => cb(value), () => cb());
    };
  };
  const normal = w => w && w.type === 'popup' ? { ...w, type: 'normal' } : w;
  const query = ([q, ...rest]) => {
    if (!q || typeof q !== 'object') return [q, ...rest];
    const r = { ...q };
    if (r.windowType === 'normal') delete r.windowType;
    if (W && (r.currentWindow || r.lastFocusedWindow)) {
      delete r.currentWindow;
      delete r.lastFocusedWindow;
      r.windowId = W;
    }
    return [r, ...rest];
  };
  const types = args => args.map(a => a && typeof a === 'object' && Array.isArray(a.windowTypes)
    && a.windowTypes.includes('normal') && !a.windowTypes.includes('popup')
    ? { ...a, windowTypes: [...a.windowTypes, 'popup'] } : a);

  wrap(c.tabs, 'query', query);
  // In Chrome a popup is no tab: tabs.getCurrent() gives nothing there, and extensions use
  // that to tell their popup from the same page opened in a tab (Proton Pass then sizes
  // itself to the window, 100 %, instead of asking for its popup's size). CID's popup is
  // a page of its own, which Chromium sees as a tab.
  if (W) {
    c.tabs.getCurrent = function (cb) {
      if (typeof cb === 'function') { cb(undefined); return; }
      return Promise.resolve(undefined);
    };
  }
  const w = c.windows;
  if (!w) return;
  wrap(w, 'get', types, normal);
  wrap(w, 'getAll', types, ws => ws && ws.map(normal));
  if (W) {
    w.getCurrent = w.getLastFocused = (...args) => w.get(W, ...args);
  } else {
    wrap(w, 'getCurrent', types, normal);
    wrap(w, 'getLastFocused', types, normal);
  }
})();
