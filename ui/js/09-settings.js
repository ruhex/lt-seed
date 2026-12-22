// ============================================================================
// 09-settings.js — Tabbed Settings Modal Controller
// ============================================================================
class SettingsModalController {
  constructor(store, gateway, i18n, toast) {
    this.store = store;
    this.gateway = gateway;
    this.i18n = i18n;
    this.toast = toast;

    this.modal = document.getElementById('settings-modal');
    this.profileEl = document.getElementById('set-client-profile');
    this.fpEl = document.getElementById('set-fp');
    this.uaEl = document.getElementById('set-ua');
    this.hvEl = document.getElementById('set-hv');
    this.restartHintEl = document.getElementById('set-restart-hint');
    this.restartWarnEl = document.getElementById('peerid-restart-warn');
    this.psV4 = document.getElementById('ps-v4');
    this.psV6 = document.getElementById('ps-v6');
    this.saveBtn = document.getElementById('btn-save-settings');
    this.apiNameEl = document.getElementById('api-key-name');
    this.apiScopeEl = document.getElementById('api-key-scope');
    this.apiRevealEl = document.getElementById('api-key-reveal');
    this.apiSecretEl = document.getElementById('api-key-secret');
    this.apiCurlEl = document.getElementById('api-key-curl');
    this.apiListEl = document.getElementById('api-keys-list');
    this.apiKeys = [];

    this.profiles = new Map([
      ['qbittorrent-5.0.4', { peer_fingerprint: '-qB5040-', user_agent: 'qBittorrent/5.0.4', handshake_client_version: 'qBittorrent/5.0.4' }],
      ['qbittorrent-4.6.7', { peer_fingerprint: '-qB4670-', user_agent: 'qBittorrent/4.6.7', handshake_client_version: 'qBittorrent/4.6.7' }],
      ['deluge-2.1.1', { peer_fingerprint: '-DE211s-', user_agent: 'Deluge/2.1.1 libtorrent/2.0.10.0', handshake_client_version: 'Deluge 2.1.1' }],
      ['rtorrent-0.9.8', { peer_fingerprint: '-lt0D80-', user_agent: 'rtorrent/0.9.8/0.13.8', handshake_client_version: 'libTorrent 0.13.8' }],
      ['utorrent-2.2.1', { peer_fingerprint: '-UT2210-', user_agent: 'uTorrent/2210(25302)', handshake_client_version: 'µTorrent 2.2.1' }],
      ['ktorrent-24.08', { peer_fingerprint: '-KT2408-', user_agent: 'KTorrent/24.08.0', handshake_client_version: 'KTorrent 24.08.0' }],
      ['transmission-4.0.6', { peer_fingerprint: '-TR4060-', user_agent: 'Transmission/4.0.6', handshake_client_version: 'Transmission 4.0.6' }],
      ['lt-seed', { peer_fingerprint: '-LT2130-', user_agent: 'LT-Seed/0.1.0 libtorrent/2.1.3.0', handshake_client_version: 'LT-Seed/0.1.0' }]
    ]);

    this._bindEvents();
  }

  _bindEvents() {
    document.getElementById('settings-btn').addEventListener('click', () => this.open());
    document.getElementById('btn-save-settings').addEventListener('click', () => this.save());
    document.getElementById('btn-port-check').addEventListener('click', () => this.checkPort());
    document.getElementById('btn-evict-cache').addEventListener('click', () => this.evictCache());
    document.getElementById('btn-reset-sq-peak').addEventListener('click', () => this.resetPeak());
    document.getElementById('btn-create-api-key').addEventListener('click', () => this.createApiKey());
    document.getElementById('btn-copy-api-key').addEventListener('click', () => this._copyText(this.apiSecretEl.value));
    document.getElementById('btn-copy-api-curl').addEventListener('click', () => this._copyText(this.apiCurlEl.value));
    this.apiNameEl.addEventListener('keydown', (e) => {
      if (e.key === 'Enter') { e.preventDefault(); this.createApiKey(); }
    });
    this.apiListEl.addEventListener('click', (e) => {
      const btn = e.target.closest('[data-revoke-key]');
      if (btn) this.revokeApiKey(btn.dataset.revokeKey);
    });

    document.getElementById('settings-tabs').addEventListener('click', (e) => {
      const btn = e.target.closest('[data-settings-tab]');
      if (btn) this.switchTab(btn.dataset.settingsTab);
    });

    this.profileEl.addEventListener('change', () => this._syncClientFields(this.profileEl.value));
  }

