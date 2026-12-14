import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';

const html = fs.readFileSync(new URL('../../mock/clawputer_mock.html', import.meta.url), 'utf8');
const code = [...html.matchAll(/<script>([\s\S]+?)<\/script>/g)].at(-1)[1];
const nextFrames = [];
const windowListeners = new Map();
const elements = new Map();
const canvases = new Map();
function element(id) {
  if (!elements.has(id)) {
    const canvas = {
      createImageData: (width, height) => ({width, height, data: new Uint8ClampedArray(4 * width * height)}),
      putImageData: image => canvases.set(id, image),
      clearRect() {},
    };
    elements.set(id, {style: {}, appendChild() {}, classList: {toggle() {}, add() {}, remove() {}},
      getContext: () => canvas, addEventListener() {}});
  }
  return elements.get(id);
}
const sent = [];
let connection;
class WebSocket {
  readyState = 1;
  constructor() { connection = this; }
  send(command) { sent.push(command); }
}
const g = {
  document: {getElementById: element, createElement: () => element('node'),
    querySelectorAll: () => [], addEventListener() {}},
  location: {protocol: 'http:', host: 'localhost:18816'},
  WebSocket, performance, atob, setTimeout, clearTimeout,
  requestAnimationFrame: cb => nextFrames.push(cb),
  addEventListener: (type, listener) => windowListeners.set(type, listener),
};
g.window = g;
vm.runInNewContext(code, g);
g.toggleEmuBridge();
connection.onopen();
g.toggleMuFb();
function message(event) { connection.onmessage({data: JSON.stringify(event)}); }
const state = {tag: 'state', applied: true, safety: true, screen: 'home'};
message({...state, ext_lcd: false});
g.toggleExtLcd();
assert.equal(sent.at(-1), 'TOGGLE_EXT_LCD');
message({...state, ext_lcd: true});
message({tag: 'fb', x: 0, y: 0, w: 1, h: 1, b64: Buffer.from([0x1f, 0]).toString('base64')});
message({tag: 'fb_ext', x: 0, y: 0, w: 1, h: 1, b64: Buffer.from([0, 0xf8]).toString('base64')});
nextFrames.shift()(performance.now());
assert.equal(canvases.get('canvas2d').width, 240);
assert.equal(canvases.get('canvasMsp').width, 320);
assert.deepEqual(Array.from(canvases.get('canvas2d').data.slice(0, 4)), [0, 0, 255, 255]);
assert.deepEqual(Array.from(canvases.get('canvasMsp').data.slice(0, 4)), [255, 0, 0, 255]);
message({...state, ext_lcd: false});
assert.equal(canvases.get('canvasMsp').data[3], 0);

const keydown = windowListeners.get('keydown');
function typeKey(key, options = {}) {
  let consumed = false;
  keydown({key, ...options, preventDefault() { consumed = true; }});
  return consumed;
}
assert.equal(typeKey('n'), true);
assert.equal(sent.at(-1), 'KEY CHAR 110');
assert.equal(typeKey('N', {shiftKey: true}), true);
assert.equal(sent.at(-1), 'KEY CHAR 78');
g.document.activeElement = element('agentInput');
const beforeInput = sent.length;
assert.equal(typeKey('n'), false);
assert.equal(sent.length, beforeInput);
g.document.activeElement = undefined;
message({...state, screen: 'note'});
assert.equal(typeKey('j', {altKey: true}), true);
assert.equal(sent.at(-1), 'KEY IME');
const beforeImeRepeat = sent.length;
typeKey('j', {altKey: true, repeat: true});
assert.equal(sent.length, beforeImeRepeat);
assert.equal(typeKey('F5'), true);
assert.equal(sent.at(-1), 'KEY RUN');
assert.equal(typeKey('Enter', {ctrlKey: true}), true);
assert.equal(sent.at(-1), 'KEY RUN');
assert.equal(typeKey('Enter', {shiftKey: true}), true);
assert.equal(sent.at(-1), 'KEY RUNNEXT');
assert.equal(typeKey('='), true);
assert.equal(sent.at(-1), 'KEY CHAR 61');
assert.equal(typeKey('Home'), true);
assert.equal(sent.at(-1), 'KEY HOME');
assert.equal(typeKey('ArrowDown', {ctrlKey: true}), true);
assert.equal(sent.at(-1), 'KEY JUMPDN');
assert.equal(typeKey('s', {ctrlKey: true}), true);
assert.equal(sent.at(-1), 'KEY SAVE');
for (const [ch, cmd] of [['i','NAMES'],['n','NEW'],['r','JSRESET']]) {
  assert.equal(typeKey(ch, {ctrlKey:true}), true);
  assert.equal(sent.at(-1), 'KEY ' + cmd);
}
g.runNoteCell(false);
assert.equal(sent.at(-1), 'KEY RUN');
console.log('Mock canvas routing, Agent note shortcut and note execution shortcuts passed');
