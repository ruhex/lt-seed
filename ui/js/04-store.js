// ============================================================================
// 04-store.js — Reactive Torrent State Store (SRP: owns data, filter, sort, selection)
// ============================================================================
class TorrentStore {
  constructor() {
    this.DEFAULT_SORT_KEY = 'addedAt';
    this.DEFAULT_SORT_DIR = -1;
    this.VOLATILE_SORT_KEYS = new Set(['upRate', 'dlRate', 'uploaded', 'ratio', 'peers', 'progress']);

    this.map = new Map();
    this.filtered = [];
    this.selected = new Set();
    this.filterStatus = 'all';
    this.searchQuery = '';
    this.sortKey = this.DEFAULT_SORT_KEY;
    this.sortDir = this.DEFAULT_SORT_DIR;
    this.totalAllBytes = 0;
    this.filteredBytes = 0;
    this.counts = { all: 0, fav: 0, seed: 0, dl: 0, pause: 0 };

    this.isPointerOverRows = false;
    this.pendingResort = false;
    this.lastAutoSortAt = 0;

    this.statsBlocked = false;
    this.smartQueue = { enabled: true, slots: 3, max: 8, strategy: 'balanced', saturated: false, peakBps: 0, loaded: false };
    this.telemetry = null;
    this.lastSettings = null;

    this._subs = new Map();
  }

  on(event, fn) {
    if (!this._subs.has(event)) this._subs.set(event, new Set());
    this._subs.get(event).add(fn);
    return () => this._subs.get(event).delete(fn);
  }

  emit(event, payload) {
    const set = this._subs.get(event);
    if (!set) return;
    for (const fn of set) fn(payload);
  }

  applySnapshot(torrents, telemetry) {
    this.map.clear();
    for (const t of (torrents || [])) {
      this.map.set(String(t.id), t);
    }
    for (const id of Array.from(this.selected)) {
      if (!this.map.has(id)) this.selected.delete(id);
    }
    this.applyFilterAndSort();
    if (telemetry) this.setTelemetry(telemetry);
  }

  applyDelta(updated, removed, telemetry) {
    let structuralChange = false;
    let sortKeyChanged = false;
    let updatedAny = false;
    const removedIds = [];

    for (const t of (updated || [])) {
      const idStr = String(t.id);
      const prev = this.map.get(idStr);
      if (!prev) {
        structuralChange = true;
      } else {
        if (prev.status !== t.status || prev.name !== t.name ||
            prev.trackerHost !== t.trackerHost || prev.postUrl !== t.postUrl ||
            Boolean(prev.favorite) !== Boolean(t.favorite) || prev.size !== t.size) {
          structuralChange = true;
        }
        if (prev[this.sortKey] !== t[this.sortKey]) {
          sortKeyChanged = true;
        }
      }
      this.map.set(idStr, t);
      updatedAny = true;
    }

    for (const id of (removed || [])) {
      const s = String(id);
      this.map.delete(s);
      this.selected.delete(s);
      removedIds.push(s);
      structuralChange = true;
      updatedAny = true;
    }

    if (telemetry) this.setTelemetry(telemetry);
    if (removedIds.length > 0) this.emit('removed', removedIds);

    if (updatedAny) {
      if (structuralChange) {
        this.applyFilterAndSort();
      } else {
        for (let i = 0; i < this.filtered.length; i++) {
          const latest = this.map.get(String(this.filtered[i].id));
          if (latest) this.filtered[i] = latest;
        }
        this._recomputeCounts();
        if (sortKeyChanged && this.VOLATILE_SORT_KEYS.has(this.sortKey)) {
          const now = performance.now();
          if (this.isPointerOverRows || (now - this.lastAutoSortAt) < 2500) {
            this.pendingResort = true;
            this.emit('rows');
          } else {
            this.applyFilterAndSort();
          }
        } else if (sortKeyChanged) {
          this.applyFilterAndSort();
        } else {
          this.emit('rows');
        }
      }
    }
  }

  setTelemetry(t) {
    this.telemetry = t;
    if (typeof t.blockTrackerStats === 'boolean') {
      this.statsBlocked = t.blockTrackerStats;
    }
    if (typeof t.smartQueueEnabled === 'boolean') {
      this.smartQueue = {
        enabled: t.smartQueueEnabled,
        slots: t.smartQueueSlots,
        max: t.smartQueueMax,
        strategy: t.smartQueueStrategy,
        saturated: Boolean(t.smartQueueSaturated),
        peakBps: t.smartQueuePeakBps || 0,
        loaded: Boolean(t.smartQueueLoaded)
      };
    }
    this.emit('telemetry', t);
  }

  setFilter(status) {
    this.filterStatus = status;
    this.applyFilterAndSort();
  }