  switchTab(name) {
    document.querySelectorAll('#settings-tabs .settings-tab').forEach(btn => {
      btn.classList.toggle('active', btn.dataset.settingsTab === name);
    });
    document.querySelectorAll('#settings-modal .settings-pane').forEach(pane => {
      pane.classList.toggle('active', pane.dataset.settingsPane === name);
    });
    this.saveBtn.style.display = name === 'api' ? 'none' : '';
    if (name === 'api') this.loadApiKeys();
  }

  _syncClientFields(profileId, customData = null) {
    const isCustom = profileId === 'custom';
    this.fpEl.readOnly = !isCustom;
    this.uaEl.readOnly = !isCustom;
    this.hvEl.readOnly = !isCustom;
    if (!isCustom && this.profiles.has(profileId)) {
      const p = this.profiles.get(profileId);
      this.fpEl.value = p.peer_fingerprint;
      this.uaEl.value = p.user_agent;
      this.hvEl.value = p.handshake_client_version;
    } else if (customData) {
      this.fpEl.value = customData.peer_fingerprint || '';
      this.uaEl.value = customData.user_agent || '';
      this.hvEl.value = customData.handshake_client_version || '';
    }
  }

  _renderPortBadge(el, st) {
    if (!st) { el.textContent = '—'; el.className = 'ps-checking'; return; }
    const tag = st.listening ? '' : ' (not listening)';
    if (st.external === 'open') { el.textContent = 'Open' + tag; el.className = 'ps-open'; }
    else if (st.external === 'closed') { el.textContent = 'Closed' + tag; el.className = 'ps-closed'; }
    else if (st.external === 'unavailable') { el.textContent = 'Unavailable' + (st.detail ? ` (${st.detail})` : ''); el.className = 'ps-unavail'; }
    else { el.textContent = 'Error' + (st.detail ? ` (${st.detail})` : ''); el.className = 'ps-error'; }
  }

