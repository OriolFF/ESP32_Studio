// Fake server/serial_helper.py: prints a banner (plus $E32_FAKE_BOOT, a fake boot log),
// echoes stdin back with "echo:" prefix.
process.stdout.write(`boot ${process.argv[2]} ${process.argv[3]}\n`);
if (process.env.E32_FAKE_BOOT) process.stdout.write(process.env.E32_FAKE_BOOT + '\n');
process.stdin.on('data', (d) => process.stdout.write('echo:' + d));
process.stdin.on('end', () => process.exit(0));
process.on('SIGTERM', () => process.exit(0));
