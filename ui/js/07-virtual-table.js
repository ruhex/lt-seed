// ============================================================================
// 07-virtual-table.js — Virtualized Table & Mobile Card Renderer
// ============================================================================
class VirtualTableView {
  constructor(store, i18n, callbacks) {
    this.store = store;
    this.i18n = i18n;
    this.cb = callbacks; // { onToggleFav(id), onOpenFiles(id) }

    this.BUFFER_ROWS = 8;
    this.viewport = document.getElementById('viewport');
    this.spacer = document.getElementById('spacer');
    this.rowsEl = document.getElementById('rows');
    this.selectAllEl = document.getElementById('select-all');
    this.footInfoEl = document.getElementById('foot-info');
    this.renderMsEl = document.getElementById('render-ms');

    this.activeRowHeight = this.getRowHeight();
    this.lastRenderStart = -1;
    this.rowNodePool = new Map();
    this._scrollRaf = 0;
    this._resizeRaf = 0;

    this._bindEvents();
  }

  getRowHeight() {
    return window.innerWidth <= 1024 ? 104 : 38;
  }

  _bindEvents() {
    this.viewport.addEventListener('scroll', () => {
      if (this._scrollRaf) return;
      this._scrollRaf = requestAnimationFrame(() => {
        this._scrollRaf = 0;
        this.render();
      });
    });

    this.viewport.addEventListener('mouseenter', () => { this.store.isPointerOverRows = true; });
    this.viewport.addEventListener('mouseleave', () => {
      this.store.isPointerOverRows = false;
      if (this.store.pendingResort) this.store.applyFilterAndSort();
    });

    window.addEventListener('resize', () => {
      if (this._resizeRaf) return;
      this._resizeRaf = requestAnimationFrame(() => {
        this._resizeRaf = 0;
        this.syncScrollbarGutter();
        this.render();
      });
    });

    this.rowsEl.addEventListener('change', (e) => {
      const id = e.target && e.target.dataset ? e.target.dataset.selId : null;
      if (!id) return;
      this.store.setRowSelected(id, e.target.checked);
    });

    this.rowsEl.addEventListener('click', (e) => {
      const favBtn = e.target.closest('[data-fav-id]');
      if (favBtn) {
        e.stopPropagation();
        this.cb.onToggleFav(favBtn.dataset.favId);
        return;
      }
      const nameEl = e.target.closest('[data-open-files]');
      if (nameEl) this.cb.onOpenFiles(nameEl.dataset.openFiles);
    });

    this.selectAllEl.addEventListener('change', (e) => {
      this.store.toggleSelectVisible(e.target.checked);
    });

    document.querySelectorAll('#table-head > div[data-sort]').forEach(el => {
      el.addEventListener('click', () => this.store.setSort(el.dataset.sort));
    });
  }

  syncScrollbarGutter() {
    const sb = Math.max(0, this.viewport.offsetWidth - this.viewport.clientWidth);
    document.documentElement.style.setProperty('--sb-w', sb + 'px');
  }

  scrollToTop() {
    this.viewport.scrollTop = 0;
  }

  invalidateLocaleCache() {
    for (const entry of this.rowNodePool.values()) {
      entry.c.status = null;
      entry.c.isFav = null;
      entry.c.name = null;
      entry.c.postKey = null;
      entry.c.addedSec = null;
    }
  }

  updateSortHeaders() {
    document.querySelectorAll('#table-head > div[data-sort]').forEach(el => {
      const active = el.dataset.sort === this.store.sortKey;
      el.classList.toggle('sort-active', active);
      const arrow = el.querySelector('.sort-arrow');
      if (arrow) arrow.textContent = active ? (this.store.sortDir < 0 ? '▼' : '▲') : '';
    });
    const mSort = document.getElementById('mobile-sort');
    const mDir = document.getElementById('mobile-sort-dir');
    if (mSort && mSort.value !== this.store.sortKey) {
      if (Array.from(mSort.options).some(o => o.value === this.store.sortKey)) {
        mSort.value = this.store.sortKey;
      }
    }
    if (mDir) mDir.textContent = this.store.sortDir < 0 ? '▼' : '▲';
  }

