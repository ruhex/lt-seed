// ============================================================================
// 06-gateway-demo.js — Offline file:// Implementation of ITorrentGateway (LSP/DIP)
// ============================================================================
class DemoTorrentGateway {
  constructor(store) {
    this.store = store;
    this.isDemo = true;
    this.timer = null;
    this.settings = {
      bt_port: 51413,
      encryption_mode: 'prefer',
      enable_utp: true,
      enable_pex: true,
      enable_dht: true,
      enable_lsd: false,
      enable_upnp: false,
      upload_multiplier: 1.5,
      block_tracker_stats: false,
      add_torrents_paused: false,
      idle_cache_evict_min: 15,
      smart_queue_enabled: true,
      smart_queue_strategy: 'balanced',
      smart_queue_min_active: 3,
      smart_queue_max_active: 8,
      smart_queue_slow_kib: 150,
      smart_queue_target_mib: 0,
      smart_queue_current_slots: 3,
      smart_queue_peak_bps: 62 * 1024 * 1024,
      smart_queue_auto_target_bps: 48 * 1024 * 1024,
      smart_queue_saturated: false,
      smart_queue_channel_loaded: true,
      client_profile: 'qbittorrent-5.0.4',
      peer_fingerprint: '-qB5040-',
      user_agent: 'qBittorrent/5.0.4',
      handshake_client_version: 'qBittorrent/5.0.4',
      peer_id_restart_required: false,
      ipv4_listening: true,
      ipv6_listening: false
    };
    this.apiKeys = [];
  }

  async checkAuth() {
    return { ok: true, authenticated: true, authEnabled: false };
  }
  async login() { return { ok: true }; }
  async logout() {}

  connectStream(handlers) {
    handlers.onStatus('DEMO: 2,500 torrents');
    const prefixes = ['Ubuntu', 'Debian', 'ArchLinux', 'Fedora', '4K.HDR.Movie', 'Lossless.FLAC', 'Dataset.ImageNet', 'Blender.OpenMovie'];
    const list = [];
    for (let i = 0; i < 2500; i++) {
      const r = Math.random();
      const status = r > 0.12 ? 'seeding' : (r > 0.04 ? 'downloading' : 'paused');
      const size = Math.floor((0.8 + Math.random() * 65) * 1024 ** 3);
      const uploaded = Math.floor(size * (0.2 + Math.random() * 8));
      list.push({
        id: String(i + 1),
        name: `${prefixes[i % prefixes.length]}.v${(i % 12) + 1}.${2020 + (i % 7)}.x265-RELEASE_${String(i).padStart(4, '0')}`,
        postUrl: `https://rutracker.org/forum/viewtopic.php?t=${6500000 + i}`,
        trackerHost: 'rutracker.org',
        size,
        status,
        progress: status === 'seeding' ? 1 : (0.12 + Math.random() * 0.82),
        upRate: status === 'seeding' ? Math.floor(Math.random() * 18 * 1024 * 1024) : 0,
        dlRate: status === 'downloading' ? Math.floor(Math.random() * 25 * 1024 * 1024) : 0,
        uploaded,
        ratio: uploaded / size,
        peers: status === 'paused' ? 0 : Math.floor(Math.random() * 45),
        addedAt: Math.floor(Date.now() / 1000) - i * 3600,
        favorite: i < 5
      });
    }
    handlers.onSnapshot({ torrents: list, telemetry: this._telemetry(list) });

    this.timer = setInterval(() => {
      const arr = Array.from(this.store.map.values());
      const changed = [];
      for (let i = 0; i < 40 && arr.length > 0; i++) {
        const t = arr[Math.floor(Math.random() * arr.length)];
        if (t.status === 'seeding') {
          t.upRate = Math.floor(Math.random() * 22 * 1024 * 1024);
          t.uploaded += t.upRate;
          t.ratio = t.uploaded / t.size;
          changed.push({ ...t });
        }
      }
      handlers.onDelta({ updated: changed, removed: [], telemetry: this._telemetry(arr) });
    }, 1000);
  }

  disconnectStream() {
    if (this.timer) { clearInterval(this.timer); this.timer = null; }
  }

