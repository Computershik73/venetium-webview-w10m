// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// bridge_js.cc -- the page's half of the WinRT bridge (bridge.h): a
// function(host, realm) the engine calls as a document starts. It defines
// the app's objects as globals and builds, for every object the host hands
// out, a JavaScript object of its type as Chakra projected it: methods and
// properties in camel case, events by addEventListener("name") and
// "onname", an asynchronous operation as a Promise (with WinJS's done,
// cancel and a progress callback as then's third argument), vectors with
// indices and length, maps with their keys as properties, DateTime as Date.
// It returns the function that takes the host's messages.
//
// (MSVC takes string literals of up to 16 KB each: the script is in parts.)

#include "bridge.h"

namespace vw_bridge {

namespace {

const char kScript[] =
    R"JS((function (host, realm) {
'use strict';
const ID = Symbol('winrt');
const types = new Map();
const live = new Map();
const pending = new Map();
const fns = new Map();
let nextFn = 1;
const listening = new Map();
const registry = typeof FinalizationRegistry === 'function'
    ? new FinalizationRegistry(rec => { try { send({op: 'release', o: rec.id, n: rec.n}); } catch (e) {} })
    : null;

function fail(r) {
  const e = new Error(r.e || 'Windows Runtime error');
  e.number = r.h | 0;
  e.description = r.e;
  return e;
}
function send(req) {
  const text = host(JSON.stringify(req));
  if (!text) throw new Error('the WebView host did not answer');
  const r = JSON.parse(text);
  if (r.e !== undefined) throw fail(r);
  return r.v;
}
function call(req) { return dec(send(req)); }

function enc(v) {
  if (v === undefined || v === null) return null;
  const t = typeof v;
  if (t === 'boolean' || t === 'number' || t === 'string') return v;
  if (t === 'bigint') return Number(v);
  if (t === 'function') {
    const id = nextFn++;
    fns.set(id, v);
    return {$f: id};
  }
  if (v instanceof Date) return {$d: v.getTime()};
  if (v[ID] !== undefined) return {$o: v[ID]};
  if (Array.isArray(v) || ArrayBuffer.isView(v)) return Array.from(v, enc);
  if (t === 'object') {
    const o = {};
    for (const k of Object.keys(v)) o[k] = enc(v[k]);
    return o;
  }
  return null;
}
function dec(v) {
  if (v === null || typeof v !== 'object') return v;
  if (Array.isArray(v)) return v.map(dec);
  if (v.$o !== undefined) return v.$p ? operation(v) : wrap(v);
  if (v.$d !== undefined) return new Date(v.$d);
  const o = {};
  for (const k of Object.keys(v)) o[k] = dec(v[k]);
  return o;
}

function hidden(o, key, value) {
  Object.defineProperty(o, key, {value: value, configurable: true, writable: true, enumerable: false});
}

function describe(name) {
  let d = types.get(name);
  if (d) return d;
  const r = send({op: 'type', t: name});
  const vectorish = r.c === 'vector' || r.c === 'view';
  const proto = Object.create(vectorish ? Array.prototype : Object.prototype);
  for (const m of r.m) {
    hidden(proto, m, function (...args) {
      return call({op: 'call', o: this[ID], n: m, a: args.map(enc)});
    });
  }
  for (const p of r.p) {
    const n = p[0];
    Object.defineProperty(proto, n, {
      get: function () { return call({op: 'get', o: this[ID], n: n}); },
      set: p[1] ? function (v) { call({op: 'set', o: this[ID], n: n, v: enc(v)}); } : undefined,
      enumerable: true, configurable: true,
    });
  }
  if (r.e.length) {
    const events = new Set(r.e);
    hidden(proto, 'addEventListener', function (type, fn) {
      type = String(type).toLowerCase();
      if (!events.has(type) || typeof fn !== 'function') return;
      const s = slot(this, type);
      if (s.list.indexOf(fn) < 0) s.list.push(fn);
      sync(this, type, s);
    });
    hidden(proto, 'removeEventListener', function (type, fn) {
      type = String(type).toLowerCase();
      const s = peek(this, type);
      if (!s) return;
      const i = s.list.indexOf(fn);
      if (i >= 0) s.list.splice(i, 1);
      sync(this, type, s);
    });
    for (const e of r.e) {
      Object.defineProperty(proto, 'on' + e, {
        get: function () { const s = peek(this, e); return s ? s.on : null; },
        set: function (fn) {
          const s = slot(this, e);
          s.on = typeof fn === 'function' ? fn : null;
          sync(this, e, s);
        },
        enumerable: true, configurable: true,
      });
    }
  }
  if (r.m.indexOf('toString') < 0) {
    hidden(proto, 'toString', function () { return '[object ' + r.n + ']'; });
  }
  if (r.c === 'iterable' || r.c === 'map' || r.c === 'mapview') {
    hidden(proto, Symbol.iterator, function* () {
      const it = this.first();
      while (it.hasCurrent) { yield it.current; it.moveNext(); }
    });
  } else if (r.c === 'iterator') {
    hidden(proto, Symbol.iterator, function* () {
      while (this.hasCurrent) { yield this.current; this.moveNext(); }
    });
  }
  hidden(proto, Symbol.toStringTag, r.n);
  d = {proto: proto, kind: r.c || '', key: r.k || '', name: r.n};
  types.set(name, d);
  return d;
}

const INDEX = /^(0|[1-9][0-9]*)$/;
function vector(o) {
  return new Proxy(o, {
    get: function (t, k, r) {
      if (typeof k === 'string') {
        if (k === 'length') return t.size;
        if (INDEX.test(k)) { const i = +k; return i < t.size ? t.getAt(i) : undefined; }
      } else if (k === Symbol.iterator) {
        return function* () { const n = t.size; for (let i = 0; i < n; i++) yield t.getAt(i); };
      }
      return Reflect.get(t, k, r);
    },
    set: function (t, k, v, r) {
      if (typeof k === 'string' && INDEX.test(k) && typeof t.setAt === 'function') {
        const i = +k;
        if (i < t.size) t.setAt(i, v); else t.append(v);
        return true;
      }
      return Reflect.set(t, k, v, r);
    },
    has: function (t, k) {
      if (typeof k === 'string') {
        if (k === 'length') return true;
        if (INDEX.test(k)) return +k < t.size;
      }
      return Reflect.has(t, k);
    },
  });
}
function map(o) {
  return new Proxy(o, {
    get: function (t, k, r) {
      if (typeof k === 'string' && !(k in t) && t.hasKey(k)) return t.lookup(k);
      return Reflect.get(t, k, r);
    },
    set: function (t, k, v, r) {
      if (typeof k === 'string' && !(k in t) && typeof t.insert === 'function') { t.insert(k, v); return true; }
      return Reflect.set(t, k, v, r);
    },
    has: function (t, k) {
      if (typeof k === 'string' && !(k in t)) return t.hasKey(k);
      return Reflect.has(t, k);
    },
  });
}
)JS"
    R"JS(
function wrap(ref) {
  const id = ref.$o;
  const w = live.get(id);
  const old = w && w.deref();
  if (old) { old[REC].n++; return old; }
  const d = describe(ref.$t);
  let o = Object.create(d.proto);
  hidden(o, ID, id);
  const rec = {id: id, n: 1};
  hidden(o, REC, rec);
  if (d.kind === 'vector' || d.kind === 'view') o = vector(o);
  else if ((d.kind === 'map' || d.kind === 'mapview') && d.key === 'String') o = map(o);
  live.set(id, new WeakRef(o));
  if (registry) registry.register(o, rec);
  return o;
}
const REC = Symbol('winrt-references');

function operation(ref) {
  const id = ref.$o;
  let resolve, reject;
  const p = new Promise(function (a, b) { resolve = a; reject = b; });
  const progress = [];
  pending.set(id, {resolve: resolve, reject: reject, progress: progress});
  const then = p.then;
  hidden(p, ID, id);
  hidden(p, 'then', function (done, error, step) {
    if (typeof step === 'function') progress.push(step);
    return then.call(this, done, error);
  });
  hidden(p, 'done', function (done, error, step) {
    if (typeof step === 'function') progress.push(step);
    then.call(this, done, error || function (e) { setTimeout(function () { throw e; }, 0); });
  });
  hidden(p, 'cancel', function () { try { send({op: 'cancel', o: id}); } catch (e) {} });
  hidden(p, 'close', function () {});
  const rec = {id: id, n: 1};
  if (registry) registry.register(p, rec);
  try {
    send({op: 'await', o: id});
  } catch (e) {
    pending.delete(id);
    reject(e);
  }
  return p;
}

function peek(o, type) {
  const l = listening.get(o[ID]);
  return l ? l.events.get(type) : undefined;
}
function slot(o, type) {
  const id = o[ID];
  let l = listening.get(id);
  if (!l) { l = {obj: o, events: new Map()}; listening.set(id, l); }
  let s = l.events.get(type);
  if (!s) { s = {list: [], on: null, active: false}; l.events.set(type, s); }
  return s;
}
function sync(o, type, s) {
  const want = s.list.length > 0 || !!s.on;
  if (want !== s.active) {
    s.active = want;
    send({op: 'listen', o: o[ID], n: type, on: want});
  }
  if (!want) {
    const l = listening.get(o[ID]);
    if (l) {
      l.events.delete(type);
      if (!l.events.size) listening.delete(o[ID]);
    }
  }
}
function rethrow(e) { setTimeout(function () { throw e; }, 0); }
function fire(m) {
  const l = listening.get(m.o);
  if (!l) return;
  const s = l.events.get(m.n);
  if (!s) return;
  const args = (m.a || []).map(dec);
  let ev = args.length > 1 ? args[args.length - 1] : args[0];
  if (ev === null || ev === undefined || typeof ev !== 'object') ev = {};
  try { Object.defineProperty(ev, 'target', {value: l.obj, configurable: true, writable: true}); } catch (e) {}
  try { Object.defineProperty(ev, 'type', {value: m.n, configurable: true, writable: true}); } catch (e) {}
  try { Object.defineProperty(ev, 'detail', {value: args, configurable: true, writable: true}); } catch (e) {}
  const handlers = (s.on ? [s.on] : []).concat(s.list);
  for (const fn of handlers) {
    try { fn.call(l.obj, ev); } catch (e) { rethrow(e); }
  }
}

function dispatch(text) {
  let m;
  try { m = JSON.parse(text); } catch (e) { return; }
  switch (m.k) {
    case 'done': {
      const w = pending.get(m.o);
      if (!w) return;
      pending.delete(m.o);
      if (m.ok) w.resolve(dec(m.v)); else w.reject(fail(m));
      break;
    }
    case 'progress': {
      const w = pending.get(m.o);
      if (!w) return;
      const v = dec(m.v);
      for (const f of w.progress) { try { f(v); } catch (e) { rethrow(e); } }
      break;
    }
    case 'event':
      fire(m);
      break;
    case 'fn': {
      const f = fns.get(m.f);
      if (f) { try { f.apply(null, (m.a || []).map(dec)); } catch (e) { rethrow(e); } }
      break;
    }
    case 'fnfree':
      fns.delete(m.f);
      break;
  }
}

const globals = call({op: 'globals'});
for (const g of globals) {
  try {
    Object.defineProperty(globalThis, g.n, {value: g.v, writable: true, configurable: true, enumerable: true});
  } catch (e) {}
}
return dispatch;
}))JS";

const char kExtras[] = R"JS((function () {
if (typeof globalThis.setImmediate === 'function') return;
const jobs = new Map(), channel = new MessageChannel();
let next = 1;
channel.port1.onmessage = (e) => {
  const job = jobs.get(e.data);
  if (jobs.delete(e.data)) job();
};
const set = function (f, ...args) {
  const id = next++;
  jobs.set(id, typeof f === 'function' ? () => f(...args) : () => (0, eval)(String(f)));
  channel.port2.postMessage(id);
  return id;
};
const clear = function (id) { jobs.delete(id); };
for (const [name, value] of [['setImmediate', set], ['clearImmediate', clear],
                             ['msSetImmediate', set], ['msClearImmediate', clear]]) {
  Object.defineProperty(globalThis, name, {value, writable: true, configurable: true, enumerable: true});
}
})();
)JS";

}  // namespace

const char* Script() { return kScript; }
const char* Extras() { return kExtras; }

}  // namespace vw_bridge
