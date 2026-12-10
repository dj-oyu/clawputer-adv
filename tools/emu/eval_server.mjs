#!/usr/bin/env node
// Blindfolded HTTP -> ESP32-S3 QEMU (esp-emu) QuickJS eval server.
// Usage: node tools/emu/eval_server.mjs <qemu-system-xtensa.exe> <qemu_flash.bin> <log_dir> [port=18766]

import { spawn } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import path from 'node:path';

const [qemuExe, flashBin, logDir, portArg] = process.argv.slice(2);
const port = Number(portArg || 18766);

if (!qemuExe || !flashBin || !logDir) {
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
  { stdio: ['ignore', 'ignore', 'pipe'], env: qemuEnv }
);
qemu.on('exit', (code) => {
  console.log(`[eval_server] QEMU exited (${code})`);
  process.exit(code ?? 0);
});

const uart = await connectTcpWithRetry(serialPort);
let lineBuf = '';
let pendingResolve = null;

function waitForCpJson(timeoutMs = 5000) {
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => {
      pendingResolve = null;
      reject(new Error('QEMU UART timeout'));
    }, timeoutMs);
    pendingResolve = (obj) => {
      clearTimeout(timer);
      pendingResolve = null;
      resolve(obj);
    };
  });
}

uart.on('data', (chunk) => {
  lineBuf += chunk.toString('utf8');
  let nl;
  while ((nl = lineBuf.indexOf('\n')) >= 0) {
    const line = lineBuf.slice(0, nl).replace(/\r$/, '');
    lineBuf = lineBuf.slice(nl + 1);
    if (line.startsWith('CPJSON:') && pendingResolve) {
      try {
        pendingResolve(JSON.parse(line.slice(7)));
      } catch (_) {}
    }
  }
});

// Wait for boot ready
const ready = await waitForCpJson(8000);
console.log(`[eval_server] QEMU ready: free=${ready.heap_free} safety=${ready.safety}`);

// Serialized request queue (1 QEMU instance)
let queue = Promise.resolve();
function runOnQemu(code, runId) {
  const job = queue.then(async () => {
    const b64 = Buffer.from(code, 'utf8').toString('base64');
    const p = waitForCpJson(6000);
    uart.write(`EVAL_B64 ${b64}\n`);
    const res = await p;
    const rec = {
      ts: new Date().toISOString(),
      run: runId || 'default',
      code,
      ok: !!res.ok,
      output: res.output ?? '',
      stdout: res.stdout ?? '',
      elapsed_ms: res.elapsed_ms ?? 0,
      qjs_mem: res.qjs_mem ?? 0,
      heap_free: res.heap_free ?? 0,
      pin_blocked: res.pin_blocked ?? 0,
      safety: !!res.safety,
    };
    const logFile = path.join(logDir, `${(runId || 'default').replace(/[^A-Za-z0-9_-]/g, '_')}.jsonl`);
    fs.appendFileSync(logFile, JSON.stringify(rec) + '\n', 'utf8');
    return rec;
  });
  queue = job.catch(() => {});
  return job;
}

const server = http.createServer((req, res) => {
  if (req.method === 'GET' && req.url === '/health') {
    res.writeHead(200, { 'Content-Type': 'application/json' });
    res.end(JSON.stringify({ ok: true }));
    return;
  }
  if (req.method === 'POST' && req.url.startsWith('/eval')) {
    let body = '';
    req.on('data', (c) => { body += c.toString('utf8'); });
    req.on('end', async () => {
      try {
        let code = body;
        let runId = 'default';
        if (body.trim().startsWith('{')) {
          const parsed = JSON.parse(body);
          code = String(parsed.code ?? '');
          runId = String(parsed.run ?? 'default');
        }
        const result = await runOnQemu(code, runId);
        res.writeHead(200, { 'Content-Type': 'application/json' });
        res.end(JSON.stringify(result));
      } catch (err) {
        res.writeHead(500, { 'Content-Type': 'application/json' });
        res.end(JSON.stringify({ ok: false, output: String(err.message || err) }));
      }
    });
    return;
  }
  res.writeHead(404);
  res.end('Not found');
});

server.listen(port, '0.0.0.0', () => {
  console.log(`[eval_server] Listening on http://0.0.0.0:${port}/eval`);
});

process.on('SIGINT', () => { qemu.kill(); process.exit(0); });
process.on('SIGTERM', () => { qemu.kill(); process.exit(0); });
