// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// page_js.cc -- what every page of a hosted web app gets before its own
// scripts: a function(host, realm), as the engine's bridge calls it
// (venetium_w10m_webview_events::bridge_call); it returns the function that
// takes our messages. The location is the phone's, asked for by wwahost.cc,
// because the engine as a WebView has nobody to ask and refuses; and the
// host is told of the page's theme colour, for the status bar.

namespace vw_webapp {

extern const char kPageScript[] = R"JS((function (host, realm) {
'use strict';
const {stringify, parse} = JSON;
const send = (m) => host(stringify(m));

let shown, canvas;
const tell = () => {
  let color = '';
  for (const m of document.querySelectorAll('meta[name="theme-color"]')) {
    if (m.content && (!m.media || matchMedia(m.media).matches)) { color = m.content; break; }
  }
  if (color) {
    canvas = canvas || document.createElement('canvas').getContext('2d');
    canvas.fillStyle = '#010203';
    canvas.fillStyle = color;
    color = canvas.fillStyle === '#010203' ? '' : canvas.fillStyle;
  }
  if (color !== shown) { shown = color; send({op: 'theme', color}); }
};
document.addEventListener('DOMContentLoaded', () => {
  tell();
  if (document.head) {
    new MutationObserver(tell).observe(document.head,
        {childList: true, subtree: true, attributes: true, attributeFilter: ['content', 'media']});
  }
}, {once: true});

const asked = new Map();
let next = 1;
if (isSecureContext && navigator.geolocation && typeof Geolocation === 'function') {
  const number = (v, otherwise) => {
    v = Number(v);
    return v >= 0 ? Math.min(v, 0x7fffffff) : otherwise;
  };
  const ask = (watch, name, ok, fail, options) => {
    if (typeof ok !== 'function') {
      throw new TypeError(`Failed to execute '${name}' on 'Geolocation': parameter 1 is not of type 'Function'.`);
    }
    const o = options || {}, id = next++;
    asked.set(id, {ok, fail: typeof fail === 'function' ? fail : null, watch});
    send({op: 'geo', id, watch, high: !!o.enableHighAccuracy, age: number(o.maximumAge, 0),
          timeout: o.timeout === undefined ? -1 : number(o.timeout, -1)});
    return id;
  };
  const methods = {
    getCurrentPosition(ok, fail, options) { ask(false, 'getCurrentPosition', ok, fail, options); },
    watchPosition(ok, fail, options) { return ask(true, 'watchPosition', ok, fail, options); },
    clearWatch(id) { if (asked.delete(id)) send({op: 'geo-stop', id}); },
  };
  for (const name of Object.keys(methods)) {
    Object.defineProperty(Geolocation.prototype, name,
                          {value: methods[name], writable: true, configurable: true, enumerable: true});
  }
}
const like = (type, values) => {
  const all = {};
  for (const key of Object.keys(values)) all[key] = {value: values[key], enumerable: true};
  return Object.create(typeof type === 'function' ? type.prototype : Object.prototype, all);
};

return function (text) {
  const m = parse(text), job = asked.get(m.geo);
  if (!job) return;
  if (!job.watch) asked.delete(m.geo);
  if (m.error) {
    if (job.fail) {
      job.fail(like(globalThis.GeolocationPositionError, {code: m.error, message: m.message || ''}));
    }
    return;
  }
  const maybe = (v) => typeof v === 'number' ? v : null;
  const coords = like(globalThis.GeolocationCoordinates, {
    latitude: m.lat, longitude: m.lon, accuracy: m.accuracy, altitude: maybe(m.altitude),
    altitudeAccuracy: maybe(m.altitudeAccuracy), heading: maybe(m.heading), speed: maybe(m.speed)});
  job.ok(like(globalThis.GeolocationPosition, {coords, timestamp: m.time}));
};
}))JS";

}  // namespace vw_webapp
