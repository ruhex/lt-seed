// ============================================================================
// 10-app.js — Composition Root (DIP: wires Store, Gateway, Views & Controllers)
// ============================================================================
hydrateIcons(document);

const i18n = new I18nService(LOCALES);
const store = new TorrentStore();
const toast = new ToastView();
const modals = new ModalManager();

let isAuthenticated = false;
let authEnabled = false;

const wsBadge = document.getElementById('ws-status');
const ltBadge = document.getElementById('lt-version');
const loginScreen = document.getElementById('login-screen');
const loginErr = document.getElementById('login-err');
const logoutBtn = document.getElementById('logout-btn');
const sqToggleBtn = document.getElementById('sq-toggle-btn');
const sqToggleLabel = document.getElementById('sq-toggle-label');
const sqDot = document.getElementById('sq-dot');
const statsToggleBtn = document.getElementById('stats-toggle-btn');
const statsToggleLabel = document.getElementById('stats-toggle-label');
const searchInputEl = document.getElementById('search');
const searchClearBtn = document.getElementById('search-clear');
const resetFiltersBtn = document.getElementById('btn-reset-filters');

function showLogin(msg = '') {
  isAuthenticated = false;
  gateway.disconnectStream();
  wsBadge.textContent = 'Auth required';
  logoutBtn.classList.remove('show');
  loginErr.textContent = msg;
  loginScreen.classList.add('open');
  setTimeout(() => document.getElementById('login-pass').focus(), 20);
}

function hideLogin() {
  loginScreen.classList.remove('open');
  loginErr.textContent = '';
  logoutBtn.classList.toggle('show', authEnabled);
}

const isFilePreview = window.location.protocol === 'file:';
const gateway = isFilePreview
  ? new DemoTorrentGateway(store)
  : new LiveTorrentGateway(i18n, (msg) => showLogin(msg));

// Header & Toolbar Presenters
function renderSmartQueueButton() {
  const sq = store.smartQueue;
  sqToggleBtn.classList.toggle('active', sq.enabled);
  sqDot.className = 'sq-dot' + (sq.enabled ? (sq.saturated ? ' saturated' : (sq.loaded ? ' loaded' : '')) : '');
  if (sq.enabled) {
    sqToggleLabel.textContent = (typeof sq.slots === 'number' && typeof sq.max === 'number')
      ? `${sq.slots}/${sq.max}` : 'ON';
    const stratKey = sq.strategy === 'srpt' ? 'sq_strat_srpt' : (sq.strategy === 'fifo_fav' ? 'sq_strat_fifo_fav' : 'sq_strat_balanced');
    const peak = sq.peakBps > 0 ? i18n.tr('sq_peak', { v: Fmt.bytes(sq.peakBps) + '/s' }) : '';
    const state = sq.saturated ? i18n.tr('sq_saturated') : (sq.loaded ? i18n.tr('sq_loaded') : '');
    sqToggleBtn.title = i18n.tr('sq_on_tip', {
      strat: i18n.tr(stratKey), slots: sq.slots ?? '—', max: sq.max ?? '—', peak, state
    });
  } else {
    sqToggleLabel.textContent = 'OFF';
    sqToggleBtn.title = i18n.tr('sq_off_tip');
  }
  sqToggleBtn.setAttribute('aria-label', sqToggleBtn.title);
}

function renderStatsButton() {
  const blocked = store.statsBlocked;
  statsToggleBtn.classList.toggle('blocked', blocked);
  document.getElementById('stats-ico-on').style.display = blocked ? 'none' : '';
  document.getElementById('stats-ico-off').style.display = blocked ? '' : 'none';
  statsToggleLabel.textContent = blocked ? i18n.tr('stats_off_short') : i18n.tr('stats_on_short');
  statsToggleBtn.title = blocked ? i18n.tr('stats_off_tip') : i18n.tr('stats_on_tip');
  statsToggleBtn.setAttribute('aria-label', statsToggleBtn.title);
}

