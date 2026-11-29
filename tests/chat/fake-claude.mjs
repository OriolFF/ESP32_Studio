#!/usr/bin/env node
// Fake `claude -p --output-format stream-json` for tests/chat. Reads the prompt on stdin,
// appends {args, prompt, cwd} to $FAKE_CLAUDE_LOG, and prints canned stream-json.
// Prompt keywords: SLEEP (hang with a child process until killed), FAIL (error result),
// CRASH (exit 3 with no result line). Otherwise: edit main.cpp (YELLOW -> RED) and succeed.
import fs from 'node:fs';
import { spawn } from 'node:child_process';
import { randomUUID } from 'node:crypto';

const args = process.argv.slice(2);
const prompt = fs.readFileSync(0, 'utf8');
const ri = args.indexOf('--resume');
const sessionId = ri >= 0 ? args[ri + 1] : randomUUID();
if (process.env.FAKE_CLAUDE_LOG) {
  fs.appendFileSync(process.env.FAKE_CLAUDE_LOG, JSON.stringify({ args, prompt, cwd: process.cwd() }) + '\n');
}
const out = (o) => process.stdout.write(JSON.stringify(o) + '\n');
const base = { session_id: sessionId, parent_tool_use_id: null };

out({ type: 'system', subtype: 'init', cwd: process.cwd(), session_id: sessionId, tools: ['Read', 'Edit'] });

if (prompt.includes('SLEEP')) {
  spawn(process.execPath, ['-e', 'setInterval(()=>{},1000)'], { stdio: 'ignore' }); // grandchild
  setInterval(() => {}, 1000);
} else if (prompt.includes('CRASH')) {
  process.stderr.write('boom: something broke\n');
  process.exit(3);
} else if (prompt.includes('FAIL')) {
  out({ type: 'result', subtype: 'error_during_execution', is_error: true, result: 'API error: overloaded', ...base });
} else {
  const delta = (text) => out({ type: 'stream_event', event: { type: 'content_block_delta', index: 0, delta: { type: 'text_delta', text } }, ...base });
  out({ type: 'stream_event', event: { type: 'message_start', message: { id: 'msg_1' } }, ...base });
  out({ type: 'stream_event', event: { type: 'content_block_start', index: 0, content_block: { type: 'text', text: '' } }, ...base });
  delta('I will make ');
  delta('the ball red.');
  out({ type: 'stream_event', event: { type: 'content_block_stop', index: 0 }, ...base });
  out({ type: 'assistant', message: { id: 'msg_1', role: 'assistant', content: [{ type: 'text', text: 'I will make the ball red.' }] }, ...base });
  const input = { file_path: `${process.cwd()}/main.cpp`, old_string: 'E32_YELLOW', new_string: 'E32_RED' };
  out({ type: 'assistant', message: { id: 'msg_1', role: 'assistant', content: [{ type: 'tool_use', id: 'toolu_1', name: 'Edit', input }] }, ...base });
  const src = fs.readFileSync('main.cpp', 'utf8');
  fs.writeFileSync('main.cpp', src.replace('E32_YELLOW', 'E32_RED') + '// red now\n');
  out({ type: 'user', message: { role: 'user', content: [{ type: 'tool_result', tool_use_id: 'toolu_1', content: 'The file main.cpp has been updated.', is_error: false }] }, ...base });
  out({ type: 'stream_event', event: { type: 'message_start', message: { id: 'msg_2' } }, ...base });
  out({ type: 'stream_event', event: { type: 'content_block_start', index: 0, content_block: { type: 'text', text: '' } }, ...base });
  delta(ri >= 0 ? 'Resumed. Done.' : 'Done.');
  out({ type: 'stream_event', event: { type: 'content_block_stop', index: 0 }, ...base });
  out({ type: 'assistant', message: { id: 'msg_2', role: 'assistant', content: [{ type: 'text', text: 'Done.' }] }, ...base });
  out({ type: 'result', subtype: 'success', is_error: false, result: 'Done.', total_cost_usd: 0.0123, ...base });
}