  populate(s) {
    if (!s) return;
    this.store.lastSettings = s;
    if (Array.isArray(s.available_profiles)) {
      this.profiles.clear();
      for (const p of s.available_profiles) this.profiles.set(p.id, p);
    }
    document.getElementById('set-bt-port').value = s.bt_port || 51413;
    document.getElementById('set-encryption').value = s.encryption_mode || 'prefer';
    document.getElementById('set-utp').checked = Boolean(s.enable_utp);
    document.getElementById('set-pex').checked = Boolean(s.enable_pex);
    document.getElementById('set-dht').checked = Boolean(s.enable_dht);
    document.getElementById('set-lsd').checked = Boolean(s.enable_lsd);
    document.getElementById('set-upnp').checked = Boolean(s.enable_upnp);
    document.getElementById('set-upload-mult').value = typeof s.upload_multiplier === 'number' ? s.upload_multiplier : 1.0;
    document.getElementById('set-idle-cache-min').value = typeof s.idle_cache_evict_min === 'number' ? s.idle_cache_evict_min : 15;
    document.getElementById('set-add-mode').value = s.add_torrents_paused ? 'paused' : 'start';
    document.getElementById('set-sq-enabled').checked = typeof s.smart_queue_enabled === 'boolean' ? s.smart_queue_enabled : true;
    document.getElementById('set-sq-strategy').value = s.smart_queue_strategy || 'balanced';
    document.getElementById('set-sq-min').value = typeof s.smart_queue_min_active === 'number' ? s.smart_queue_min_active : 3;
    document.getElementById('set-sq-max').value = typeof s.smart_queue_max_active === 'number' ? s.smart_queue_max_active : 8;
    document.getElementById('set-sq-slow').value = typeof s.smart_queue_slow_kib === 'number' ? s.smart_queue_slow_kib : 150;
    document.getElementById('set-sq-target').value = typeof s.smart_queue_target_mib === 'number' ? s.smart_queue_target_mib : 0;

    const sqSt = document.getElementById('set-sq-status');
    if (sqSt && typeof s.smart_queue_current_slots === 'number') {
      const target = s.smart_queue_auto_target_bps > 0 ? Fmt.bytes(s.smart_queue_auto_target_bps) + '/s' : this.i18n.tr('sq_auto');
      const peak = s.smart_queue_peak_bps > 0 ? Fmt.bytes(s.smart_queue_peak_bps) + '/s' : this.i18n.tr('sq_measuring');
      const state = s.smart_queue_saturated ? this.i18n.tr('sq_saturated') : (s.smart_queue_channel_loaded ? this.i18n.tr('sq_loaded') : '');
      sqSt.textContent = this.i18n.tr('sq_status_line', {
        slots: s.smart_queue_current_slots, max: s.smart_queue_max_active, peak, target, state
      });
    }

    this.profileEl.value = s.client_profile || 'qbittorrent-5.0.4';
    this._syncClientFields(this.profileEl.value, s);

    const needRestart = Boolean(s.peer_id_restart_required);
    this.restartWarnEl.classList.toggle('show', needRestart);
    this.restartHintEl.style.display = needRestart ? 'block' : 'none';

    this.psV4.textContent = s.ipv4_listening ? this.i18n.tr('port_listening') : this.i18n.tr('port_not_bound');
    this.psV4.className = s.ipv4_listening ? 'ps-checking' : 'ps-unavail';
    this.psV6.textContent = s.ipv6_listening ? this.i18n.tr('port_listening') : this.i18n.tr('port_not_bound');
    this.psV6.className = s.ipv6_listening ? 'ps-checking' : 'ps-unavail';
  }

  async open() {
    this.modal.classList.add('open');
    this.apiRevealEl.classList.remove('show');
    try {
      const data = await this.gateway.getSettings();
      this.populate(data);
      const activeTab = document.querySelector('#settings-tabs .settings-tab.active')?.dataset?.settingsTab;
      if (activeTab === 'api') this.loadApiKeys();
    } catch (err) {
      this.toast.show(this.i18n.tr('toast_settings_load_err', { err: err.message }), true);
    }
  }

  close() {
    this.modal.classList.remove('open');
    this.apiRevealEl.classList.remove('show');
    this.apiSecretEl.value = '';
    this.apiCurlEl.value = '';
  }

  async _copyText(text) {
    if (!text) return;
    try {
      await navigator.clipboard.writeText(text);
      this.toast.show(this.i18n.tr('toast_copied', { v: text.length > 36 ? text.slice(0, 36) + '…' : text }));
    } catch (_) {
      this.apiSecretEl.select();
      document.execCommand('copy');
      this.toast.show(this.i18n.tr('toast_copied', { v: 'API Key' }));
    }
  }

  async loadApiKeys() {
    try {
      const data = await this.gateway.listApiKeys();
      this.apiKeys = Array.isArray(data?.keys) ? data.keys : [];
      this.renderApiKeys();
    } catch (err) {
      this.toast.show(this.i18n.tr('toast_op_err', { err: err.message }), true);
    }
  }

