#!/usr/bin/env node
// Zero-dependency HTTP + RFC6455 WebSocket bridge between QEMU (esp32s3) and mock/clawputer_mock.html.
// Usage: node tools/emu/bridge.mjs <qemu-system-xtensa.exe> <qemu_flash.bin> [port=8765]

import { spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(__dirname, '..', '..');
const mockHtmlPath = path.join(rootDir, 'mock', 'clawputer_mock.html');

const [qemuExe, flashBin, portArg] = process.argv.slice(2);
const port = Number(portArg || 8765);

if (!qemuExe || !flashBin) {
  console.error('Usage: node tools/emu/bridge.mjs <qemu-system-xtensa.exe> <qemu_flash.bin> [port]');
  process.exit(1);
}

const clients = new Set();
let lastStateJson = null;

// --- Minimal RFC 6455 WebSocket helpers ---
function wsSendText(socket, text) {
  if (socket.destroyed) return;
  const payload = Buffer.from(text, 'utf8');
  let header;
  if (payload.length < 126) {
    header = Buffer.from([0x81, payload.length]);
  } else if (payload.length < 65536) {
    header = Buffer.alloc(4);
    header[0] = 0x81;
    header[1] = 126;
    header.writeUInt16BE(payload.length, 2);
  } else {
    header = Buffer.alloc(10);
    header[0] = 0x81;
    header[1] = 127;
    header.writeBigUInt64BE(BigInt(payload.length), 2);
  }
  socket.write(Buffer.concat([header, payload]));
}

function broadcast(text) {
  for (const s of clients) wsSendText(s, text);
}

function attachWsDecoder(socket, onMessage) {
  let buf = Buffer.alloc(0);
  socket.on('data', (chunk) => {
    buf = Buffer.concat([buf, chunk]);
    while (buf.length >= 2) {
      const opcode = buf[0] & 0x0f;
      const masked = (buf[1] & 0x80) !== 0;
      let len = buf[1] & 0x7f;
      let offset = 2;
      if (len === 126) {
        if (buf.length < 4) return;
        len = buf.readUInt16BE(2);
        offset = 4;
      } else if (len === 127) {
        if (buf.length < 10) return;
        len = Number(buf.readBigUInt64BE(2));
        offset = 10;
      }
      const maskOffset = offset;
      if (masked) offset += 4;
      if (buf.length < offset + len) return;

      const data = Buffer.alloc(len);
      for (let i = 0; i < len; i++) {
        data[i] = masked ? (buf[offset + i] ^ buf[maskOffset + (i % 4)]) : buf[offset + i];
      }
      buf = buf.subarray(offset + len);

      if (opcode === 0x8) {
        socket.end();
        return;
      }
      if (opcode === 0x9) {
        // Pong
        socket.write(Buffer.from([0x8a, 0x00]));
        continue;
      }
      if (opcode === 0x1) {
        onMessage(data.toString('utf8'));
      }
    }
  });
}

// --- Pick a free localhost TCP port for QEMU UART0 ---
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
const msysBins = ['C:\\msys64\\mingw64\\bin', 'C:\\msys64\\ucrt64\\bin'].filter(p => fs.existsSync(p));
const qemuEnv = { ...process.env, PATH: [...msysBins, process.env.PATH || ''].join(path.delimiter) };
console.log(`[bridge] Starting QEMU (UART TCP 127.0.0.1:${serialPort}): ${qemuExe}`);
const qemu = spawn(qemuExe, [
  '-nographic',
  '-machine', 'esp32s3',
  '-drive', `file=${flashBin},if=mtd,format=raw`,
  '-global', 'driver=timer.esp32s3.timg,property=wdt_disable,value=true',
  '-serial', `tcp:127.0.0.1:${serialPort},server=on,wait=on`,
], { stdio: ['ignore', 'ignore', 'pipe'], env: qemuEnv });

qemu.stderr.on('data', (chunk) => {
  process.stderr.write(`[qemu] ${chunk.toString('utf8')}`);
});

qemu.on('exit', (code) => {
  console.log(`[bridge] QEMU exited with code ${code}`);
  process.exit(code ?? 0);
});

const uartSock = await connectTcpWithRetry(serialPort);
console.log('[bridge] Connected to QEMU UART0');

let lineBuf = '';
uartSock.setEncoding('utf8');
uartSock.on('data', (chunk) => {
  lineBuf += chunk;
  let nl;
  while ((nl = lineBuf.indexOf('\n')) >= 0) {
    const line = lineBuf.slice(0, nl).replace(/\r$/, '');
    lineBuf = lineBuf.slice(nl + 1);
    if (line.startsWith('CPJSON:')) {
      const jsonStr = line.slice(7);
      // Keep diagnostic replies and async watch events out of the world snapshot.
      if (!jsonStr.startsWith('{"tag":"WATCH_NOTIFY"') && !jsonStr.startsWith('{"tag":"WATCH_DONE"') &&
          !jsonStr.startsWith('{"tag":"HW_STATE"') && !jsonStr.startsWith('{"tag":"NOTICE_STATE"') &&
          !jsonStr.startsWith('{"tag":"DISPLAY_STATE"') && !jsonStr.startsWith('{"tag":"CAPTURE_')) {
        lastStateJson = jsonStr;
      }
      broadcast(jsonStr);
    } else if (line.startsWith('CPFB:') || line.startsWith('CPFB_EXT:') || line.startsWith('CPCAP:')) {
      const separator = line.indexOf(':');
      const parts = line.slice(separator + 1).split(',');
      if (parts.length === 5) {
        broadcast(JSON.stringify({
          tag: line.startsWith('CPCAP:') ? 'capture_strip' : separator === 4 ? 'fb' : 'fb_ext',
          x: Number(parts[0]),
          y: Number(parts[1]),
          w: Number(parts[2]),
          h: Number(parts[3]),
          b64: parts[4],
        }));
      }
    } else if (line.trim().length > 0) {
      broadcast(JSON.stringify({ tag: 'uart', line }));
    }
  }
});

// --- HTTP + WebSocket Server ---
const server = http.createServer((req, res) => {
  if (req.url === '/' || req.url === '/clawputer_mock.html') {
    res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' });
    res.end(fs.readFileSync(mockHtmlPath));
    return;
  }
  res.writeHead(404);
  res.end('Not found');
});

server.on('upgrade', (req, socket) => {
  const key = req.headers['sec-websocket-key'];
  if (!key) { socket.destroy(); return; }
  const accept = createHash('sha1')
    .update(key + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11')
    .digest('base64');
  socket.write(
    'HTTP/1.1 101 Switching Protocols\r\n' +
    'Upgrade: websocket\r\n' +
    'Connection: Upgrade\r\n' +
    `Sec-WebSocket-Accept: ${accept}\r\n\r\n`
  );
  clients.add(socket);
  console.log(`[bridge] Browser connected (${clients.size} active)`);
  if (lastStateJson) wsSendText(socket, lastStateJson);
  else uartSock.write('STATE\n');

  attachWsDecoder(socket, (msg) => {
    const cmd = msg.trim();
    if (cmd.length > 0) {
      uartSock.write(cmd + '\n');
    }
  });
  socket.on('close', () => {
    clients.delete(socket);
    console.log(`[bridge] Browser disconnected (${clients.size} active)`);
  });
  socket.on('error', () => socket.destroy());
});

server.listen(port, '127.0.0.1', () => {
  console.log(`[bridge] Open http://127.0.0.1:${port}/ in your browser and click "Connect esp-emu"!`);
});

process.on('SIGINT', () => { qemu.kill(); process.exit(0); });