  _createRowNode(idStr) {
    const el = document.createElement('div');
    el.className = 'row';
    el.dataset.id = idStr;

    const cbWrap = document.createElement('div');
    cbWrap.className = 'c-cb';
    const cb = document.createElement('input');
    cb.type = 'checkbox';
    cb.dataset.selId = idStr;
    cbWrap.appendChild(cb);

    const favWrap = document.createElement('div');
    favWrap.className = 'c-fav';
    const favBtn = document.createElement('button');
    favBtn.type = 'button';
    favBtn.className = 'fav-btn';
    favBtn.dataset.favId = idStr;
    favWrap.appendChild(favBtn);

    const name = document.createElement('div');
    name.className = 'name-cell c-name';
    name.dataset.openFiles = idStr;

    const post = document.createElement('div');
    post.className = 'post-cell c-post';

    const date = document.createElement('div');
    date.className = 'mono date-cell c-date';

    const size = document.createElement('div');
    size.className = 'mono num c-size';

    const stWrap = document.createElement('div');
    stWrap.className = 'status-cell c-status';
    const stTop = document.createElement('div');
    stTop.className = 'status-top';
    const stPill = document.createElement('span');
    stPill.className = 'status-pill';
    const pct = document.createElement('span');
    pct.className = 'pct';
    stTop.append(stPill, pct);
    const pbar = document.createElement('div');
    pbar.className = 'pbar';
    const pbarFill = document.createElement('div');
    pbarFill.className = 'pbar-fill';
    pbar.appendChild(pbarFill);
    stWrap.append(stTop, pbar);

    const up = document.createElement('div');
    up.className = 'mono num up c-up';
    const dl = document.createElement('div');
    dl.className = 'mono num down c-dl';
    const uploaded = document.createElement('div');
    uploaded.className = 'mono num c-uploaded';
    const ratio = document.createElement('div');
    ratio.className = 'mono num c-ratio';
    const peers = document.createElement('div');
    peers.className = 'mono num c-peers';

    const metrics = document.createElement('div');
    metrics.className = 'row-metrics';
    metrics.append(up, dl, uploaded, ratio, peers);

    el.append(cbWrap, favWrap, name, post, date, size, stWrap, metrics);
    return {
      el, cb, favBtn, name, post, date, size, stWrap, stPill, pct, pbarFill, up, dl, uploaded, ratio, peers,
      c: {}
    };
  }

  _patchRowNode(entry, t, isSel) {
    const c = entry.c;
    const i18n = this.i18n;

    if (c.isSel !== isSel) {
      c.isSel = isSel;
      entry.el.classList.toggle('selected', isSel);
      entry.cb.checked = isSel;
    }

    const isFav = Boolean(t.favorite);
    if (c.isFav !== isFav) {
      c.isFav = isFav;
      entry.favBtn.classList.toggle('active', isFav);
      entry.favBtn.textContent = isFav ? '★' : '☆';
      entry.favBtn.title = isFav ? i18n.tr('fav_remove') : i18n.tr('fav_add');
    }

    const nameStr = t.name || String(t.id);
    if (c.name !== nameStr) {
      c.name = nameStr;
      entry.name.textContent = nameStr;
      entry.name.title = nameStr + i18n.tr('name_hint');
    }

    const postKey = (t.postUrl || '') + '|' + (t.trackerHost || '');
    if (c.postKey !== postKey) {
      c.postKey = postKey;
      entry.post.textContent = '';
      const hasHttpPost = typeof t.postUrl === 'string' && /^https?:\/\//i.test(t.postUrl);
      if (hasHttpPost) {
        const a = document.createElement('a');
        a.className = 'post-link';
        a.href = t.postUrl;
        a.target = '_blank';
        a.rel = 'noopener noreferrer';
        a.title = t.postUrl;
        a.textContent = '↗ ' + (t.trackerHost || i18n.tr('col_post'));
        entry.post.appendChild(a);
      } else {
        const sp = document.createElement('span');
        sp.className = 'post-muted';
        if (t.trackerHost) {
          sp.title = i18n.tr('no_post_url');
          sp.textContent = t.trackerHost;
        } else {
          sp.textContent = '—';
        }
        entry.post.appendChild(sp);
      }
    }

    const addedSec = t.addedAt || 0;
    if (c.addedSec !== addedSec) {
      c.addedSec = addedSec;
      entry.date.textContent = Fmt.addedDate(addedSec);
      entry.date.title = Fmt.addedTitle(addedSec, i18n);
    }

    const sizeStr = Fmt.bytes(t.size);
    if (c.sizeStr !== sizeStr) {
      c.sizeStr = sizeStr;
      entry.size.textContent = sizeStr;
    }

    const rawProg = typeof t.progress === 'number' ? t.progress : (t.status === 'seeding' ? 1 : 0);
    const pctNum = Math.max(0, Math.min(100, rawProg * 100));
    const pctStr = pctNum >= 99.95 ? '100%' : pctNum.toFixed(1) + '%';
    const qPos = typeof t.queuePos === 'number' ? t.queuePos : -1;

    if (c.status !== t.status || c.pctStr !== pctStr || c.qPos !== qPos) {
      c.status = t.status;
      c.pctStr = pctStr;
      c.qPos = qPos;
      const stClass =
        t.status === 'seeding' ? 'st-seed'
        : t.status === 'checking' ? 'st-check'
        : t.status === 'queued' ? 'st-queue'
        : t.status === 'downloading' ? 'st-dl'
        : 'st-pause';
      const stText =
        t.status === 'seeding' ? i18n.tr('st_seeding')
        : t.status === 'checking' ? i18n.tr('st_checking')
        : t.status === 'queued' ? (qPos >= 0 ? i18n.tr('st_queued_pos', { n: qPos + 1 }) : i18n.tr('st_queued'))
        : t.status === 'downloading' ? i18n.tr('st_downloading')
        : i18n.tr('st_paused');
      const barClass =
        t.status === 'seeding' ? 'seed'
        : t.status === 'checking' ? 'check'
        : t.status === 'queued' ? 'queue'
        : t.status === 'paused' ? 'pause'
        : '';
      entry.stPill.className = 'status-pill ' + stClass;
      entry.stPill.textContent = stText;
      entry.pct.textContent = pctStr;
      entry.stWrap.title = `${stText}: ${pctStr}`;
      entry.pbarFill.className = 'pbar-fill' + (barClass ? ' ' + barClass : '');
      entry.pbarFill.style.width = pctNum.toFixed(1) + '%';
    }

    const upStr = Fmt.rate(t.upRate);
    if (c.upStr !== upStr) { c.upStr = upStr; entry.up.textContent = upStr; }
    const dlStr = Fmt.rate(t.dlRate);
    if (c.dlStr !== dlStr) { c.dlStr = dlStr; entry.dl.textContent = dlStr; }
    const uploadedStr = Fmt.bytes(t.uploaded);
    if (c.uploadedStr !== uploadedStr) { c.uploadedStr = uploadedStr; entry.uploaded.textContent = uploadedStr; }
    const ratioStr = typeof t.ratio === 'number' ? t.ratio.toFixed(2) : String(t.ratio);
    if (c.ratioStr !== ratioStr) { c.ratioStr = ratioStr; entry.ratio.textContent = ratioStr; }
    const peersStr = String(t.peers ?? 0);
    if (c.peersStr !== peersStr) { c.peersStr = peersStr; entry.peers.textContent = peersStr; }
  }

