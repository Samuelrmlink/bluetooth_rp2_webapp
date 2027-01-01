import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createJobs, lineOf, lineParts, ringOf, fileLine, jobError, byteLine } from '../../js/editor/jobs.js';
import { JobList } from '../../js/editor/joblist.js';

const text = (jobs) => jobs.items.map(lineOf);

test('the ring is the oldest running job, and the centre count includes finished jobs', () => {
  const jobs = createJobs();
  assert.deepEqual(ringOf(jobs.items), { progress: 1, count: 0, showCount: false, visible: false });
  const a = jobs.start({ title: 'Opening a' });
  jobs.update(a, { progress: 0.4 });
  assert.equal(ringOf(jobs.items).progress, 0.4);
  assert.equal(ringOf(jobs.items).showCount, false);
  assert.equal(ringOf(jobs.items).count, 1);
  const b = jobs.start({ title: 'Uploading b' });
  jobs.update(b, { progress: 0.9 });
  const ring = ringOf(jobs.items);
  assert.equal(ring.progress, 0.4);
  assert.equal(ring.showCount, true);
  assert.equal(ring.count, 2);
  jobs.finish(a);
  assert.equal(ringOf(jobs.items).progress, 0.9);
  assert.equal(ringOf(jobs.items).count, 2);
  jobs.finish(b);
  assert.equal(ringOf(jobs.items).progress, 1);
  assert.equal(ringOf(jobs.items).visible, true);
});

test('a finished job stays until it is dismissed, and clear leaves a running one', () => {
  const jobs = createJobs();
  const a = jobs.start({ title: 'Opening a' });
  const b = jobs.start({ title: 'Opening b' });
  jobs.finish(a);
  jobs.dismiss(b);
  assert.deepEqual(jobs.items.map((j) => j.id), [a, b]);
  jobs.dismiss(a);
  assert.deepEqual(jobs.items.map((j) => j.id), [b]);
  jobs.finish(b);
  const c = jobs.start({ title: 'Still going' });
  jobs.clearDone();
  assert.deepEqual(jobs.items.map((j) => j.id), [c]);
  assert.equal(jobs.items[0].state, 'run');
});

test('abort says Aborting until the work stops, then Aborted, and finish twice is a no-op', () => {
  const jobs = createJobs();
  let stopped = 0;
  const id = jobs.start({ title: 'Downloading lua/', onAbort: () => { stopped++; } });
  jobs.update(id, { line: 'Adding lua/a.lua · 2 of 9', progress: 0.2 });
  jobs.requestAbort(id);
  assert.equal(stopped, 1);
  assert.equal(jobs.items[0].state, 'aborting');
  assert.equal(text(jobs)[0], 'Adding lua/a.lua · 2 of 9 · Aborting');
  jobs.requestAbort(id);
  assert.equal(stopped, 1);
  jobs.finish(id, { aborted: true });
  assert.equal(jobs.items[0].state, 'aborted');
  assert.equal(text(jobs)[0], 'Adding lua/a.lua · 2 of 9 · Aborted');
  jobs.finish(id);
  assert.equal(jobs.items[0].state, 'aborted');
  jobs.dismiss(id);
  assert.equal(jobs.items.length, 0);
});

test('a failure names the reason and stays until it is dismissed', () => {
  const jobs = createJobs();
  const id = jobs.start({ title: 'Opening anker.m33.dis' });
  jobs.finish(id, { error: 'unreachable' });
  assert.equal(text(jobs)[0], 'Opening anker.m33.dis · unreachable');
  assert.equal(jobError('unreachable'), 'The device did not answer.');
  assert.equal(jobError('disconnected'), 'The device did not answer.');
  assert.equal(jobError('write failed'), 'write failed');
  assert.equal(ringOf(jobs.items).progress, 1);
  jobs.dismiss(id);
  assert.equal(jobs.items.length, 0);
});