  setSearch(q) {
    this.searchQuery = q;
    this.applyFilterAndSort();
  }

  setSort(key) {
    if (this.sortKey === key) this.sortDir *= -1;
    else {
      this.sortKey = key;
      this.sortDir = (key === 'name' || key === 'trackerHost') ? 1 : -1;
    }
    this.applyFilterAndSort();
  }

  setSortExplicit(key, dir) {
    this.sortKey = key;
    this.sortDir = dir;
    this.applyFilterAndSort();
  }

  toggleSortDir() {
    this.sortDir *= -1;
    this.applyFilterAndSort();
  }

  resetFilters() {
    this.searchQuery = '';
    this.filterStatus = 'all';
    this.sortKey = this.DEFAULT_SORT_KEY;
    this.sortDir = this.DEFAULT_SORT_DIR;
    this.applyFilterAndSort();
  }

  hasActiveFilters() {
    return Boolean(
      this.searchQuery.trim() ||
      this.filterStatus !== 'all' ||
      this.sortKey !== this.DEFAULT_SORT_KEY ||
      this.sortDir !== this.DEFAULT_SORT_DIR
    );
  }

  setRowSelected(id, checked) {
    const s = String(id);
    if (checked) this.selected.add(s);
    else this.selected.delete(s);
    this.emit('selection');
  }

  toggleSelectVisible(checked) {
    if (checked) {
      for (const t of this.filtered) this.selected.add(String(t.id));
    } else {
      for (const t of this.filtered) this.selected.delete(String(t.id));
    }
    this.emit('selection');
  }

  removeFromSelection(ids) {
    for (const id of ids) this.selected.delete(String(id));
    this.emit('selection');
  }

  clearAll() {
    this.map.clear();
    this.selected.clear();
    this.applyFilterAndSort();
  }

  getSelectAllState() {
    if (this.filtered.length === 0) return { checked: false, indeterminate: false };
    let hit = 0;
    for (const t of this.filtered) {
      if (this.selected.has(String(t.id))) hit++;
    }
    return {
      checked: hit === this.filtered.length,
      indeterminate: hit > 0 && hit < this.filtered.length
    };
  }

  selectedBytes() {
    let sum = 0;
    for (const id of this.selected) {
      const item = this.map.get(id);
      if (item) sum += (item.size || 0);
    }
    return sum;
  }

  _recomputeCounts() {
    let seed = 0, dl = 0, pause = 0, fav = 0, totalBytes = 0;
    for (const t of this.map.values()) {
      totalBytes += (t.size || 0);
      if (t.favorite) fav++;
      if (t.status === 'seeding') seed++;
      else if (t.status === 'downloading' || t.status === 'checking' || t.status === 'queued') dl++;
      else if (t.status === 'paused') pause++;
    }
    this.totalAllBytes = totalBytes;
    this.counts = { all: this.map.size, fav, seed, dl, pause };
    this.emit('counts', this.counts);
  }

  applyFilterAndSort() {
    this.pendingResort = false;
    this.lastAutoSortAt = performance.now();
    this._recomputeCounts();

    const q = this.searchQuery.trim().toLowerCase();
    const list = [];
    let filtBytes = 0;
    for (const t of this.map.values()) {
      if (this.filterStatus === 'favorites' && !t.favorite) continue;
      if (this.filterStatus === 'seeding' && t.status !== 'seeding') continue;
      if (this.filterStatus === 'downloading' &&
          t.status !== 'downloading' && t.status !== 'checking' && t.status !== 'queued') continue;
      if (this.filterStatus === 'paused' && t.status !== 'paused') continue;
      if (q) {
        const hay = ((t.name || '') + ' ' + (t.trackerHost || '') + ' ' + (t.postUrl || '')).toLowerCase();
        if (!hay.includes(q)) continue;
      }
      list.push(t);
      filtBytes += (t.size || 0);
    }
    this.filteredBytes = filtBytes;

    const key = this.sortKey;
    const dir = this.sortDir;
    list.sort((a, b) => {
      let va = a[key];
      let vb = b[key];
      let cmp = 0;
      if (key === 'favorite') {
        cmp = ((va ? 1 : 0) - (vb ? 1 : 0)) * dir;
      } else if (typeof va === 'string' || typeof vb === 'string') {
        cmp = String(va || '').localeCompare(String(vb || '')) * dir;
      } else {
        cmp = ((va || 0) - (vb || 0)) * dir;
      }
      if (cmp !== 0) return cmp;
      const addCmp = (b.addedAt || 0) - (a.addedAt || 0);
      if (addCmp !== 0) return addCmp;
      return String(a.id).localeCompare(String(b.id));
    });

    this.filtered = list;
    this.emit('list');
  }
}