  renderApiKeys() {
    this.apiListEl.innerHTML = '';
    if (!this.apiKeys.length) {
      const empty = document.createElement('div');
      empty.className = 'api-key-empty';
      empty.textContent = this.i18n.tr('api_keys_empty');
      this.apiListEl.appendChild(empty);
      return;
    }
    for (const k of this.apiKeys) {
      const row = document.createElement('div');
      row.className = 'api-key-row';

      const info = document.createElement('div');
      info.className = 'api-key-info';

      const head = document.createElement('div');
      head.className = 'api-key-head';

      const title = document.createElement('span');
      title.className = 'api-key-title';
      title.textContent = k.name;

      const badge = document.createElement('span');
      badge.className = `api-scope-badge ${k.scope === 'read' ? 'read' : 'full'}`;
      badge.textContent = k.scope === 'read' ? 'READ' : 'FULL';

      const prefix = document.createElement('span');
      prefix.className = 'api-key-prefix';
      prefix.textContent = `${k.prefix}…`;

      head.append(title, badge, prefix);

      const meta = document.createElement('div');
      meta.className = 'api-key-meta';
      const createdStr = Fmt.addedDate(k.created_at);
      const usedStr = k.last_used_at > 0 ? Fmt.addedDate(k.last_used_at) : this.i18n.tr('api_key_never_used');
      meta.textContent = this.i18n.tr('api_key_meta', { created: createdStr, used: usedStr });

      info.append(head, meta);

      const revokeBtn = document.createElement('button');
      revokeBtn.type = 'button';
      revokeBtn.className = 'btn btn-danger btn-xs';
      revokeBtn.dataset.revokeKey = k.id;
      revokeBtn.textContent = this.i18n.tr('api_key_revoke');

      row.append(info, revokeBtn);
      this.apiListEl.appendChild(row);
    }
  }

  async createApiKey() {
    const name = this.apiNameEl.value.trim();
    if (!name) {
      this.toast.show(this.i18n.tr('val_api_key_name'), true);
      this.apiNameEl.focus();
      return;
    }
    const scope = this.apiScopeEl.value || 'full';
    const btn = document.getElementById('btn-create-api-key');
    btn.disabled = true;
    try {
      const data = await this.gateway.createApiKey(name, scope);
      this.apiNameEl.value = '';
      const rawKey = data.key || '';
      const base = window.location.origin && window.location.origin !== 'null'
        ? window.location.origin
        : 'http://localhost:9091';
      this.apiSecretEl.value = rawKey;
      this.apiCurlEl.value = `curl -H "Authorization: Bearer ${rawKey}" ${base}/api/torrents`;
      this.apiRevealEl.classList.add('show');
      this.toast.show(this.i18n.tr('toast_api_key_created'));
      await this.loadApiKeys();
    } catch (err) {
      this.toast.show(this.i18n.tr('toast_op_err', { err: err.message }), true);
    } finally {
      btn.disabled = false;
    }
  }

  async revokeApiKey(id) {
    try {
      await this.gateway.revokeApiKey(id);
      this.toast.show(this.i18n.tr('toast_api_key_revoked'));
      await this.loadApiKeys();
    } catch (err) {
      this.toast.show(this.i18n.tr('toast_op_err', { err: err.message }), true);
    }
  }

  async checkPort() {
    const btn = document.getElementById('btn-port-check');
    btn.disabled = true;
    this.psV4.textContent = 'Checking...'; this.psV4.className = 'ps-checking';
    this.psV6.textContent = 'Checking...'; this.psV6.className = 'ps-checking';
    try {
      const data = await this.gateway.checkPort();
      this._renderPortBadge(this.psV4, data.ipv4);
      this._renderPortBadge(this.psV6, data.ipv6);
    } catch (err) {
      this.psV4.textContent = 'Error'; this.psV4.className = 'ps-error';
      this.psV6.textContent = 'Error'; this.psV6.className = 'ps-error';
      this.toast.show(this.i18n.tr('toast_port_err', { err: err.message }), true);
    } finally {
      btn.disabled = false;
    }
  }