test('HTTP and WebSocket transfers name the transport in the tail', () => {
  const http = byteLine('Downloading', 'lua/main.lua', 12 * 1024, 1024 * 1024, 'HTTP');
  const ws = byteLine('Downloading', 'lua/main.lua', 12 * 1024, 1024 * 1024, 'WebSocket');
  assert.equal(lineParts({ line: http, state: 'run' }).head, 'Downloading lua/main.lua');
  assert.equal(lineParts({ line: http, state: 'run' }).tail, 'HTTP · 12.0 KB of 1.00 MB');
  assert.equal(lineParts({ line: ws, state: 'run' }).tail, 'WebSocket · 12.0 KB of 1.00 MB');
  const jobs = createJobs();
  let stopped = 0;
  const id = jobs.start({ title: 'Downloading lua/main.lua', onAbort: () => { stopped++; } });
  jobs.update(id, { line: ws, progress: 0.01 });
  jobs.requestAbort(id);
  assert.equal(stopped, 1);
  assert.equal(jobs.items[0].state, 'aborting');
  assert.equal(lineParts(jobs.items[0]).head, 'Downloading lua/main.lua');
  assert.match(lineParts(jobs.items[0]).tail, /WebSocket/);
});

test('a long name clips and the progress stays in the tail', () => {
  const jobs = createJobs();
  const id = jobs.start({ title: 'Opening anker.m33.dis' });
  jobs.update(id, { line: 'Opening anker.m33.dis · 4.0 KB of 1.50 MB' });
  assert.deepEqual(lineParts(jobs.items[0]), {
    head: 'Opening anker.m33.dis',
    tail: '4.0 KB of 1.50 MB',
  });
  jobs.requestAbort(id);
  assert.deepEqual(lineParts(jobs.items[0]), {
    head: 'Opening anker.m33.dis',
    tail: '4.0 KB of 1.50 MB · Aborting',
  });
  assert.equal(lineOf(jobs.items[0]), 'Opening anker.m33.dis · 4.0 KB of 1.50 MB · Aborting');
});

function el(tag) {
  const node = {
    tagName: String(tag).toUpperCase(),
    nodeType: 1,
    className: '',
    id: '',
    _text: '',
    children: [],
    dataset: {},
    style: {},
    hidden: false,
    disabled: false,
    attributes: {},
    parentNode: null,
    listeners: {},
    setAttribute(k, v) {
      this.attributes[k] = String(v);
      if (k === 'class') this.className = String(v);
      else if (k === 'id') this.id = String(v);
      else if (k === 'hidden') this.hidden = true;
      else if (k.startsWith('data-')) {
        const prop = k.slice(5).replace(/-([a-z])/g, (_, c) => c.toUpperCase());
        this.dataset[prop] = String(v);
      }
    },
    getAttribute(k) { return Object.prototype.hasOwnProperty.call(this.attributes, k) ? this.attributes[k] : null; },
    removeAttribute(k) { delete this.attributes[k]; },
    addEventListener(type, fn) { (this.listeners[type] ||= []).push(fn); },
    removeEventListener() {},
    appendChild(kid) {
      kid.parentNode = this;
      this.children.push(kid);
      return kid;
    },
    querySelector(sel) { return queryAll(this, sel)[0] || null; },
    querySelectorAll(sel) { return queryAll(this, sel); },
    closest(sel) {
      let n = this;
      while (n) {
        if (matches(n, sel)) return n;
        n = n.parentNode;
      }
      return null;
    },
    contains(other) {
      if (!other) return false;
      if (other === this) return true;
      return this.children.some((c) => c.contains?.(other));
    },
    getBoundingClientRect() { return { left: 0, top: 0, width: 240, height: 80 }; },
    setPointerCapture() {},
    focus() {},
    click() {
      const ev = {
        target: this,
        preventDefault() {},
        stopPropagation() { ev.stopped = true; },
      };
      let n = this;
      while (n && !ev.stopped) {
        for (const fn of n.listeners?.click || []) fn(ev);
        n = n.parentNode;
      }
    },
  };
  node.classList = {
    add(...cs) {
      const set = new Set(node.className.split(/\s+/).filter(Boolean));
      for (const c of cs) set.add(c);
      node.className = [...set].join(' ');
    },
    remove(...cs) {
      const drop = new Set(cs);
      node.className = node.className.split(/\s+/).filter((c) => c && !drop.has(c)).join(' ');
    },
    toggle(c, force) {
      const on = force === undefined ? !node.classList.contains(c) : Boolean(force);
      if (on) node.classList.add(c);
      else node.classList.remove(c);
      return on;
    },
    contains(c) { return node.className.split(/\s+/).includes(c); },
  };
  Object.defineProperty(node, 'textContent', {
    get() { return node._text; },
    set(v) { node._text = String(v); node.children = []; },
  });
  Object.defineProperty(node, 'innerHTML', {
    set(html) {
      node.children = [];
      for (const kid of parseHtml(html)) node.appendChild(kid);
    },
    get() { return ''; },
  });
  return node;
}

