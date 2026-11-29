// Maps Claude Code `--output-format stream-json --verbose [--include-partial-messages]` lines
// to esp32_dev chat.* events (see server/API.md, "WebSocket /events").

const SUMMARY_MAX = 500;

function toolResultText(content) {
  if (content == null) return '';
  if (typeof content === 'string') return content;
  if (Array.isArray(content)) {
    return content.map((c) => {
      if (typeof c === 'string') return c;
      if (c && c.type === 'text') return c.text || '';
      if (c && c.type) return `[${c.type}]`;
      return '';
    }).join('\n');
  }
  try { return JSON.stringify(content); } catch { return String(content); }
}

function summarize(text) {
  const t = String(text).replace(/\r/g, '');
  return t.length > SUMMARY_MAX ? t.slice(0, SUMMARY_MAX) + '…' : t;
}

/**
 * createStreamMapper(runId, emit) -> { push(chunk), end(), state }
 * state: { sessionId, result: {ok, error, costUsd} | null, sawPartial }
 */
export function createStreamMapper(runId, emit) {
  const state = { sessionId: null, result: null, sawPartial: false, textSoFar: '' };
  const toolsSeen = new Set();
  const resultsSeen = new Set();
  const textSeen = new Set();
  let buf = '';
  let textBlockOpen = false;

  const emitText = (text) => {
    if (!text) return;
    state.textSoFar += text;
    emit({ type: 'chat.delta', runId, text });
  };
  // Separate consecutive assistant text blocks (e.g. before and after a tool call).
  const startTextBlock = () => {
    if (state.textSoFar && !/\n\n$/.test(state.textSoFar)) emitText(state.textSoFar.endsWith('\n') ? '\n' : '\n\n');
  };

  function handle(msg) {
    if (!msg || typeof msg !== 'object') return;
    if (typeof msg.session_id === 'string' && msg.session_id) state.sessionId = msg.session_id;
    // Ignore sub-agent traffic (tools like Task are not allowed anyway).
    if (msg.parent_tool_use_id) return;

    switch (msg.type) {
      case 'stream_event': {
        const ev = msg.event || {};
        if (ev.type === 'content_block_start' && ev.content_block && ev.content_block.type === 'text') {
          state.sawPartial = true;
          startTextBlock();
          textBlockOpen = true;
          if (ev.content_block.text) emitText(ev.content_block.text);
        } else if (ev.type === 'content_block_delta' && ev.delta && ev.delta.type === 'text_delta') {
          state.sawPartial = true;
          if (!textBlockOpen) { startTextBlock(); textBlockOpen = true; }
          emitText(ev.delta.text);
        } else if (ev.type === 'content_block_stop') {
          textBlockOpen = false;
        }
        break;
      }
      case 'assistant': {
        const m = msg.message || {};
        const content = Array.isArray(m.content) ? m.content : [];
        content.forEach((block, i) => {
          if (!block) return;
          if (block.type === 'text' && !state.sawPartial) {
            const key = `${m.id || ''}:${i}:${block.text}`;
            if (textSeen.has(key)) return;
            textSeen.add(key);
            startTextBlock();
            emitText(block.text);
          } else if (block.type === 'tool_use' && block.id && !toolsSeen.has(block.id)) {
            toolsSeen.add(block.id);
            emit({ type: 'chat.tool', runId, toolUseId: block.id, name: block.name, input: block.input ?? {} });
          }
        });
        break;
      }
      case 'user': {
        const m = msg.message || {};
        const content = Array.isArray(m.content) ? m.content : [];
        for (const block of content) {
          if (!block || block.type !== 'tool_result' || !block.tool_use_id) continue;
          if (resultsSeen.has(block.tool_use_id)) continue;
          resultsSeen.add(block.tool_use_id);
          emit({
            type: 'chat.tool_result', runId, toolUseId: block.tool_use_id,
            ok: !block.is_error, summary: summarize(toolResultText(block.content)),
          });
        }
        break;
      }
      case 'result': {
        const ok = msg.is_error !== true && (msg.subtype === undefined || msg.subtype === 'success');
        const r = { ok, costUsd: typeof msg.total_cost_usd === 'number' ? msg.total_cost_usd : undefined };
        if (!ok) {
          const errs = Array.isArray(msg.errors) ? msg.errors.join('; ') : '';
          r.error = (typeof msg.result === 'string' && msg.result) || errs || msg.subtype || 'claude reported an error';
        }
        // If nothing streamed (e.g. a one-shot answer), surface the final text.
        if (ok && !state.textSoFar && typeof msg.result === 'string') emitText(msg.result);
        state.result = r;
        break;
      }
      default:
        break; // system/init, hooks, rate limits, etc.
    }
  }

  return {
    state,
    push(chunk) {
      buf += chunk;
      let nl;
      while ((nl = buf.indexOf('\n')) >= 0) {
        const line = buf.slice(0, nl).trim();
        buf = buf.slice(nl + 1);
        if (!line) continue;
        let msg;
        try { msg = JSON.parse(line); } catch { continue; } // non-JSON noise
        handle(msg);
      }
    },
    end() {
      const line = buf.trim();
      buf = '';
      if (line) { try { handle(JSON.parse(line)); } catch { /* ignore */ } }
    },
  };
}
