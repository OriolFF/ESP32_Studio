// Fake server/serial_helper.py: prints a banner, echoes stdin back with "echo:" prefix.
process.stdout.write(`boot ${process.argv[2]} ${process.argv[3]}\n`);
process.stdin.on('data', (d) => process.stdout.write('echo:' + d));
process.stdin.on('end', () => process.exit(0));
process.on('SIGTERM', () => process.exit(0));
