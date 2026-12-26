// Where the crossplay peers run: this PC, its WSL and an Android device, each with a way to the local lobby server.
import { spawn } from 'node:child_process';
import dgram from 'node:dgram';
import fs from 'node:fs';
import net from 'node:net';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { Worker } from 'node:worker_threads';

const here = path.dirname(fileURLToPath(import.meta.url));
const children = new Set();

export function stopAll() {
  for (const child of children) child.kill();
  children.clear();
}

function start(file, args, options = {}) {
  const env = Object.fromEntries(Object.entries(process.env).filter(([key]) => !key.startsWith('SOS_')));
  const child = spawn(file, args, { windowsHide: true, stdio: ['pipe', 'pipe', 'pipe'], ...options, env: { ...env, ...options.env } });
  children.add(child);
  child.on('exit', () => children.delete(child));
  child.stdin.on('error', () => {});
  return child;
}

// Never waits in place: the lobby server of the running sessions lives in this process.
function run(file, args, seconds = 20) {
  return new Promise((resolve) => {
    const child = start(file, args, { timeout: seconds * 1000 });
    let text = '', error = '';
    child.stdout.setEncoding('utf8').on('data', (chunk) => { text += chunk; });
    child.stderr.setEncoding('utf8').on('data', (chunk) => { error += chunk; });
    child.on('error', (failure) => resolve({ ok: false, text, error: `${failure}` }));
    child.on('close', (code) => resolve({ ok: code === 0, code, text, error }));
    child.stdin.end();
  });
}

const quote = (text) => `'${text.replaceAll("'", "'\\''")}'`;
const settings = (env) => Object.entries(env).map(([key, value]) => `${key}=${value}`).join(' ');

// A harness that stops running also stops the lobby of every session: a failure has to say when it did.
export function watchStalls(over = 1000) {
  const stalls = [];
  let ticked = performance.now();
  setInterval(() => {
    const now = performance.now();
    if (now - ticked > over) stalls.push({ ms: now - ticked, at: now });
    ticked = now;
  }, 100).unref();
  return stalls;
}

// Written by the shell that is about to become the program: from here on the time is the program's, not wsl.exe's or adb's.
const up = '@up';

// This PC's address on the way to another one; nothing is sent.
export function addressTowards(remote) {
  return new Promise((resolve, reject) => {
    const probe = dgram.createSocket('udp4');
    probe.once('error', reject);
    probe.connect(9, remote, () => { resolve(probe.address().address); probe.close(); });
  });
}

class Windows {
  constructor(config, server) { Object.assign(this, { name: 'windows', label: 'Windows', ...config, server }); }
  async open() { this.lobby = `ws://127.0.0.1:${this.server.port}/lobby`; }
  async write(folder, files) {
    await fs.promises.mkdir(path.join(this.folder, folder, 'user'), { recursive: true });
    await Promise.all(Object.entries(files).map(([name, text]) => fs.promises.writeFile(path.join(this.folder, folder, name), text)));
  }
  program(exe, args, env = {}) { return start(path.join(this.folder, exe), args.map((a) => a.replace('@', `${this.folder}/`)), { env, cwd: this.folder }); }
  tool(exe, args, seconds) { return run(path.join(this.folder, `${exe}.exe`), args.split(' ').map((a) => a.replace('@', this.folder)), seconds); }
  async close() {}
}