  _telemetry(arr) {
    let upRate = 0, dlRate = 0, peers = 0;
    for (const t of arr) {
      upRate += t.upRate || 0;
      dlRate += t.dlRate || 0;
      peers += t.peers || 0;
    }
    return {
      upRate, dlRate, peers,
      processRssBytes: 24 * 1024 ** 2,
      ramUsedBytes: 2.1 * 1024 ** 3,
      pageCacheBytes: 18.4 * 1024 ** 3,
      ramTotalBytes: 32 * 1024 ** 3,
      ssdWriteBps: 0.4 * 1024 * 1024,
      blockTrackerStats: this.settings.block_tracker_stats,
      smartQueueEnabled: this.settings.smart_queue_enabled,
      smartQueueSlots: this.settings.smart_queue_current_slots,
      smartQueueMax: this.settings.smart_queue_max_active,
      smartQueueStrategy: this.settings.smart_queue_strategy,
      smartQueuePeakBps: this.settings.smart_queue_peak_bps,
      smartQueueSaturated: this.settings.smart_queue_saturated,
      smartQueueLoaded: this.settings.smart_queue_channel_loaded
    };
  }

  async getSettings() { return { ...this.settings }; }
  async saveSettings(patch) {
    Object.assign(this.settings, patch);
    if (patch.smart_queue_reset_peak) this.settings.smart_queue_peak_bps = 0;
    return { ...this.settings };
  }
  async checkPort() {
    return {
      ipv4: { listening: true, external: 'open' },
      ipv6: { listening: false, external: 'unavailable', detail: 'no IPv6' }
    };
  }
  async evictCache() { return { ok: true, queued: 12 }; }
  async listApiKeys() { return { keys: [...this.apiKeys] }; }
  async createApiKey(name, scope = 'full') {
    const rnd = Array.from({ length: 64 }, () => Math.floor(Math.random() * 16).toString(16)).join('');
    const key = 'lts_' + rnd;
    const record = {
      id: rnd.slice(0, 16),
      name: String(name || 'Demo'),
      prefix: key.slice(0, 12),
      scope,
      created_at: Math.floor(Date.now() / 1000),
      last_used_at: 0
    };
    this.apiKeys.unshift(record);
    return { ok: true, key, record };
  }
  async revokeApiKey(id) {
    this.apiKeys = this.apiKeys.filter(k => k.id !== id);
    return { ok: true, id };
  }
  async setFavorite() { return { ok: true }; }

  async bulkAction(action, ids) {
    if (action === 'delete') {
      this.store.applyDelta([], ids);
    } else {
      const updated = [];
      for (const id of ids) {
        const t = this.store.map.get(String(id));
        if (!t) continue;
        const next = { ...t, status: action === 'pause' ? 'paused' : 'seeding' };
        if (next.status === 'paused') { next.upRate = 0; next.dlRate = 0; next.peers = 0; }
        updated.push(next);
      }
      this.store.applyDelta(updated, []);
    }
    return { ok: true };
  }

  async getTorrentFiles(id) {
    const t = this.store.map.get(String(id));
    const name = t ? t.name : 'Demo';
    return {
      id: String(id),
      name,
      save_path: '/mnt/torrents',
      files: [{ index: 0, path: `${name}/video.mp4`, size: t ? t.size : 1024 ** 3, done: t ? t.size : 1024 ** 3, exists: true }]
    };
  }

  async addMagnets(magnets) {
    const status = this.settings.add_torrents_paused ? 'paused' : 'downloading';
    const updated = magnets.map((l, idx) => ({
      id: String(Date.now() + idx),
      name: l.slice(0, 64),
      size: 4.2 * 1024 ** 3,
      status,
      progress: 0,
      upRate: 0,
      dlRate: status === 'paused' ? 0 : 45 * 1024 ** 2,
      uploaded: 0,
      ratio: 0,
      peers: status === 'paused' ? 0 : 12,
      addedAt: Math.floor(Date.now() / 1000),
      favorite: false
    }));
    this.store.applyDelta(updated, []);
    return { added: updated.length };
  }

  async addTorrentFile(file) {
    const status = this.settings.add_torrents_paused ? 'paused' : 'downloading';
    this.store.applyDelta([{
      id: String(Date.now() + Math.floor(Math.random() * 1000)),
      name: file.name.replace(/\.torrent$/i, ''),
      size: 8.5 * 1024 ** 3,
      status,
      progress: 0,
      upRate: 0,
      dlRate: status === 'paused' ? 0 : 30 * 1024 ** 2,
      uploaded: 0,
      ratio: 0,
      peers: status === 'paused' ? 0 : 18,
      addedAt: Math.floor(Date.now() / 1000),
      favorite: false
    }], []);
    return { added: 1 };
  }
}