  async evictCache() {
    const btn = document.getElementById('btn-evict-cache');
    btn.disabled = true;
    try {
      const data = await this.gateway.evictCache();
      this.toast.show(this.i18n.tr('toast_evict_ok', { n: data.queued || 0 }));
    } catch (err) {
      this.toast.show(this.i18n.tr('toast_op_err', { err: err.message }), true);
    } finally {
      btn.disabled = false;
    }
  }

  async resetPeak() {
    const btn = document.getElementById('btn-reset-sq-peak');
    btn.disabled = true;
    try {
      const data = await this.gateway.saveSettings({ smart_queue_reset_peak: true });
      this.populate(data);
      this.toast.show(this.i18n.tr('toast_peak_reset'));
    } catch (err) {
      this.toast.show(this.i18n.tr('toast_op_err', { err: err.message }), true);
    } finally {
      btn.disabled = false;
    }
  }

  async save() {
    const btPort = parseInt(document.getElementById('set-bt-port').value, 10);
    const mult = parseFloat(document.getElementById('set-upload-mult').value);
    const idleCacheMin = parseInt(document.getElementById('set-idle-cache-min').value, 10);
    const sqMin = parseInt(document.getElementById('set-sq-min').value, 10);
    const sqMax = parseInt(document.getElementById('set-sq-max').value, 10);
    const sqSlow = parseInt(document.getElementById('set-sq-slow').value, 10);
    const sqTarget = parseInt(document.getElementById('set-sq-target').value, 10);

    const rules = [
      [isNaN(btPort) || btPort < 1024 || btPort > 65535, 'network', 'val_port'],
      [isNaN(mult) || mult < 0.1 || mult > 100, 'trackers', 'val_mult'],
      [isNaN(idleCacheMin) || idleCacheMin < 0 || idleCacheMin > 1440, 'system', 'val_cache'],
      [isNaN(sqMin) || sqMin < 1 || sqMin > 50 || isNaN(sqMax) || sqMax < sqMin || sqMax > 100, 'downloads', 'val_sq_slots'],
      [isNaN(sqSlow) || sqSlow < 0 || sqSlow > 102400 || isNaN(sqTarget) || sqTarget < 0 || sqTarget > 2000, 'downloads', 'val_sq_speed']
    ];
    for (const [invalid, tab, errKey] of rules) {
      if (invalid) {
        this.switchTab(tab);
        this.toast.show(this.i18n.tr(errKey), true);
        return;
      }
    }

    const payload = {
      bt_port: btPort,
      encryption_mode: document.getElementById('set-encryption').value,
      enable_utp: document.getElementById('set-utp').checked,
      enable_pex: document.getElementById('set-pex').checked,
      enable_dht: document.getElementById('set-dht').checked,
      enable_lsd: document.getElementById('set-lsd').checked,
      enable_upnp: document.getElementById('set-upnp').checked,
      upload_multiplier: mult,
      idle_cache_evict_min: idleCacheMin,
      add_torrents_paused: document.getElementById('set-add-mode').value === 'paused',
      smart_queue_enabled: document.getElementById('set-sq-enabled').checked,
      smart_queue_strategy: document.getElementById('set-sq-strategy').value,
      smart_queue_min_active: sqMin,
      smart_queue_max_active: sqMax,
      smart_queue_slow_kib: sqSlow,
      smart_queue_target_mib: sqTarget,
      client_profile: this.profileEl.value
    };
    if (payload.client_profile === 'custom') {
      payload.peer_fingerprint = this.fpEl.value.trim();
      payload.user_agent = this.uaEl.value.trim();
      payload.handshake_client_version = this.hvEl.value.trim();
    }

    const btn = document.getElementById('btn-save-settings');
    btn.disabled = true;
    try {
      const data = await this.gateway.saveSettings(payload);
      this.populate(data);
      this.toast.show(this.i18n.tr('toast_settings_saved'));
    } catch (err) {
      this.toast.show(this.i18n.tr('toast_settings_err', { err: err.message }), true);
    } finally {
      btn.disabled = false;
    }
  }
}
