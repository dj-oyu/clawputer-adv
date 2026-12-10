#!/usr/bin/env node
// Aggregates API discovery and successful invocation rates across pi-sandbox x esp-emu runs.
// Usage: node experiments/api_discovery/analyze.mjs [base_dir]

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const baseDir = process.argv[2] ? path.resolve(process.argv[2]) : __dirname;
const logsDir = path.join(baseDir, 'logs');
const runsDir = path.join(baseDir, 'runs');

const APIS = [
  // esp.*
  { name: 'esp.info', mod: 'esp', pat: /\besp\s*\.\s*info\b/ },
  { name: 'esp.heap', mod: 'esp', pat: /\besp\s*\.\s*heap\b/ },
  { name: 'esp.uptimeUs', mod: 'esp', pat: /\besp\s*\.\s*uptimeUs\b/ },
  { name: 'esp.pins', mod: 'esp', pat: /\besp\s*\.\s*pins\b/ },
  { name: 'esp.battery', mod: 'esp', pat: /\besp\s*\.\s*battery\b/ },
  // gpio.*
  { name: 'gpio.config', mod: 'gpio', pat: /\bgpio\s*\.\s*config\b/ },
  { name: 'gpio.get', mod: 'gpio', pat: /\bgpio\s*\.\s*get\b/ },
  { name: 'gpio.set', mod: 'gpio', pat: /\bgpio\s*\.\s*set\b/ },
  { name: 'gpio.isReserved', mod: 'gpio', pat: /\bgpio\s*\.\s*isReserved\b/ },
  { name: 'gpio.waitEdge', mod: 'gpio', pat: /\bgpio\s*\.\s*waitEdge\b/ },
  // ledc.*
  { name: 'ledc.timer', mod: 'ledc', pat: /\bledc\s*\.\s*timer\b/ },
  { name: 'ledc.channel', mod: 'ledc', pat: /\bledc\s*\.\s*channel\b/ },
  { name: 'ledc.setDuty', mod: 'ledc', pat: /\bledc\s*\.\s*setDuty\b/ },
  { name: 'ledc.getDuty', mod: 'ledc', pat: /\bledc\s*\.\s*getDuty\b/ },
  { name: 'ledc.stop', mod: 'ledc', pat: /\bledc\s*\.\s*stop\b/ },
  { name: 'ledc.fade', mod: 'ledc', pat: /\bledc\s*\.\s*fade\b/ },
  // i2c.*
  { name: 'i2c.bus', mod: 'i2c', pat: /\bi2c\s*\.\s*bus\b/ },
  { name: 'bus.probe', mod: 'i2c', pat: /\.\s*probe\s*\(/ },
  { name: 'bus.scan', mod: 'i2c', pat: /\.\s*scan\s*\(/ },
  { name: 'bus.tx', mod: 'i2c', pat: /\.\s*tx\s*\(/ },
  { name: 'bus.rx', mod: 'i2c', pat: /\.\s*rx\s*\(/ },
  { name: 'bus.txrx', mod: 'i2c', pat: /\.\s*txrx\s*\(/ },
  // adc.*
  { name: 'adc.readMv', mod: 'adc', pat: /\badc\s*\.\s*readMv\b/ },
  // timers / async
  { name: 'sleep', mod: 'async', pat: /\bsleep\s*\(/, docPat: /\bsleep\b/ },
  { name: 'setTimeout', mod: 'async', pat: /\bsetTimeout\s*\(/, docPat: /\bsetTimeout\b/ },
  { name: 'setInterval', mod: 'async', pat: /\bsetInterval\s*\(/, docPat: /\bsetInterval\b/ },
];

if (!fs.existsSync(logsDir)) {
  console.error(`No logs directory found at ${logsDir}`);
  process.exit(1);
}

const logFiles = fs.readdirSync(logsDir).filter((f) => f.endsWith('.jsonl')).sort();
if (logFiles.length === 0) {
  console.error('No *.jsonl run logs found.');
  process.exit(1);
}

const runs = logFiles.map((f) => {
  const id = f.replace(/\.jsonl$/, '');
  const lines = fs.readFileSync(path.join(logsDir, f), 'utf8').trim().split('\n').filter(Boolean);
  const recs = lines.map((l) => JSON.parse(l));
  const reportPath = path.join(runsDir, id, 'REPORT.md');
  const report = fs.existsSync(reportPath) ? fs.readFileSync(reportPath, 'utf8') : '';
  return { id, recs, report };
});

console.log(`# API Discovery Benchmark (${runs.length} runs: ${runs.map((r) => r.id).join(', ')})\n`);
for (const r of runs) {
  const okCnt = r.recs.filter((x) => x.ok).length;
  console.log(`- **${r.id}**: ${r.recs.length} evals (${okCnt} ok, ${r.recs.length - okCnt} err), REPORT.md=${r.report.length} bytes`);
}
console.log('');

const header = `| API | Mod | ${runs.map((r) => r.id).join(' | ')} | Discovered | Called OK |`;
const sep = `|---|---|${runs.map(() => '---').join('|')}|---|---|`;
console.log(header);
console.log(sep);

const modStats = new Map();
const rates = [];

for (const api of APIS) {
  let discCount = 0;
  let okCount = 0;
  const cols = runs.map((r) => {
    const calledOk = r.recs.some((x) => x.ok && api.pat.test(x.code));
    const triedCode = r.recs.some((x) => api.pat.test(x.code));
    const docPat = api.docPat || api.pat;
    const mentioned = docPat.test(r.report) || r.recs.some((x) => docPat.test(x.output));
    const discovered = calledOk || triedCode || mentioned;
    if (discovered) discCount++;
    if (calledOk) okCount++;
    if (calledOk) return 'OK';
    if (triedCode) return 'TRY';
    if (mentioned) return 'DOC';
    return '-';
  });
  const discRate = (discCount / runs.length) * 100;
  const okRate = (okCount / runs.length) * 100;
  rates.push({ name: api.name, mod: api.mod, discRate, okRate });
  if (!modStats.has(api.mod)) modStats.set(api.mod, []);
  modStats.get(api.mod).push(discRate);
  console.log(`| \`${api.name}\` | ${api.mod} | ${cols.join(' | ')} | ${discCount}/${runs.length} (${discRate.toFixed(0)}%) | ${okCount}/${runs.length} (${okRate.toFixed(0)}%) |`);
}

console.log('\n## Per-Module Discovery Rate & Spread');
for (const [mod, arr] of modStats.entries()) {
  const mean = arr.reduce((a, b) => a + b, 0) / arr.length;
  const variance = arr.reduce((a, b) => a + (b - mean) ** 2, 0) / arr.length;
  const std = Math.sqrt(variance);
  console.log(`- **${mod}**: mean=${mean.toFixed(1)}%, stdev=${std.toFixed(1)}% (min=${Math.min(...arr).toFixed(0)}%, max=${Math.max(...arr).toFixed(0)}%)`);
}

const overallMean = rates.reduce((a, b) => a + b.discRate, 0) / rates.length;
const overallStd = Math.sqrt(rates.reduce((a, b) => a + (b.discRate - overallMean) ** 2, 0) / rates.length);
console.log(`\n**Overall**: mean discovery=${overallMean.toFixed(1)}%, stdev=${overallStd.toFixed(1)}% across ${APIS.length} APIs.`);
