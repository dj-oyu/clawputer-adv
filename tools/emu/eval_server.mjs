#!/usr/bin/env node
// Blindfolded HTTP -> ESP32-S3 QEMU (esp-emu) QuickJS eval server.
// Usage: node tools/emu/eval_server.mjs <qemu-system-xtensa.exe> <qemu_flash.bin> <log_dir> [port=18766]

import { spawn } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import path from 'node:path';
import { createEvalUart } from './eval_uart.mjs';

const [qemuExe, flashBin, logDir, portArg] = process.argv.slice(2);
const port = Number(portArg || 18766);
const maxBodyBytes = 32 * 1024;
const maxCodeBytes = 4095; // main.c reserves one byte for the UTF-8 source terminator.

if (!qemuExe || !flashBin || !logDir || !Number.isInteger(port) || port < 0 || port > 65535) {
  console.error('Usage: node eval_server.mjs <qemu.exe> <qemu_flash.bin> <log_dir> [port]');
  process.exit(1);
}
fs.mkdirSync(logDir, { recursive: true });

function pickFreePort() {
  return new Promise((resolve, reject) => {
    const s = net.createServer();
    s.listen(0, '127.0.0.1', () => {
      const p = s.address().port;
      s.close(() => resolve(p));
    });
    s.on('error', reject);
  });
}

function connectTcpWithRetry(portNum, retries = 80) {
  return new Promise((resolve, reject) => {
    const attempt = (left) => {
      const sock = net.createConnection({ host: '127.0.0.1', port: portNum }, () => resolve(sock));
      sock.on('error', (err) => {
        sock.destroy();
        if (left <= 0) reject(err);
        else setTimeout(() => attempt(left - 1), 100);
      });
    };
    attempt(retries);
  });
}

const serialPort = await pickFreePort();
const msysBins = ['C:\\msys64\\mingw64\\bin', 'C:\\msys64\\ucrt64\\bin'].filter((p) => fs.existsSync(p));
const qemuEnv = { ...process.env, PATH: [...msysBins, process.env.PATH || ''].join(path.delimiter) };

const qemu = spawn(
  qemuExe,
  [
    '-nographic',
    '-machine', 'esp32s3',
    '-drive', `file=${flashBin},if=mtd,format=raw`,
    '-global', 'driver=timer.esp32s3.timg,property=wdt_disable,value=true',
    '-serial', `tcp:127.0.0.1:${serialPort},server=on,wait=on`,
  ],
  { stdio: ['ignore', 'ignore', 'inherit'], env: qemuEnv }
);
qemu.on('error', (error) => {
  console.error(`[eval_server] Cannot start QEMU: ${error.message}`);
  process.exit(1);
});
qemu.on('exit', (code) => {
  console.log(`[eval_server] QEMU exited (${code})`);
  process.exit(code ?? 1);
});
process.on('exit', () => qemu.kill());

const uart = createEvalUart(await connectTcpWithRetry(serialPort));
const ready = await uart.boot;
console.log(`[eval_server] QEMU ready: free=${ready.heap_free} safety=${ready.safety}`);

async function runOnQemu(code, run) {
  const res = await uart.run(code);
  const rec = {
    ts: new Date().toISOString(),
    run,
    code,
    ok: !!res.ok,
    output: res.output ?? '',
    stdout: res.stdout ?? '',
    elapsed_ms: res.elapsed_ms ?? 0,
    qjs_mem: res.qjs_mem ?? 0,
    qjs_backing_peak: res.qjs_backing_peak ?? 0,
    qjs_backing_retained: res.qjs_backing_retained ?? 0,
    heap_free: res.heap_free ?? 0,
    heap_largest: res.heap_largest ?? 0,
    pin_blocked: res.pin_blocked ?? 0,
    safety: !!res.safety,
  };
  const logFile = path.join(logDir, `${run.replace(/[^A-Za-z0-9_-]/g, '_')}.jsonl`);
  fs.appendFileSync(logFile, JSON.stringify(rec) + '\n', 'utf8');
  return rec;
}

function json(res, status, payload) {
  res.writeHead(status, { 'Content-Type': 'application/json; charset=utf-8' });
  res.end(JSON.stringify(payload));
}

function readPayload(body, contentType) {
  const jsonRequest = contentType?.split(';', 1)[0].trim().toLowerCase() === 'application/json';
  let parsed;
  if (jsonRequest || body.trimStart().startsWith('{')) {
    try {
      parsed = JSON.parse(body);
    } catch (err) {
      if (jsonRequest) throw err;
    }
  }
  if (!jsonRequest && !(parsed && typeof parsed === 'object' && ('code' in parsed || 'run' in parsed))) {
    return { code: body, run: 'default' };
  }
  if (typeof parsed?.code !== 'string' || (parsed.run != null && typeof parsed.run !== 'string')) {
    throw new TypeError('Expected a JSON object with a string code and optional string run');
  }
  return { code: parsed.code, run: parsed.run || 'default' };
}

const server = http.createServer((req, res) => {
  if (req.method === 'GET' && req.url === '/health') {
    json(res, uart.ready ? 200 : 503, { ok: uart.ready });
    return;
  }
  if (req.method === 'POST' && req.url.split('?', 1)[0] === '/eval') {
    let size = 0;
    const chunks = [];
    req.on('data', (chunk) => {
      if (size > maxBodyBytes) return;
      size += chunk.length;
      if (size <= maxBodyBytes) chunks.push(chunk);
      else {
        chunks.length = 0;
        json(res, 413, { ok: false, output: `Request exceeds ${maxBodyBytes} bytes` });
      }
    });
    req.on('error', () => res.destroy());
    req.on('end', async () => {
      if (size > maxBodyBytes) return;
      let payload;
      try {
        payload = readPayload(Buffer.concat(chunks).toString('utf8'), req.headers['content-type']);
      } catch (error) {
        json(res, 400, { ok: false, output: error.message });
        return;
      }
      if (Buffer.byteLength(payload.code) > maxCodeBytes) {
        json(res, 413, { ok: false, output: `JS source exceeds ${maxCodeBytes} UTF-8 bytes` });
        return;
      }
      if (payload.code.includes('\0')) {
        json(res, 400, { ok: false, output: 'JS source contains a NUL byte' });
        return;
      }
      try {
        json(res, 200, await runOnQemu(payload.code, payload.run));
      } catch (err) {
        const status = err.code === 'timeout' ? 504 : err.code === 'disconnected' ? 503 : 500;
        json(res, status, { ok: false, output: String(err.message || err) });
      }
    });
    return;
  }
  res.writeHead(404);
  res.end('Not found');
});

server.listen(port, '0.0.0.0', () => {
  console.log(`[eval_server] Listening on http://0.0.0.0:${server.address().port}/eval`);
});

process.on('SIGINT', () => process.exit(0));
process.on('SIGTERM', () => process.exit(0));