function renderTelemetry(t) {
  if (!t) return;
  document.getElementById('t-up').textContent = Fmt.bitsRate(t.upRate);
  document.getElementById('t-dl').textContent = Fmt.bitsRate(t.dlRate);
  if (typeof t.processRssBytes === 'number' && t.processRssBytes > 0) {
    document.getElementById('t-proc-ram').textContent = Fmt.bytes(t.processRssBytes);
  }
  if (t.ramTotalBytes > 0) {
    const cacheBytes = t.pageCacheBytes || 0;
    const pct = Math.round((cacheBytes / t.ramTotalBytes) * 100);
    document.getElementById('t-cache').textContent = `${Fmt.bytes(cacheBytes)} (${pct}%)`;
    document.getElementById('stat-cache').title = i18n.tr('cache_tip', {
      cache: Fmt.bytes(cacheBytes),
      used: Fmt.bytes(t.ramUsedBytes || 0),
      total: Fmt.bytes(t.ramTotalBytes)
    });
  }
  document.getElementById('t-ssd').textContent = ((t.ssdWriteBps || 0) / (1024 * 1024)).toFixed(2) + ' MB/s';
  document.getElementById('t-peers').textContent = (t.peers || 0).toLocaleString();
  if (t.libtorrentVersion) ltBadge.textContent = 'libtorrent ' + t.libtorrentVersion;
  if (typeof t.peerIdRestartRequired === 'boolean') {
    document.getElementById('peerid-restart-warn').classList.toggle('show', t.peerIdRestartRequired);
  }
  renderStatsButton();
  renderSmartQueueButton();
}

function syncFilterUi() {
  searchClearBtn.classList.toggle('show', searchInputEl.value.length > 0);
  resetFiltersBtn.classList.toggle('show', store.hasActiveFilters());
  document.querySelectorAll('#filter-tabs .tab').forEach(el => {
    el.classList.toggle('active', el.dataset.filter === store.filterStatus);
  });
}

// Actions
async function toggleFavorite(idStr) {
  const t = store.map.get(idStr);
  if (!t) return;
  const prev = Boolean(t.favorite);
  t.favorite = !prev;
  if (store.filterStatus === 'favorites' || store.sortKey === 'favorite') store.applyFilterAndSort();
  else { store._recomputeCounts(); tableView.render(); }
  filesModal.syncFavoriteUi();

  try {
    await gateway.setFavorite(idStr, !prev);
  } catch (err) {
    const cur = store.map.get(idStr);
    if (cur) cur.favorite = prev;
    store.applyFilterAndSort();
    filesModal.syncFavoriteUi();
    toast.show(i18n.tr('toast_fav_err', { err: err.message }), true);
  }
}

async function executeBulk(action, ids, deleteFiles = false) {
  if (!ids || ids.length === 0) return;
  try {
    await gateway.bulkAction(action, ids, deleteFiles);
    if (action === 'delete') {
      store.removeFromSelection(ids);
      filesModal.handleRemovedIds(ids.map(String));
      toast.show(deleteFiles
        ? i18n.tr('toast_deleted_files', { n: ids.length })
        : i18n.tr('toast_deleted_list', { n: ids.length }));
    }
  } catch (err) {
    toast.show(i18n.tr('toast_op_err', { err: err.message }), true);
  }
}

// Instantiate Views & Controllers
const mediaViewer = new MediaViewerController(i18n, gateway);
const deleteModal = new DeleteModalController(store, i18n, (ids, withFiles) => executeBulk('delete', ids, withFiles));
const filesModal = new FilesModalController(store, gateway, i18n, toast, mediaViewer, {
  onToggleFav: (id) => toggleFavorite(id),
  onRequestDelete: (id) => deleteModal.open([id], filesModal.activeInfo ? filesModal.activeInfo.name : null)
});
const settingsModal = new SettingsModalController(store, gateway, i18n, toast);
const addModal = new AddTorrentController(gateway, i18n, toast, () => gateway.isDemo || isAuthenticated);
const tableView = new VirtualTableView(store, i18n, {
  onToggleFav: (id) => toggleFavorite(id),
  onOpenFiles: (id) => filesModal.open(id)
});

