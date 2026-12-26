// The limits of a crossplay peer count from the start of its program, not of the wsl.exe or adb that starts it.
//   node machines_test.mjs
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';

import { Peer, stopAll, Unanswered } from './machines.mjs';

const program = (source) => ({ name: 'linux', label: 'Linux', program: () => spawn(process.execPath, ['-e', source], { windowsHide: true }) });
const report = `console.log('@{"time":1}');`;
const reports = async (source, seconds) => {
  const peer = new Peer(program(`const wait = setTimeout(() => {}, 20000); ${source}`), 'peer', 'build', 1);
  try { await peer.until('the state', () => true, seconds); return peer; } finally { peer.child.kill(); }
};

const late = await reports(`setTimeout(() => { console.log('@up'); ${report} }, 1500);`, 1);
assert.ok(late.has('started after '), 'a program started late still has its whole limit, and the log says how late');
assert.equal(late.state.time, 1);
await assert.rejects(reports(`console.log('@up'); setTimeout(() => { ${report} }, 1500);`, 1),
  (error) => error instanceof Unanswered && error.message === 'Linux: not in 1 s: the state', 'a program that runs and says nothing fails');
await assert.rejects(reports(`console.log('@up'); process.exit(3);`, 5), /Linux ended \(3\) before: the state/, 'a program that ends fails at once');
Peer.startSeconds = 1;
await assert.rejects(reports('', 5), /Linux did not start the program in 1 s/, 'a program that never starts fails');
await assert.rejects(reports('process.exit(1);', 5), /Linux ended \(1\) before: the state/, 'a start that fails is not waited for');
stopAll();
console.log('crossplay peers: 6 checks passed');
