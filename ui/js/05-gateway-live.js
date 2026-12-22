// ============================================================================
// 05-gateway-live.js — Live HTTP + WebSocket Implementation of ITorrentGateway
// ============================================================================
class LiveTorrentGateway {
  constructor(i18n, onUnauthorized) {
    this.i18n = i18n;
    this.onUnauthorized = onUnauthorized;
    this.isDemo = false;
    this.ws = null;
    this.wsReconnectTimer = null;
    this.sessionRefreshTimer = null;
    this.active = false;
  }

  async _fetch(url, opts = {}) {
    const res = await fetch(url, { credentials: 'same-origin', ...opts });
    if (res.status === 401) {
      this.onUnauthorized(this.i18n.tr('session_expired'));
      throw new Error(this.i18n.tr('auth_required'));
    }
    return res;
  }

  async _json(url, opts = {}) {
    const res = await this._fetch(url, opts);
    const data = await res.json().catch(() => ({}));
    if (!res.ok) throw new Error(data.error || ('HTTP ' + res.status));
    return data;
  }

  async checkAuth() {
    const res = await fetch('/api/auth/me', { credentials: 'same-origin' });
    const data = await res.json().catch(() => ({}));
    return {
      ok: res.ok,
      authenticated: Boolean(res.ok && data.authenticated),
      authEnabled: Boolean(data.auth_enabled)
    };
  }

  async login(username, password) {
    const res = await fetch('/api/auth/login', {
      method: 'POST',
      credentials: 'same-origin',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ username, password })
    });
    const data = await res.json().catch(() => ({}));
    if (!res.ok) {
      throw new Error(data.error || this.i18n.tr('login_err_http', { status: res.status }));
    }
    return data;
  }

  async logout() {
    this.disconnectStream();
    try {
      await fetch('/api/auth/logout', { method: 'POST', credentials: 'same-origin' });
    } catch (_) {}
  }

  connectStream(handlers) {
    this.active = true;
    this._clearTimers();
    this._closeSocket();

    const openWs = () => {
      if (!this.active) return;
      this._closeSocket();
      const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
      const ws = new WebSocket(`${proto}//${window.location.host}/ws`);
      this.ws = ws;
      handlers.onStatus('WS: Connecting...');

      ws.onopen = () => handlers.onStatus('WS: Connected');
      ws.onmessage = (ev) => {
        try {
          const msg = JSON.parse(ev.data);
          if (msg.type === 'snapshot') handlers.onSnapshot(msg);
          else if (msg.type === 'delta') handlers.onDelta(msg);
        } catch (_) {}
      };
      ws.onclose = async () => {
        if (!this.active || this.ws !== ws) return;
        handlers.onStatus('WS: Reconnecting...');
        try {
          const res = await fetch('/api/auth/me', { credentials: 'same-origin' });
          if (res.status === 401) {
            this.onUnauthorized(this.i18n.tr('session_expired'));
            return;
          }
        } catch (_) {}
        if (this.active) {
          this.wsReconnectTimer = setTimeout(openWs, 1500);
        }
      };
      ws.onerror = () => ws.close();
    };

    openWs();
    this.sessionRefreshTimer = setInterval(async () => {
      if (!this.active) return;
      try {
        const res = await fetch('/api/auth/refresh', { method: 'POST', credentials: 'same-origin' });
        if (res.status === 401) this.onUnauthorized(this.i18n.tr('session_expired'));
      } catch (_) {}
    }, 20 * 60 * 1000);
  }

  disconnectStream() {
    this.active = false;
    this._clearTimers();
    this._closeSocket();
  }

  _clearTimers() {
    if (this.wsReconnectTimer) { clearTimeout(this.wsReconnectTimer); this.wsReconnectTimer = null; }
    if (this.sessionRefreshTimer) { clearInterval(this.sessionRefreshTimer); this.sessionRefreshTimer = null; }
  }

  _closeSocket() {
    if (this.ws) {
      const old = this.ws;
      this.ws = null;
      try { old.close(); } catch (_) {}
    }
  }

  getSettings() {
    return this._json('/api/settings');
  }

  saveSettings(payload) {
    return this._json('/api/settings', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(payload)
    });
  }

  checkPort() {
    return this._json('/api/network/port-check', { method: 'POST' });
  }

  evictCache() {
    return this._json('/api/cache/evict', { method: 'POST' });
  }

  listApiKeys() {
    return this._json('/api/keys');
  }

  createApiKey(name, scope) {
    return this._json('/api/keys', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ name, scope })
    });
  }

  revokeApiKey(id) {
    return this._json(`/api/keys/${encodeURIComponent(id)}`, { method: 'DELETE' });
  }

  setFavorite(id, favorite) {
    return this._json('/api/torrents/favorite', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ id: String(id), favorite: Boolean(favorite) })
    });
  }

  bulkAction(action, ids, deleteFiles = false) {
    return this._json('/api/torrents/action', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ action, ids, delete_files: Boolean(deleteFiles) })
    });
  }

  getTorrentFiles(id, signal) {
    return this._json(`/api/torrents/${encodeURIComponent(id)}/files`, { signal });
  }

  addMagnets(magnets) {
    return this._json('/api/torrents/add', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ magnets })
    });
  }

  async addTorrentFile(file) {
    const buf = await file.arrayBuffer();
    return this._json('/api/torrents/add', {
      method: 'POST',
      headers: { 'Content-Type': 'application/octet-stream' },
      body: buf
    });
  }
}