// Register modals in exact z-index top-down order for layered Esc closing
modals.register('delete-modal', () => deleteModal.close());
modals.register('media-modal', () => mediaViewer.close());
modals.register('settings-modal', () => settingsModal.close());
modals.register('files-modal', () => filesModal.close());
modals.register('add-modal', () => addModal.close());

// Store Subscriptions
store.on('counts', (c) => {
  document.getElementById('c-all').textContent = c.all;
  document.getElementById('c-fav').textContent = c.fav;
  document.getElementById('c-seed').textContent = c.seed;
  document.getElementById('c-dl').textContent = c.dl;
  document.getElementById('c-pause').textContent = c.pause;
});
store.on('list', () => {
  syncFilterUi();
  tableView.updateSortHeaders();
  tableView.render();
  filesModal.syncFavoriteUi();
});
store.on('rows', () => {
  tableView.render();
  filesModal.syncFavoriteUi();
});
store.on('selection', () => tableView.render());
store.on('telemetry', (t) => renderTelemetry(t));
store.on('removed', (ids) => filesModal.handleRemovedIds(ids));

// Global UI Event Bindings
document.getElementById('lang-btn').addEventListener('click', () => i18n.toggle());

logoutBtn.addEventListener('click', async () => {
  await gateway.logout();
  store.clearAll();
  showLogin('');
});

document.getElementById('login-form').addEventListener('submit', async (ev) => {
  ev.preventDefault();
  const btn = document.getElementById('login-btn');
  const user = document.getElementById('login-user').value.trim();
  const pass = document.getElementById('login-pass').value;
  loginErr.textContent = '';
  btn.disabled = true;
  try {
    await gateway.login(user, pass);
    document.getElementById('login-pass').value = '';
    authEnabled = true;
    isAuthenticated = true;
    hideLogin();
    startStream();
  } catch (err) {
    loginErr.textContent = err.message || i18n.tr('login_err_net', { err: '' });
  } finally {
    btn.disabled = false;
  }
});

document.querySelectorAll('[data-bulk]').forEach(btn => {
  btn.addEventListener('click', () => {
    const ids = Array.from(store.selected);
    if (ids.length === 0) return;
    const action = btn.dataset.bulk;
    if (action === 'delete') deleteModal.open(ids);
    else executeBulk(action, ids, false);
  });
});

sqToggleBtn.addEventListener('click', async () => {
  const next = !store.smartQueue.enabled;
  sqToggleBtn.disabled = true;
  try {
    const data = await gateway.saveSettings({ smart_queue_enabled: next });
    store.smartQueue = {
      enabled: Boolean(data.smart_queue_enabled),
      slots: data.smart_queue_current_slots,
      max: data.smart_queue_max_active,
      strategy: data.smart_queue_strategy,
      saturated: Boolean(data.smart_queue_saturated),
      peakBps: data.smart_queue_peak_bps || 0,
      loaded: Boolean(data.smart_queue_channel_loaded)
    };
    renderSmartQueueButton();
    toast.show(data.smart_queue_enabled
      ? i18n.tr('toast_sq_on', { slots: data.smart_queue_current_slots, max: data.smart_queue_max_active })
      : i18n.tr('toast_sq_off'));
  } catch (err) {
    toast.show(i18n.tr('toast_op_err', { err: err.message }), true);
  } finally {
    sqToggleBtn.disabled = false;
  }
});

statsToggleBtn.addEventListener('click', async () => {
  const next = !store.statsBlocked;
  statsToggleBtn.disabled = true;
  try {
    const data = await gateway.saveSettings({ block_tracker_stats: next });
    store.statsBlocked = Boolean(data.block_tracker_stats);
    renderStatsButton();
    toast.show(store.statsBlocked ? i18n.tr('toast_stats_blocked') : i18n.tr('toast_stats_enabled'));
  } catch (err) {
    toast.show(i18n.tr('toast_op_err', { err: err.message }), true);
  } finally {
    statsToggleBtn.disabled = false;
  }
});

