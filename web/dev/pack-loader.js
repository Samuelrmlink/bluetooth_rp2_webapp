// Inlined into the packed index.html by tools/make_pack.mjs, after the
// manifest (<script id="btgw-manifest">). Not used by the unpacked tree,
// which loads js/app.js directly. See make_pack.mjs for the scheme.
//
// Core (pack.json) now: blob: URLs, the import map, the stylesheets, the
// entry. Feature packs (p/<id>.json) when js/features.js asks: fetched with
// progress, each module linked to its dependencies' blob: URLs. Every pack is
// kept in IndexedDB under its hash.
(function () {
  'use strict';
  var M = JSON.parse(document.getElementById('btgw-manifest').textContent);
  var DB = 'btgw-pack';
  var STALL_MS = 8000;
  var RETRY_DELAYS = [500, 1200];
  var urls = {};
  var loads = {};

  function idb() {
    return new Promise(function (ok, no) {
      if (!window.indexedDB) return no(new Error('no IndexedDB'));
      var r = indexedDB.open(DB, 2);
      r.onupgradeneeded = function () {
        if (r.result.objectStoreNames.contains('p')) r.result.deleteObjectStore('p');
        r.result.createObjectStore('p');
      };
      r.onsuccess = function () { ok(r.result); };
      r.onerror = function () { no(r.error); };
    });
  }
  function cached(name, v) {
    return idb().then(function (db) {
      return new Promise(function (ok) {
        var g = db.transaction('p').objectStore('p').get(name);
        g.onsuccess = function () { var x = g.result; ok(x && x.v === v ? x.text : null); };
        g.onerror = function () { ok(null); };
      });
    }).catch(function () { return null; });
  }
  function keep(name, v, text) {
    idb().then(function (db) {
      db.transaction('p', 'readwrite').objectStore('p').put({ v: v, text: text }, name);
    }).catch(function () {});
  }
  function forget(name) {
    return idb().then(function (db) {
      return new Promise(function (ok) {
        var d = db.transaction('p', 'readwrite').objectStore('p').delete(name);
        d.onsuccess = function () { ok(); };
        d.onerror = function () { ok(); };
      });
    }).catch(function () {});
  }
  function resolveBase() {
    if (typeof window.__btgwPackBase === 'string' && window.__btgwPackBase) {
      var b = window.__btgwPackBase;
      return b.charAt(b.length - 1) === '/' ? b : b + '/';
    }
    try {
      var q = new URLSearchParams(location.search).get('pack');
      if (q && /^[A-Za-z0-9._-]+$/.test(q) && q !== '.' && q !== '..') {
        return '/packs/' + encodeURIComponent(q) + '/';
      }
    } catch (e) {}
    return '';
  }

  // The pack's text, from IndexedDB or GET with stall watchdog & retries.
  // onProgress(got, total) as the body arrives (total: the manifest's uncompressed size).
  function get(name, v, total, onProgress) {
    var base = resolveBase();
    var key = base ? base + name : name;
    var url = base + name + '?v=' + v;

    function fetchOnce() {
      return new Promise(function (resolve, reject) {
        var ctrl = typeof AbortController === 'function' ? new AbortController() : null;
        var timer = null;
        var timedOut = false;
        var reader = null;
        var settled = false;

        function clearWatch() {
          if (timer != null) { clearTimeout(timer); timer = null; }
        }
        function done(err, val) {
          if (settled) return;
          settled = true;
          clearWatch();
          if (err) reject(err); else resolve(val);
        }
        function cancelReader() {
          if (reader && reader.cancel) {
            try {
              var c = reader.cancel();
              if (c && c.catch) c.catch(function () {});
            } catch (e) {}
          }
        }
        function armWatch() {
          clearWatch();
          timer = setTimeout(function () {
            timedOut = true;
            cancelReader();
            if (ctrl) { try { ctrl.abort(); } catch (e) {} }
            var err = new Error(name + ': stalled after ' + STALL_MS + ' ms');
            err.retryable = true;
            done(err);
          }, STALL_MS);
        }

        armWatch();
        var req = ctrl ? fetch(url, { signal: ctrl.signal }) : fetch(url);
        req.then(function (r) {
          if (timedOut) {
            if (r && r.body && r.body.cancel) {
              try {
                var bc = r.body.cancel();
                if (bc && bc.catch) bc.catch(function () {});
              } catch (e) {}
            }
            return;
          }
          if (!r.ok) {
            var httpErr = new Error(name + ': HTTP ' + r.status);
            httpErr.status = r.status;
            httpErr.retryable = r.status >= 500 && r.status < 600;
            done(httpErr);
            return;
          }
          if (!r.body || !r.body.getReader) {
            armWatch();
            r.text().then(function (txt) {
              if (!timedOut) done(null, txt);
            }, function (e) {
              done(e);
            });
            return;
          }
          reader = r.body.getReader();
          var parts = [];
          var got = 0;
          var pump = function () {
            armWatch();
            return reader.read().then(function (x) {
              if (timedOut) return;
              if (x.done) return;
              parts.push(x.value);
              got += x.value.length;
              if (onProgress) onProgress(Math.min(got, total), total);
              return pump();
            });
          };
          pump().then(function () {
            if (timedOut) return;
            clearWatch();
            return new Blob(parts).text();
          }).then(function (txt) {
            if (!timedOut) done(null, txt);
          }, function (e) {
            done(e);
          });
        }, function (e) {
          done(e);
        });
      });
    }

    function fetchWithRetry(attempt) {
      return fetchOnce().catch(function (err) {
        if ((err && err.retryable === false) || attempt >= RETRY_DELAYS.length) {
          throw err;
        }
        var delay = RETRY_DELAYS[attempt];
        return new Promise(function (resolve) {
          setTimeout(resolve, delay);
        }).then(function () {
          if (onProgress) onProgress(0, total);
          return fetchWithRetry(attempt + 1);
        });
      });
    }

    return cached(key, v).then(function (t) {
      if (t != null) { if (onProgress) onProgress(total, total); return t; }
      return fetchWithRetry(0).then(function (text) {
        // Every pack starts {"v":"<hash>", (make_pack.mjs). A different hash
        // is an older copy: this index.html arrived before its packs did (an
        // upload under way, or one that failed). Never keep it under this hash.
        var got = /^\{"v":"([0-9a-f]+)"/.exec(text);
        if (!got || got[1] !== v) {
          throw new Error(name + ' on the device is not the one this page was built with' +
            ' (an upload not finished?). Reload once the upload is done');
        }
        keep(key, v, text);
        return text;
      });
    });
  }

  function blob(p, src) {
    var js = /\.js$/.test(p);
    var tail = js ? '\n//# sourceURL=' + p + '\n' : '\n/*# sourceURL=' + p + ' */\n';
    return URL.createObjectURL(new Blob([src + tail], { type: js ? 'text/javascript' : 'text/css' }));
  }

  // A feature's pack: what it requires first, then its modules in the order
  // written, each with its feature dependencies' specifiers made blob: URLs.
  function load(id, onProgress) {
    if (loads[id]) return loads[id];
    var f = M.table[id];
    if (!f || !f.pack || M.shipped.indexOf(id) < 0) return Promise.reject(new Error('the ' + id + ' feature is not in this build'));
    loads[id] = Promise.all((f.requires || []).filter(function (r) { return r !== 'core'; }).map(function (r) { return load(r); }))
      .then(function () { return get(f.pack, f.v, f.bytes, onProgress); })
      .then(function (text) {
        var pack = JSON.parse(text);
        pack.modules.forEach(function (m) {
          var src = m[1];
          m[2].forEach(function (dep) {
            if (!urls[dep]) throw new Error(m[0] + ': ' + dep + ' is not loaded');
            src = src.split(JSON.stringify('@btgw/' + dep)).join(JSON.stringify(urls[dep]));
          });
          urls[m[0]] = blob(m[0], src);
        });
      });
    loads[id].catch(function () { delete loads[id]; });
    return loads[id];
  }

  // Live-reload a feature pack in place (bypassing old hash check & IndexedDB).
  function reload(id, onProgress) {
    var f = M.table[id];
    if (!f || !f.pack || M.shipped.indexOf(id) < 0) return Promise.reject(new Error('the ' + id + ' feature is not in this build'));
    delete loads[id];
    var base = resolveBase();
    var key = base ? base + f.pack : f.pack;
    var url = base + f.pack + '?v=' + Date.now();
    loads[id] = Promise.all((f.requires || []).filter(function (r) { return r !== 'core'; }).map(function (r) { return load(r); }))
      .then(function () { return forget(key); })
      .then(function () { return fetch(url, { cache: 'no-store' }); })
      .then(function (r) {
        if (!r.ok) throw new Error(f.pack + ': HTTP ' + r.status);
        return r.text();
      })
      .then(function (text) {
        var pack = JSON.parse(text);
        if (pack.v) {
          f.v = pack.v;
          keep(key, pack.v, text);
        }
        var oldUrls = [];
        pack.modules.forEach(function (m) {
          if (urls[m[0]]) oldUrls.push(urls[m[0]]);
          var src = m[1];
          m[2].forEach(function (dep) {
            if (!urls[dep]) throw new Error(m[0] + ': ' + dep + ' is not loaded');
            src = src.split(JSON.stringify('@btgw/' + dep)).join(JSON.stringify(urls[dep]));
          });
          urls[m[0]] = blob(m[0], src);
        });
        oldUrls.forEach(function (u) { try { URL.revokeObjectURL(u); } catch (e) {} });
        if (onProgress) onProgress(f.bytes || 1, f.bytes || 1);
      });
    loads[id].catch(function () { delete loads[id]; });
    return loads[id];
  }

  function clearCoreCache() {
    var base = resolveBase();
    var key = base ? base + M.core.pack : M.core.pack;
    return forget(key);
  }

  // Any module of this build by its web path ('js/x.js').
  function imp(p) {
    var owner = M.owner[p];
    if (!owner) return import('@btgw/' + p);           // core, or not packed: the import map decides
    return load(owner).then(function () { return import(urls[p]); });
  }

  window.__btgwImport = imp;

  function boot(text) {
    var pack = JSON.parse(text);
    var files = pack.files;
    var imports = { '@btgw/': './' };
    Object.keys(files).forEach(function (p) {
      var u = blob(p, files[p]);
      urls[p] = u;
      if (/\.js$/.test(p)) {
        imports['@btgw/' + p] = u;
        imports['./' + p] = u;
      }
    });
    // js/features.js and js/packurl.js read this.
    window.btgwPack = {
      v: pack.v,
      appVersion: pack.appVersion || M.appVersion || null,
      base: resolveBase(),
      urls: urls,
      features: { table: M.table, shipped: M.shipped },
      load: load,
      reload: reload,
      clearCoreCache: clearCoreCache,
      import: imp,
    };
    var map = document.createElement('script');
    map.type = 'importmap';
    map.textContent = JSON.stringify({ imports: imports });
    document.head.appendChild(map);
    (pack.css || []).forEach(function (p) {
      var s = document.createElement('style');
      s.dataset.pack = p;
      s.textContent = files[p];
      document.head.appendChild(s);
    });
    var hide = document.getElementById('btgw-pack-hide');
    if (hide) hide.remove();
    var m = document.createElement('script');
    m.type = 'module';
    m.textContent = 'import "@btgw/' + pack.entry + '";';
    document.body.appendChild(m);
  }

  function fail(e) {
    var hide = document.getElementById('btgw-pack-hide');
    if (hide) hide.remove();
    document.body.textContent = 'Could not load the app: ' + (e && e.message || e) +
      '. The page needs ' + M.core.pack + ' from this device.';
  }

  get(M.core.pack, M.core.v, M.core.bytes).then(boot).catch(fail);
})();
