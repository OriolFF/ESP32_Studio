// Event bus + /events WebSocket client with reconnect. Pure logic (no DOM): the WebSocket
// constructor and timers are injectable so tests can drive it.

/** Bus: on(type, fn) -> unsubscribe; '*' receives every event. */
export function createEventBus() {
  const handlers = new Map(); // type -> Set<fn>
  return {
    on(type, fn) {
      if (!handlers.has(type)) handlers.set(type, new Set());
      handlers.get(type).add(fn);
      return () => handlers.get(type)?.delete(fn);
    },
    once(type, fn) {
      const off = this.on(type, (e) => { off(); fn(e); });
      return off;
    },
    emit(event) {
      if (!event || typeof event.type !== 'string') return;
      for (const key of [event.type, '*']) {
        const set = handlers.get(key);
        if (!set) continue;
        for (const fn of [...set]) {
          try { fn(event); } catch (err) { console.error('[events] handler for', key, 'threw', err); }
        }
      }
    },
    count(type) { return handlers.get(type)?.size ?? 0; },
  };
}

/** Exponential backoff: 250, 500, 1000 ... capped at max. */
export function backoffDelay(attempt, base = 250, max = 5000) {
  return Math.min(max, base * 2 ** Math.max(0, attempt));
}

/**
 * Connect to the event stream and keep reconnecting.
 * status(state) is called with 'connecting' | 'open' | 'closed'.
 * Synthetic events emitted on the bus: {type:'ws.open'} / {type:'ws.close'} (so the IDE can
 * resync after a reconnect).
 */
export function connectEvents({
  url, bus, WebSocketImpl = globalThis.WebSocket, onStatus = () => {},
  setTimer = setTimeout, clearTimer = clearTimeout, pingMs = 20000,
}) {
  let ws = null, attempt = 0, stopped = false, retryTimer = null, pingTimer = null;
  const open = () => {
    if (stopped) return;
    onStatus('connecting');
    try { ws = new WebSocketImpl(url); } catch (err) { scheduleRetry(); return; }
    ws.onopen = () => {
      attempt = 0;
      onStatus('open');
      bus.emit({ type: 'ws.open', ts: Date.now() });
      const ping = () => {
        try { ws?.readyState === 1 && ws.send(JSON.stringify({ type: 'ping' })); } catch {}
        pingTimer = setTimer(ping, pingMs);
      };
      pingTimer = setTimer(ping, pingMs);
    };
    ws.onmessage = (msg) => {
      let evt;
      try { evt = JSON.parse(typeof msg.data === 'string' ? msg.data : String(msg.data)); } catch { return; }
      if (evt && evt.type !== 'pong') bus.emit(evt);
    };
    ws.onerror = () => {};
    ws.onclose = () => {
      if (pingTimer) clearTimer(pingTimer);
      pingTimer = null;
      ws = null;
      onStatus('closed');
      bus.emit({ type: 'ws.close', ts: Date.now() });
      scheduleRetry();
    };
  };
  const scheduleRetry = () => {
    if (stopped) return;
    retryTimer = setTimer(() => { retryTimer = null; open(); }, backoffDelay(attempt++));
  };
  open();
  return {
    close() {
      stopped = true;
      if (retryTimer) clearTimer(retryTimer);
      if (pingTimer) clearTimer(pingTimer);
      try { ws?.close(); } catch {}
    },
    get connected() { return !!ws && ws.readyState === 1; },
  };
}