function matches(node, sel) {
  if (!node || node.nodeType !== 1) return false;
  if (sel.startsWith('.')) return node.className.split(/\s+/).includes(sel.slice(1));
  if (sel.startsWith('[') && sel.endsWith(']')) return node.getAttribute(sel.slice(1, -1)) != null;
  return node.tagName === sel.toUpperCase();
}

function queryAll(root, sel) {
  const out = [];
  const walk = (n) => {
    for (const kid of n.children || []) {
      if (matches(kid, sel)) out.push(kid);
      walk(kid);
    }
  };
  walk(root);
  return out;
}

function decode(s) {
  return s.replace(/&times;/g, '×').replace(/&quot;/g, '"').replace(/&gt;/g, '>')
    .replace(/&lt;/g, '<').replace(/&amp;/g, '&');
}

function parseHtml(html) {
  const roots = [];
  const stack = [{ appendChild(kid) { roots.push(kid); } }];
  const re = /<!--[\s\S]*?-->|<\/([a-zA-Z0-9]+)>|<([a-zA-Z0-9]+)([^>]*)>|([^<]+)/g;
  let m;
  while ((m = re.exec(html))) {
    if (m[0].startsWith('<!--')) continue;
    if (m[1]) {
      if (stack.length > 1) stack.pop();
      continue;
    }
    if (m[2]) {
      const node = el(m[2]);
      const attrs = m[3] || '';
      for (const am of attrs.matchAll(/([:@a-zA-Z0-9_-]+)(?:\s*=\s*"([^"]*)"|\s*=\s*'([^']*)')?/g)) {
        if (am[1] === '/') continue;
        node.setAttribute(am[1], decode(am[2] ?? am[3] ?? ''));
      }
      stack[stack.length - 1].appendChild(node);
      const self = /\/\s*$/.test(attrs) || /^(hr|br|img|input|meta|link)$/i.test(m[2]);
      if (!self) stack.push(node);
      continue;
    }
    const text = decode(m[4]);
    if (text) stack[stack.length - 1]._text = `${stack[stack.length - 1]._text || ''}${text}`;
  }
  return roots;
}

function jobsDom() {
  const btn = el('button');
  btn.id = 'jobs-btn';
  btn.innerHTML = '<svg><circle class="jobs-arc"></circle></svg><span class="jobs-count"></span>';
  globalThis.document = {
    body: el('body'),
    activeElement: null,
    createElement: (tag) => el(tag),
    getElementById: (id) => (id === 'jobs-btn' ? btn : null),
  };
  globalThis.window = {
    matchMedia() { return { matches: false, addEventListener() {} }; },
    addEventListener() {},
    innerWidth: 1200,
    innerHeight: 800,
  };
  const app = { registerDialog: (d) => d };
  return { app };
}

function makeClock(start = 10000) {
  let t = start;
  let nextId = 1;
  const timers = new Map();
  return {
    now: () => t,
    setTimeout: (fn, ms) => {
      const id = nextId++;
      timers.set(id, { fn, at: t + Math.max(0, ms || 0) });
      return id;
    },
    clearTimeout: (id) => { timers.delete(id); },
    advance(ms) {
      const target = t + ms;
      while (true) {
        let bestId = null;
        let bestAt = Infinity;
        for (const [id, entry] of timers) {
          if (entry.at <= target && entry.at < bestAt) {
            bestAt = entry.at;
            bestId = id;
          }
        }
        if (bestId == null) break;
        const entry = timers.get(bestId);
        timers.delete(bestId);
        t = entry.at;
        entry.fn();
      }
      t = target;
    },
    pendingCount: () => timers.size,
  };
}

