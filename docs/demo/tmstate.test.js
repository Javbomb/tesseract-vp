/* Run: node docs/demo/tmstate.test.js
   Pulls tmState() out of index.html and checks what the page says for HDR10 playback. */
const assert = require('assert');
const src = require('fs').readFileSync(__dirname + '/index.html', 'utf8');
const body = src.match(/function tmState\(\) \{[\s\S]*?\n\}/)[0];

function state(params, live) {
  const ctx = {
    connected: true, params, liveVideo: () => live,
    info: { playing: true, input: { hdr: 'HDR10', width: 3840, height: 2160, fps: 23.976 } },
    srcIn: (i) => i.input,
  };
  return new Function(...Object.keys(ctx), body + '; return tmState();')(...Object.values(ctx));
}

assert.strictEqual(state({ out_hdr: 2 }, false).short, 'pass', 'HDR passthrough is not "paused"');
assert.doesNotMatch(state({ out_hdr: 2 }, false).text, /paused|on hold/i);
assert.strictEqual(state({ out_hdr: 1 }, false).short, 'paused', 'tone mapping out, no frames: still paused');
assert.strictEqual(state({ out_hdr: 1 }, true).short, 'on');
console.log('ok');