class Linux {
  constructor(config, server) { Object.assign(this, { name: 'linux', label: 'Linux', ...config, server }); }
  shell(command) { return run('wsl.exe', ['-d', this.distro, '-e', 'sh', '-c', command]); }
  async open() {
    this.address = (await this.shell('hostname -I')).text.trim().split(/\s+/)[0];
    if (!net.isIPv4(this.address)) throw new Error('WSL has no IPv4 address');
    this.tunnel = start('wsl.exe', ['-d', this.distro, '-e', 'python3', `${this.repo}/tests/crossplay/wsl_tunnel.py`]);
    this.lobby = `ws://127.0.0.1:${await this.serve()}/lobby`;
  }
  serve() {
    return new Promise((resolve, reject) => {
      const sockets = new Map();
      let buffer = Buffer.alloc(0), port = 0;
      const reply = (id, data) => {
        const head = Buffer.alloc(8);
        head.writeUInt32LE(id, 0);
        head.writeUInt32LE(data.length, 4);
        this.tunnel.stdin.write(Buffer.concat([head, data]));
      };
      const timer = setTimeout(() => reject(new Error('the WSL tunnel did not start')), 15000);
      this.tunnel.on('exit', () => reject(new Error('the WSL tunnel ended')));
      this.tunnel.stdout.on('data', (chunk) => {
        buffer = Buffer.concat([buffer, chunk]);
        if (!port) {
          const end = buffer.indexOf(10);
          if (end < 0) return;
          port = Number(buffer.subarray(0, end).toString());
          buffer = buffer.subarray(end + 1);
          clearTimeout(timer);
          resolve(port);
        }
        while (buffer.length >= 8 && buffer.length >= 8 + buffer.readUInt32LE(4)) {
          const id = buffer.readUInt32LE(0), length = buffer.readUInt32LE(4);
          const data = Buffer.from(buffer.subarray(8, 8 + length));
          buffer = buffer.subarray(8 + length);
          if (!length) { sockets.get(id)?.destroy(); sockets.delete(id); continue; }
          if (!sockets.has(id)) {
            const socket = net.connect(this.server.port, '127.0.0.1');
            socket.setNoDelay(true);
            socket.on('error', () => {});
            socket.on('data', (bytes) => reply(id, bytes));
            socket.on('close', () => { if (sockets.delete(id)) reply(id, Buffer.alloc(0)); });
            sockets.set(id, socket);
          }
          sockets.get(id).write(data);
        }
      });
    });
  }
  async write(folder, files) {
    let script = `mkdir -p ${quote(`${this.folder}/${folder}/user`)}`;
    for (const [name, text] of Object.entries(files)) script += ` && printf %s ${quote(text)} > ${quote(`${this.folder}/${folder}/${name}`)}`;
    const result = await this.shell(script);
    if (!result.ok) throw new Error(`WSL: ${result.error}`);
  }
  program(exe, args, env = {}) {
    const line = args.map((a) => quote(a.replace('@', `${this.folder}/`))).join(' ');
    return start('wsl.exe', ['-d', this.distro, '-e', 'sh', '-c', `cd ${quote(this.folder)} && echo ${up} && ${settings(env)} exec ./${exe} ${line}`]);
  }
  end(peer) { this.shell(`pkill -KILL -f ${quote(`${this.folder}/${peer.folder} `)}`); }
  tool(exe, args, seconds) { return run('wsl.exe', ['-d', this.distro, '-e', 'sh', '-c', `cd ${quote(this.folder)} && exec timeout ${seconds} ./${exe} ${args.replace('@', this.folder)}`], seconds + 10); }
  async close() {}
}

class Android {
  constructor(config, server) { Object.assign(this, { name: 'android', label: 'Android', ...config, server }); }
  adbRun(...args) { return run(this.adb, ['-s', this.serial, ...args]); }
  shell(command) { return this.adbRun('shell', command); }
  async open() {
    const reversed = await this.adbRun('reverse', `tcp:${this.server.port}`, `tcp:${this.server.port}`);
    if (!reversed.ok) throw new Error(`adb reverse: ${reversed.error}`);
    this.lobby = `ws://127.0.0.1:${this.server.port}/lobby`;
    this.address = /inet (\d+\.\d+\.\d+\.\d+)/.exec((await this.shell('ip -4 addr show wlan0')).text)?.[1] ?? '';
    this.reaches = this.address !== '' && (await this.shell(`ping -c 2 -W 2 ${await addressTowards('192.0.2.1')}`)).ok ? '' : 'the device is not on this PC\'s network';
    if (this.reaches && this.address) this.reaches = (await run('ping', ['-n', '2', '-w', '2000', this.address])).text.includes('TTL=') ? '' : this.reaches;
  }
  async write(folder, files) {
    let script = `mkdir -p ${this.folder}/${folder}/user`;
    for (const [name, text] of Object.entries(files)) script += ` && printf %s ${quote(text)} > ${this.folder}/${folder}/${name}`;
    const result = await this.shell(script);
    if (!result.ok) throw new Error(`device: ${result.error}`);
  }
  program(exe, args, env = {}) {
    const line = args.map((a) => a.replace('@', `${this.folder}/`)).join(' ');
    return start(this.adb, ['-s', this.serial, 'shell', '-T', `cd ${this.folder} && echo ${up} && ${settings(env)} exec ./${exe} ${line}`]);
  }
  end(peer) { this.shell(`pkill -KILL -f '${this.folder}/${peer.folder} '`); }
  // The device ends the program too when it takes too long.
  tool(exe, args, seconds) { return run(this.adb, ['-s', this.serial, 'shell', '-T', `cd ${this.folder} && exec timeout ${seconds} ./${exe} ${args.replace('@', this.folder)}`], seconds + 10); }
  async close() { await this.adbRun('reverse', '--remove', `tcp:${this.server.port}`); }
}

export const kinds = { windows: Windows, linux: Linux, android: Android };

// The network between a Windows peer, which listens on 127.0.0.1 only, and a player on another machine. The Windows peer sends
// to the address the lobby observed (127.0.0.1); it leaves from this PC's own address, so the firewall lets that player's
// answers in and nothing else.
export class Bridge {
  static async open(address, windowsPort, remote) {
    const bridge = new Bridge();
    bridge.control = new Int32Array(new SharedArrayBuffer(16));
    bridge.worker = new Worker(new URL('./bridge.mjs', import.meta.url), { workerData: { address, windowsPort, remote, control: bridge.control } });
    await new Promise((resolve, reject) => { bridge.worker.once('message', resolve).once('error', reject); });
    return bridge;
  }
  set blocked(on) { this.control[0] = on ? 1 : 0; }
  set loss(share) { this.control[1] = Math.round(share * 1000); }
  get carried() { return `${this.control[2]} to Windows, ${this.control[3]} from Windows`; }
  close() { return this.worker.terminate(); }
}

