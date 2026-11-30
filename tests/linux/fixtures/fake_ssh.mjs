#!/usr/bin/env node
// A stand-in for ssh in tests: runs the remote command on this machine with HOME=$FAKE_HOME,
// the way sshd would (the words after the host are joined and run by the login shell).
import { spawn } from 'node:child_process';

const args = process.argv.slice(2);
let i = 0;
while (i < args.length && args[i].startsWith('-')) {
  if (['-o', '-i', '-p', '-l', '-F'].includes(args[i])) i += 2;
  else i += 1; // -tt, -T, ...
}
const host = args[i++];
if (!host) { process.stderr.write('fake_ssh: no host\n'); process.exit(255); }
if (process.env.FAKE_SSH_UNREACHABLE === host) {
  process.stderr.write(`ssh: connect to host ${host} port 22: Operation timed out\n`);
  process.exit(255);
}
const child = spawn('sh', ['-c', args.slice(i).join(' ')], {
  stdio: 'inherit', env: { ...process.env, HOME: process.env.FAKE_HOME },
});
child.on('exit', (code, sig) => process.exit(code ?? (sig ? 255 : 0)));
// Like ssh -tt hanging up: the remote command ends with the connection.
for (const sig of ['SIGTERM', 'SIGINT', 'SIGHUP']) process.on(sig, () => { try { child.kill(sig); } catch {} });
