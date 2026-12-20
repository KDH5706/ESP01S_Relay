// Run with node tests/events.cjs. No network, real timers or board required.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const code = fs.readFileSync('data/script.js', 'utf8');
const tick = () => new Promise(resolve => setImmediate(resolve));
const status = state => ({
  relay: { state, gpio: 3, inching: {} },
  wifi: {}, system: { uptime: 10 }, configRevision: 0, scanRevision: 0
});

function setup(sse = true) {
  const nodes = {}, intervals = {}, timers = new Map(), requests = [], sources = [];
  const get = id => nodes[id] ??= {
    value: '', querySelectorAll: () => [], addEventListener() {},
    classList: { add() {}, remove() {}, toggle() {} }
  };
  class Source {
    constructor(url) {
      assert.equal(url, '/api/events');
      sources.push(this);
    }
    addEventListener(name, fn) { this[name] = fn; }
    close() { this.closed = true; }
    emit(name, payload) { this[name]({ data: JSON.stringify(payload) }); }
  }
  const context = {
    document: {
      getElementById: get, querySelectorAll: () => [], addEventListener() {},
      documentElement: get('root')
    },
    localStorage: { getItem() {} }, performance, AbortController,
    EventSource: sse ? Source : undefined,
    clearInterval() {},
    setInterval(fn, ms) { intervals[ms] = fn; },
    setTimeout(fn, ms) { timers.set(fn, ms); return fn; },
    clearTimeout(fn) { timers.delete(fn); },
    fetch(url, options) {
      return new Promise(resolve => requests.push({
        url, options, reply: (data, status = 200) => resolve({ ok: status >= 200 && status < 300, status, json: async () => data })
      }));
    }
  };
  context.window = context;
  vm.runInNewContext(code, context);
  return {
    nodes, intervals, requests, sources,
    fire(ms) {
      const fn = [...timers.keys()].find(key => timers.get(key) === ms);
      assert.ok(fn, 'expected timeout ' + ms);
      timers.delete(fn);
      fn();
    }
  };
}

(async () => {
  const { nodes, intervals, requests, sources, fire } = setup();
  const first = sources[0];
  first.emit('snapshot', status(true));
  assert.equal(requests[0].url, '/api/status');
  requests[0].reply(status(false));
  await tick();
  assert.equal(nodes.state.textContent, 'ON', 'late REST response must be ignored');
  intervals[5000]();
  assert.equal(requests.length, 1, 'no polling on a live stream');
  first.emit('relay', status(false));
  assert.equal(nodes.state.textContent, 'OFF');
  first.onerror();
  assert.ok(first.closed);
  requests[1].reply(status(true));
  await tick();
  assert.match(nodes.connection.textContent, /REST/);
  fire(15000);
  sources[1].emit('snapshot', status(false));
  first.emit('relay', status(true));
  assert.equal(nodes.state.textContent, 'OFF');
  assert.match(nodes.connection.textContent, /SSE/);
  const on = nodes.on.onclick();
  const off = nodes.off.onclick();
  assert.equal(requests[2].options.body, '{"state":true}');
  requests[2].reply({success:true});
  await tick();
  assert.equal(requests[3].options.body, '{"state":false}');
  requests[3].reply({success:true});
  await Promise.all([on, off]);
  sources[1].emit('heartbeat', status(false));
  fire(35000);
  assert.ok(sources[1].closed);
  assert.equal(requests[4].url, '/api/status');
  const legacy = setup(false);
  legacy.requests[0].reply(status(false));
  await tick();
  legacy.intervals[5000]();
  assert.equal(legacy.requests.length, 2);
  const conflict = setup();
  conflict.sources[0].emit('snapshot', status(false));
  conflict.requests[0].reply(status(false));
  await tick();
  const conflictOn = conflict.nodes.on.onclick();
  conflict.requests[1].reply({success:false, message:'ON superseded by OFF'}, 409);
  await conflictOn;
  assert.match(conflict.nodes.toast.textContent, /409.*ON superseded by OFF/);
  console.log('PASS: snapshot, stale REST, relay, fallback, reconnect, ON/OFF order, heartbeat timeout, no SSE, HTTP conflict detail');
})().catch(error => { console.error(error); process.exitCode = 1; });