// A program that ended or did not get there in time says nothing about why, so a mutation is never detected by it.
export class Unanswered extends Error {}

export class Peer {
  // As long as any other command through wsl.exe or adb may take.
  static startSeconds = 20;
  constructor(machine, folder, build, seconds, { exe = 'crossplay_peer', env = {} } = {}) {
    Object.assign(this, { machine, folder, lines: [], state: {}, ended: null, refusals: true, running: false });
    const asked = performance.now();
    const begun = () => {
      this.running = true;
      this.lines.push(`${(performance.now() / 1000).toFixed(2)} started after ${((performance.now() - asked) / 1000).toFixed(2)} s`);
    };
    this.child = machine.program(machine.name === 'windows' ? `${exe}.exe` : exe, [`@${folder}`, build, `${seconds}`], { SOS_STREAM_KBPS: '6000', ...env });
    if (machine.name === 'windows') this.child.once('spawn', begun);
    let rest = '';
    const take = (chunk) => {
      const lines = (rest + chunk).split('\n');
      rest = lines.pop();
      for (const line of lines) {
        if (line.trim() === up) begun();
        else if (line.startsWith('@{')) { try { this.state = JSON.parse(line.slice(1)); } catch { this.lines.push(line); } } else if (line.trim()) this.lines.push(`${(performance.now() / 1000).toFixed(2)} ${line.trimEnd()}`);
      }
    };
    this.child.stdout.setEncoding('utf8').on('data', take);
    this.child.stderr.setEncoding('utf8').on('data', (text) => this.lines.push(text.trimEnd()));
    this.child.on('exit', (code) => { this.ended = code ?? -1; });
  }
  say(command) { if (this.ended === null) this.child.stdin.write(`${command}\n`); }
  // The runtime's own answer to a command.
  async ask(command, seconds = 5) {
    const from = this.lines.length, answer = new RegExp(`^\\S+ !${command} (-?\\d+)$`);
    this.say(command);
    for (const deadline = Date.now() + seconds * 1000; Date.now() < deadline && this.ended === null;) {
      const given = this.lines.slice(from).map((line) => answer.exec(line)?.[1]).find((value) => value !== undefined);
      if (given !== undefined) return Number(given);
      await new Promise((resolve) => setTimeout(resolve, 20));
    }
    throw new Unanswered(`${this.machine.label} did not answer '${command}'`);
  }
  async started() {
    const seconds = Peer.startSeconds;
    for (const deadline = Date.now() + seconds * 1000; Date.now() < deadline && !this.running && this.ended === null;) await new Promise((resolve) => setTimeout(resolve, 20));
    if (!this.running && this.ended === null) throw new Unanswered(`${this.machine.label} did not start the program in ${seconds} s`);
  }
  async until(what, ready, seconds = 15) {
    await this.started();
    const deadline = Date.now() + seconds * 1000;
    while (Date.now() < deadline) {
      const refused = this.refusals && [...this.state.notices ?? [], ...this.lines.filter((line) => line.includes('sign-in refused'))]
        .find((notice) => /Version mismatch|sign-in refused code=|could not start|could not be shown/.test(notice))?.replace(/^.*\[ONLINE\] /, '');
      if (refused) throw new Error(`${this.machine.label} was told "${refused}" before: ${what}`);
      if (Object.keys(this.state).length && ready(this.state)) return this.state;
      if (this.ended !== null) throw new Unanswered(`${this.machine.label} ended (${this.ended}) before: ${what}`);
      await new Promise((resolve) => setTimeout(resolve, 40));
    }
    throw new Unanswered(`${this.machine.label}: not in ${Number(seconds.toFixed(1))} s: ${what}`);
  }
  // The program itself dies, not the wsl.exe or adb that carries its output.
  crash() { if (this.machine.end) this.machine.end(this); else this.child.kill(); }
  async exit() {
    if (this.ended !== null) return this.ended;
    this.say('exit');
    for (let i = 0; i < 100 && this.ended === null; ++i) await new Promise((resolve) => setTimeout(resolve, 50));
    if (this.ended === null) { this.crash(); this.child.kill(); return 'killed'; }
    return this.ended;
  }
  // For a program that ends by itself.
  async finish(seconds) {
    for (const deadline = Date.now() + seconds * 1000; Date.now() < deadline && this.ended === null;) await new Promise((resolve) => setTimeout(resolve, 20));
    if (this.ended === null) throw new Unanswered(`${this.machine.label} did not end in ${seconds} s`);
    return this.ended;
  }
  has(text) { return this.lines.some((line) => line.includes(text)); }
}