  render() {
    const t0 = performance.now();
    const rowH = this.getRowHeight();
    const list = this.store.filtered;

    if (rowH !== this.activeRowHeight) {
      this.activeRowHeight = rowH;
      this.lastRenderStart = -1;
    }
    this.spacer.style.height = (list.length * this.activeRowHeight) + 'px';

    const scrollTop = this.viewport.scrollTop;
    const viewHeight = this.viewport.clientHeight;
    const start = Math.max(0, Math.floor(scrollTop / this.activeRowHeight) - this.BUFFER_ROWS);
    const end = Math.min(list.length, Math.ceil((scrollTop + viewHeight) / this.activeRowHeight) + this.BUFFER_ROWS);

    if (this.lastRenderStart !== start) {
      this.lastRenderStart = start;
      this.rowsEl.style.transform = `translateY(${start * this.activeRowHeight}px)`;
    }

    const visibleIds = new Set();
    for (let i = start; i < end; i++) visibleIds.add(String(list[i].id));

    for (const [idStr, entry] of this.rowNodePool) {
      if (!visibleIds.has(idStr)) {
        entry.el.remove();
        this.rowNodePool.delete(idStr);
      }
    }

    let cursor = this.rowsEl.firstChild;
    for (let i = start; i < end; i++) {
      const item = list[i];
      const idStr = String(item.id);
      let entry = this.rowNodePool.get(idStr);
      if (!entry) {
        entry = this._createRowNode(idStr);
        this.rowNodePool.set(idStr, entry);
      }
      this._patchRowNode(entry, item, this.store.selected.has(idStr));
      if (entry.el !== cursor) this.rowsEl.insertBefore(entry.el, cursor);
      else cursor = cursor.nextSibling;
    }

    // Sync select-all checkbox (checked + indeterminate)
    const sa = this.store.getSelectAllState();
    this.selectAllEl.checked = sa.checked;
    this.selectAllEl.indeterminate = sa.indeterminate;

    // Sync selection bar & footer
    const selCount = this.store.selected.size;
    document.body.classList.toggle('has-selection', selCount > 0);
    const selPart = selCount > 0
      ? this.i18n.tr('foot_selected', { n: selCount, size: Fmt.bytes(this.store.selectedBytes()) })
      : this.i18n.tr('foot_selected_zero');
    const shownPart = list.length === this.store.map.size
      ? this.i18n.tr('foot_total', { n: this.store.map.size, size: Fmt.bytes(this.store.totalAllBytes) })
      : this.i18n.tr('foot_shown', {
          n: list.length, size: Fmt.bytes(this.store.filteredBytes),
          total: this.store.map.size, totalSize: Fmt.bytes(this.store.totalAllBytes)
        });
    this.footInfoEl.textContent = `${shownPart} | ${selPart}`;
    this.renderMsEl.textContent = (performance.now() - t0).toFixed(2);
    this.syncScrollbarGutter();
  }
}
