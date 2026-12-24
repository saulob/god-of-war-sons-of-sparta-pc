// Carries the datagrams of one Bridge (machines.mjs) in a thread of its own: starting programs holds up the main one.
import dgram from 'node:dgram';
import { parentPort, workerData } from 'node:worker_threads';

const { address, windowsPort, remote, control } = workerData;
const [blocked, loss, toWindows, toRemote] = [0, 1, 2, 3];
const [far, near] = [0, 0].map(() => dgram.createSocket({ type: 'udp4', recvBufferSize: 1 << 22, sendBufferSize: 1 << 22 }));
const carry = (to, port, host, way) => (data) => {
  control[way] += 1;
  if (!control[blocked] && Math.random() * 1000 >= control[loss]) to.send(data, port, host, () => {});
};
const open = (socket, port, host) => new Promise((resolve, reject) => { socket.once('error', reject).bind(port, host, resolve); });
near.on('message', carry(far, remote.port, remote.address, toRemote));
far.on('message', carry(near, windowsPort, '127.0.0.1', toWindows));
await Promise.all([open(near, remote.port, '127.0.0.1'), open(far, windowsPort, address)]);
for (const socket of [near, far]) socket.on('error', () => {});
parentPort.postMessage('open');