document.getElementById('filter-tabs').addEventListener('click', (e) => {
  const tab = e.target.closest('.tab');
  if (!tab) return;
  tableView.scrollToTop();
  store.setFilter(tab.dataset.filter);
});

const debouncedSearch = Fmt.debounce((val) => {
  tableView.scrollToTop();
  store.setSearch(val);
}, 100);

searchInputEl.addEventListener('input', (e) => {
  searchClearBtn.classList.toggle('show', e.target.value.length > 0);
  debouncedSearch(e.target.value);
});
searchInputEl.addEventListener('keydown', (e) => {
  if (e.key === 'Escape') {
    if (searchInputEl.value) {
      searchInputEl.value = '';
      tableView.scrollToTop();
      store.setSearch('');
    } else {
      searchInputEl.blur();
    }
  }
});
searchClearBtn.addEventListener('click', () => {
  searchInputEl.value = '';
  tableView.scrollToTop();
  store.setSearch('');
  searchInputEl.focus();
});
resetFiltersBtn.addEventListener('click', () => {
  searchInputEl.value = '';
  tableView.scrollToTop();
  store.resetFilters();
});

const mobileSortEl = document.getElementById('mobile-sort');
if (mobileSortEl) {
  mobileSortEl.addEventListener('change', () => {
    const key = mobileSortEl.value;
    store.setSortExplicit(key, (key === 'name' || key === 'trackerHost') ? 1 : -1);
  });
}
document.getElementById('mobile-sort-dir').addEventListener('click', () => store.toggleSortDir());

// Keyboard Shortcuts (respecting modal stack!)
document.addEventListener('keydown', (e) => {
  if (e.key === 'Escape' && modals.closeTopmost()) {
    e.preventDefault();
    return;
  }
  if (mediaViewer.isOpen() && !document.getElementById('delete-modal').classList.contains('open')) {
    if (e.key === 'ArrowLeft' && document.activeElement !== mediaViewer.video && document.activeElement !== mediaViewer.audio) {
      e.preventDefault(); mediaViewer.step(-1);
    } else if (e.key === 'ArrowRight' && document.activeElement !== mediaViewer.video && document.activeElement !== mediaViewer.audio) {
      e.preventDefault(); mediaViewer.step(1);
    }
    return;
  }
  if (modals.isAnyOpen()) return;
  if (e.key === '/' && document.activeElement.tagName !== 'INPUT' && document.activeElement.tagName !== 'TEXTAREA') {
    e.preventDefault();
    searchInputEl.focus();
  }
});

// React to Language Changes across all components
i18n.onChange(() => {
  renderStatsButton();
  renderSmartQueueButton();
  if (store.telemetry) renderTelemetry(store.telemetry);
  if (store.lastSettings) settingsModal.populate(store.lastSettings);
  tableView.invalidateLocaleCache();
  tableView.render();
  filesModal.syncFavoriteUi();
  filesModal.rerenderIfOpen();
  addModal.updateFilesLabel();
});

// Stream & Bootstrap
function startStream() {
  gateway.connectStream({
    onStatus: (txt) => { wsBadge.textContent = txt; },
    onSnapshot: (msg) => store.applySnapshot(msg.torrents, msg.telemetry),
    onDelta: (msg) => store.applyDelta(msg.updated, msg.removed, msg.telemetry)
  });
}

async function bootstrap() {
  i18n.setLang(i18n.lang);
  try {
    const auth = await gateway.checkAuth();
    authEnabled = auth.authEnabled;
    if (auth.authenticated) {
      isAuthenticated = true;
      hideLogin();
      startStream();
    } else {
      showLogin('');
    }
  } catch (_) {
    wsBadge.textContent = 'Server offline';
    setTimeout(bootstrap, 2000);
  }
}

bootstrap();