test('progress updates leave the Abort button in place, and a click still aborts', () => {
  const { app } = jobsDom();
  const clock = makeClock();
  const jobs = createJobs({ now: clock.now });
  const view = new JobList(app, jobs, clock);
  const a = jobs.start({ title: 'Opening anker.m33.dis' });
  const b = jobs.start({ title: 'Opening other.txt' });
  jobs.update(a, { line: 'Opening anker.m33.dis · 4.0 KB of 1.50 MB', progress: 0.2 });
  jobs.update(b, { line: 'Opening other.txt · 1 KB', progress: 0.1 });
  const buttons = () => [...view.list.querySelectorAll('.jobs-abort')];
  const [first, second] = buttons();
  assert.equal(buttons().length, 2);
  jobs.update(a, { line: 'Opening anker.m33.dis · 8.0 KB of 1.50 MB', progress: 0.5 });
  assert.equal(buttons()[0], first);
  assert.equal(buttons()[1], second);
  assert.equal(view.list.querySelector('.jobs-tail').textContent, '8.0 KB of 1.50 MB');
  first.click();
  assert.equal(jobs.items[0].state, 'aborting');
  assert.equal(view.list.querySelectorAll('.jobs-abort').length, 1);
  assert.match(view.list.querySelector('.jobs-tail').textContent, /Aborting/);
});

test('an archive line names the file, and a large file says how far the stream is', () => {
  assert.equal(fileLine('pex/a.lua', { index: 3, total: 12, size: 400 }), 'Adding pex/a.lua · 3 of 12');
  assert.equal(
    fileLine('pex/anker.m33.dis', { index: 3, total: 12, got: 1200000, size: 4 * 1024 * 1024 }),
    'Adding pex/anker.m33.dis · 1.14 MB of 4.00 MB · 3 of 12',
  );
});

test('Operations rows omit progress bars for <1s and completed jobs, and show indeterminate/determinate bars after 1s', () => {
  const { app } = jobsDom();
  const clock = makeClock();
  const jobs = createJobs({ now: clock.now });
  const view = new JobList(app, jobs, clock);
  const id = jobs.start({ title: 'Exporting 022862-b3664_3.csv' });

  // Under 1s -> NO progress bar yet
  assert.equal(view.list.querySelector('.jobs-bar'), null, 'No progress bar before 1 second');
  clock.advance(900);
  assert.equal(view.list.querySelector('.jobs-bar'), null, 'Still no progress bar at 900 ms');

  // Crossing 1s -> indeterminate travelling dots appear automatically via timer
  clock.advance(100);
  let bar = view.list.querySelector('.jobs-bar');
  assert.ok(bar, 'Progress bar rendered once running >= 1s');
  assert.ok(bar.classList.contains('is-indeterminate'), 'Starts indeterminate when progress is 0');
  assert.ok(view.list.querySelector('.jobs-dots'), 'Indeterminate travelling dots rendered');

  // Known progress -> switches to determinate width
  jobs.update(id, { line: 'Exporting 022862-b3664_3.csv · 45% · 1200 pts', progress: 0.45 });
  bar = view.list.querySelector('.jobs-bar');
  assert.equal(bar.classList.contains('is-indeterminate'), false, 'Determinate progress clears is-indeterminate');
  assert.equal(bar.getAttribute('aria-valuenow'), '45');
  assert.equal(view.list.querySelector('.jobs-tail').textContent, '45% · 1200 pts');

  // Subsequent determinate tick updates .jobs-bar-fill width in place without rebuilding DOM
  const abortBtn = view.list.querySelector('.jobs-abort');
  jobs.update(id, { line: 'Exporting 022862-b3664_3.csv · 72% · 2400 pts', progress: 0.72 });
  assert.equal(view.list.querySelector('.jobs-abort'), abortBtn, 'In-place update preserves Abort button');
  assert.equal(view.list.querySelector('.jobs-bar-fill').style.width, '72%');
  assert.equal(view.list.querySelector('.jobs-bar').getAttribute('aria-valuenow'), '72');

  // Explicit indeterminate during unknown-length PD paging
  jobs.update(id, { line: 'Exporting 022862-b3664_3.csv · PD 450 events', indeterminate: true });
  bar = view.list.querySelector('.jobs-bar');
  assert.equal(bar.classList.contains('is-indeterminate'), true, 'Explicit indeterminate re-enables travelling dots');
  assert.equal(view.list.querySelector('.jobs-tail').textContent, 'PD 450 events');

  // Finish -> Done row highlighted (.is-done) with NO progress bar
  jobs.update(id, { line: 'Exporting 022862-b3664_3.csv · 1200 rows', progress: 1 });
  jobs.finish(id);
  const row = view.list.querySelector('.jobs-row');
  assert.ok(row.classList.contains('is-done'), 'Completed job gets .is-done highlight class');
  assert.equal(view.list.querySelector('.jobs-bar'), null, 'Completed job omits progress bar');
  assert.match(view.list.querySelector('.jobs-tail').textContent, /1200 rows · Done/);

  // Failed & aborted jobs also omit progress bars even after running > 1s
  const f = jobs.start({ title: 'Failing op' });
  clock.advance(1200);
  assert.ok(view.list.querySelector('.jobs-bar'), 'Active second job shows bar after 1s');
  jobs.finish(f, { error: 'network' });
  assert.equal(view.list.querySelector('.jobs-bar'), null, 'Failed job omits progress bar');
});

