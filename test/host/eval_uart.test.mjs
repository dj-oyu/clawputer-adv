import assert from 'node:assert/strict';
import { EventEmitter, once } from 'node:events';
import test from 'node:test';
import { createEvalUart } from '../../tools/emu/eval_uart.mjs';

class MockUart extends EventEmitter {
  destroyed = false;

  setEncoding(encoding) {
    assert.equal(encoding, 'utf8');
  }

  write(value) {
    this.emit('command', value);
  }

  destroy() {
    this.destroyed = true;
    this.emit('close');
  }

  reply(tag, properties) {
    this.emit('data', `CPJSON:${JSON.stringify({ tag, ...properties })}\r\n`);
  }
}

test('boot and serialized evaluations distinguish reply tags and unrelated events', async () => {
  const socket = new MockUart();
  const uart = createEvalUart(socket);
  socket.reply('WATCH_NOTIFY');
  assert.equal(uart.ready, false);
  socket.emit('data', 'CPJSON:{bad\nCPJSON:{"tag":"rea');
  socket.emit('data', 'dy"}\n');
  await uart.boot;

  const firstCommand = once(socket, 'command');
  const first = uart.run('日本語');
  const second = uart.run('2');
  assert.deepEqual(await firstCommand, [`EVAL_B64 ${Buffer.from('日本語').toString('base64')}\n`]);
  socket.reply('WATCH_DONE', { output: 'unrelated' });
  const secondCommand = once(socket, 'command');
  socket.reply('EVAL_B64', { output: '日本語' });
  assert.equal((await first).output, '日本語');
  assert.deepEqual(await secondCommand, ['EVAL_B64 Mg==\n']);
  socket.reply('EVAL_B64', { output: '2' });
  assert.equal((await second).output, '2');
});

test('a timeout drains its late reply before the next evaluation is sent', async () => {
  const socket = new MockUart();
  const uart = createEvalUart(socket, { evalTimeout: 20, recoveryTimeout: 200 });
  socket.reply('ready');
  await uart.boot;

  const initial = once(socket, 'command');
  const timeout = assert.rejects(uart.run('1'), { code: 'timeout' });
  const second = uart.run('2');
  assert.deepEqual(await initial, ['EVAL_B64 MQ==\n']);
  assert.deepEqual(await once(socket, 'command'), ['STATE\n']);
  assert.equal(uart.ready, false);
  const next = once(socket, 'command');
  socket.reply('EVAL_B64', { output: 'late' });
  socket.reply('state');
  await timeout;
  assert.deepEqual(await next, ['EVAL_B64 Mg==\n']);
  socket.reply('EVAL_B64', { output: 'fresh' });
  assert.equal((await second).output, 'fresh');
});

test('an unanswered recovery leaves the UART unavailable for queued requests', async () => {
  const socket = new MockUart();
  const uart = createEvalUart(socket, { evalTimeout: 10, recoveryTimeout: 10 });
  socket.reply('ready');
  await uart.boot;

  const written = [];
  socket.on('command', (cmd) => written.push(cmd));
  await Promise.all([
    assert.rejects(uart.run('1'), { code: 'timeout' }),
    assert.rejects(uart.run('2'), { code: 'disconnected' }),
  ]);
  assert.deepEqual(written, ['EVAL_B64 MQ==\n', 'STATE\n']);
  assert.equal(socket.destroyed, true);
  assert.equal(uart.ready, false);
});

test('UART close fails the outstanding request immediately', async () => {
  const socket = new MockUart();
  const uart = createEvalUart(socket);
  socket.reply('ready');
  await uart.boot;

  const written = once(socket, 'command');
  const failed = assert.rejects(uart.run('1'), { code: 'disconnected' });
  await written;
  socket.destroy();
  await failed;
  assert.equal(uart.ready, false);
});
