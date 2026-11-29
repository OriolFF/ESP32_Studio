// JSON HTTP helper for server/API.md. api(method, path, body?) -> parsed JSON; throws ApiError.

export class ApiError extends Error {
  constructor(message, { status = 0, code = 'FAILED', body } = {}) {
    super(message);
    this.name = 'ApiError';
    this.status = status;
    this.code = code;
    this.body = body;
  }
}

export function createApi({ base = '', fetchImpl = (...a) => globalThis.fetch(...a) } = {}) {
  async function request(method, path, body, { raw = false, headers = {} } = {}) {
    const init = { method: method.toUpperCase(), headers: { ...headers } };
    if (body !== undefined && body !== null) {
      if (typeof body === 'string' || body instanceof ArrayBuffer || ArrayBuffer.isView(body)
          || (typeof Blob !== 'undefined' && body instanceof Blob)) {
        init.body = body;
      } else {
        init.body = JSON.stringify(body);
        init.headers['Content-Type'] = 'application/json';
      }
    }
    let res;
    try {
      res = await fetchImpl(base + path, init);
    } catch (err) {
      throw new ApiError(`network error: ${err.message || err}`, { code: 'NETWORK' });
    }
    if (!res.ok) {
      let data = null;
      try { data = await res.json(); } catch {}
      throw new ApiError(data?.error || `${init.method} ${path}: HTTP ${res.status}`,
        { status: res.status, code: data?.code || 'FAILED', body: data });
    }
    if (raw) return res;
    const type = res.headers.get('content-type') || '';
    if (res.status === 204) return null;
    if (type.includes('json')) return res.json();
    const text = await res.text();
    try { return JSON.parse(text); } catch { return text; }
  }
  const api = (method, path, body) => request(method, path, body);
  api.request = request;
  return api;
}