test('Operations modal auto-open (start/finish) and auto-dismiss apply only to auto-opened modals, never manually opened ones', () => {
  const { app } = jobsDom();
  app.prefs = {
    opsAutoOpenStart: false,
    opsAutoOpenFinish: true,
    opsAutoDismiss: true,
    opsAutoDismissSec: 3,
  };
  const clock = makeClock();
  const jobs = createJobs({ now: clock.now });
  const view = new JobList(app, jobs, clock);

  // 1. opsAutoOpenStart=false -> stays closed when operation starts
  const a = jobs.start({ title: 'Background export' });
  assert.equal(view.dlg.isOpen, false, 'Does not auto-open on start when opsAutoOpenStart is false');

  // 2. opsAutoOpenFinish=true -> auto-opens when operation finishes
  jobs.finish(a);
  assert.equal(view.dlg.isOpen, true, 'Auto-opens on finish when opsAutoOpenFinish is true');

  // 3. Auto-dismisses after configured delay (3s) when auto-opened
  clock.advance(2900);
  assert.equal(view.dlg.isOpen, true, 'Still open just before auto-dismiss delay');
  clock.advance(100);
  assert.equal(view.dlg.isOpen, false, 'Auto-dismisses after 3s when opened automatically');

  // 4. Starting a new job before auto-dismiss fires cancels auto-dismiss until it also finishes
  app.prefs.opsAutoOpenStart = true;
  const b = jobs.start({ title: 'First task' });
  assert.equal(view.dlg.isOpen, true, 'Auto-opens on start when opsAutoOpenStart is true');
  jobs.finish(b);
  clock.advance(1500);
  const c = jobs.start({ title: 'Second task' });
  clock.advance(5000);
  assert.equal(view.dlg.isOpen, true, 'Auto-dismiss stays cancelled while another task is running');
  jobs.finish(c);
  clock.advance(2900);
  assert.equal(view.dlg.isOpen, true);
  clock.advance(100);
  assert.equal(view.dlg.isOpen, false, 'Auto-dismisses 3s after final task finishes');

  // 5. Manually opened modal NEVER auto-dismisses
  view.toggle();
  assert.equal(view.dlg.isOpen, true, 'Manually opened via toggle()');
  const d = jobs.start({ title: 'Manual-open task' });
  jobs.finish(d);
  clock.advance(10000);
  assert.equal(view.dlg.isOpen, true, 'Manually opened Operations modal MUST NOT auto-dismiss');
});
