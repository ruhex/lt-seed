// ============================================================================
// 08-modals.js — Toast, ModalManager, Files, Media Viewer, Delete & Add Modals
// ============================================================================
class ToastView {
  constructor() {
    this.el = document.getElementById('toast');
    this.timer = null;
  }
  show(text, isError = false) {
    this.el.textContent = text;
    this.el.classList.toggle('error', isError);
    this.el.classList.add('show');
    if (this.timer) clearTimeout(this.timer);
    this.timer = setTimeout(() => this.el.classList.remove('show'), 3200);
  }
}

class ModalManager {
  constructor() {
    this.registry = []; // ordered top-most first when closing on Esc
    this.byId = new Map();

    document.addEventListener('click', (e) => {
      const closeBtn = e.target.closest('[data-close-modal]');
      if (closeBtn) {
        this.close(closeBtn.dataset.closeModal);
        return;
      }
      if (e.target.classList && e.target.classList.contains('modal-backdrop')) {
        this.close(e.target.id);
      }
    });
  }

  register(id, closeFn) {
    const el = document.getElementById(id);
    if (!el) return;
    const entry = { id, el, closeFn };
    this.registry.push(entry);
    this.byId.set(id, entry);
  }

  isAnyOpen() {
    return this.registry.some(m => m.el.classList.contains('open'));
  }

  close(id) {
    const entry = this.byId.get(id);
    if (entry && entry.el.classList.contains('open')) {
      entry.closeFn();
      return true;
    }
    return false;
  }

  closeTopmost() {
    for (const m of this.registry) {
      if (m.el.classList.contains('open')) {
        m.closeFn();
        return true;
      }
    }
    return false;
  }
}

class MediaViewerController {
  constructor(i18n, gateway) {
    this.i18n = i18n;
    this.gateway = gateway;
    this.modal = document.getElementById('media-modal');
    this.video = document.getElementById('media-video');
    this.img = document.getElementById('media-img');
    this.audio = document.getElementById('media-audio');
    this.error = document.getElementById('media-error');
    this.preloadImg = new Image();
    this.playlist = [];
    this.pos = -1;

    document.getElementById('btn-media-prev').addEventListener('click', () => this.step(-1));
    document.getElementById('btn-media-next').addEventListener('click', () => this.step(1));

    this.video.addEventListener('error', () => {
      if (!this.isOpen() || this.pos < 0) return;
      const item = this.playlist[this.pos];
      this.video.style.display = 'none';
      this.error.style.display = 'block';
      this.error.innerHTML =
        `${Fmt.escapeHtml(this.i18n.tr('media_video_err'))}<br>` +
        `<a class="btn btn-primary" style="margin-top:10px;display:inline-flex;text-decoration:none;" href="${Fmt.escapeHtml(item ? item.dlUrl : '#')}" download>${Fmt.escapeHtml(this.i18n.tr('dl_file'))}</a>`;
    });

    this.img.addEventListener('error', () => {
      if (!this.isOpen()) return;
      this.img.style.display = 'none';
      this.error.style.display = 'block';
      this.error.textContent = this.i18n.tr('media_img_err');
    });
  }

  isOpen() { return this.modal.classList.contains('open'); }
  setPlaylist(list) { this.playlist = list; }

  stop() {
    this.video.pause();
    this.video.removeAttribute('src');
    this.video.load();
    this.video.style.display = 'none';
    this.audio.pause();
    this.audio.removeAttribute('src');
    this.audio.load();
    this.audio.style.display = 'none';
    this.img.removeAttribute('src');
    this.img.style.display = 'none';
    this.error.style.display = 'none';
    this.error.innerHTML = '';
  }

  showAt(pos, onOpenHook) {
    if (this.playlist.length === 0) return;
    this.pos = ((pos % this.playlist.length) + this.playlist.length) % this.playlist.length;
    const item = this.playlist[this.pos];
    this.stop();
    if (onOpenHook) onOpenHook();

    const baseName = item.path.split('/').pop() || item.path;
    document.getElementById('media-counter').textContent = `${this.pos + 1} / ${this.playlist.length}`;
    const titleEl = document.getElementById('media-title');
    titleEl.textContent = `${baseName} (${Fmt.bytes(item.size)})`;
    titleEl.title = item.path;
    document.getElementById('media-dl-link').href = item.dlUrl;
    document.getElementById('btn-media-prev').disabled = this.playlist.length <= 1;
    document.getElementById('btn-media-next').disabled = this.playlist.length <= 1;

    if (this.gateway.isDemo) {
      this.error.style.display = 'block';
      this.error.textContent = this.i18n.tr('media_demo');
      this.modal.classList.add('open');
      return;
    }

    if (item.kind === 'video') {
      this.video.style.display = 'block';
      this.video.src = item.inlineUrl;
      this.video.play().catch(() => {});
    } else if (item.kind === 'image') {
      this.img.style.display = 'block';
      this.img.src = item.inlineUrl;
      if (this.playlist.length > 1) {
        const nextItem = this.playlist[(this.pos + 1) % this.playlist.length];
        if (nextItem.kind === 'image') this.preloadImg.src = nextItem.inlineUrl;
      }
    } else if (item.kind === 'audio') {
      this.audio.style.display = 'block';
      this.audio.src = item.inlineUrl;
      this.audio.play().catch(() => {});
    }
    this.modal.classList.add('open');
  }

  step(delta) {
    if (this.playlist.length <= 1) return;
    this.showAt(this.pos + delta);
  }

  close() {
    this.stop();
    this.modal.classList.remove('open');
    this.pos = -1;
  }
}

class FilesModalController {
  constructor(store, gateway, i18n, toast, mediaViewer, callbacks) {
    this.store = store;
    this.gateway = gateway;
    this.i18n = i18n;
    this.toast = toast;
    this.mediaViewer = mediaViewer;
    this.cb = callbacks; // { onToggleFav(id), onRequestDelete(id) }

    this.modal = document.getElementById('files-modal');
    this.listEl = document.getElementById('files-list');
    this.btnDownloadAll = document.getElementById('btn-download-all');
    this.filesFavBtn = document.getElementById('files-modal-fav');
    this.mediaFavBtn = document.getElementById('media-modal-fav');

    this.activeId = null;
    this.activeInfo = null;
    this.abortCtrl = null;

    this._bindEvents();
  }

  _bindEvents() {
    this.filesFavBtn.addEventListener('click', () => {
      if (this.activeId) this.cb.onToggleFav(this.activeId);
    });
    this.mediaFavBtn.addEventListener('click', () => {
      if (this.activeId) this.cb.onToggleFav(this.activeId);
    });
    document.getElementById('btn-files-delete').addEventListener('click', () => {
      if (this.activeId) this.cb.onRequestDelete(this.activeId);
    });
    document.getElementById('media-delete-btn').addEventListener('click', () => {
      if (this.activeId) this.cb.onRequestDelete(this.activeId);
    });
    document.getElementById('btn-copy-path').addEventListener('click', () => this.copyPath());
    document.getElementById('btn-preview-first').addEventListener('click', () => {
      this.mediaViewer.showAt(0, () => this.syncFavoriteUi());
    });
    this.listEl.addEventListener('click', (e) => {
      const btn = e.target.closest('[data-preview-index]');
      if (!btn) return;
      const idx = parseInt(btn.dataset.previewIndex, 10);
      const pos = this.mediaViewer.playlist.findIndex(x => x.index === idx);
      if (pos >= 0) this.mediaViewer.showAt(pos, () => this.syncFavoriteUi());
    });
  }

  syncFavoriteUi() {
    const t = this.activeId ? this.store.map.get(this.activeId) : null;
    const isFav = Boolean(t && t.favorite);
    for (const btn of [this.filesFavBtn, this.mediaFavBtn]) {
      btn.classList.toggle('active', isFav);
      btn.textContent = isFav ? '★' : '☆';
      btn.title = isFav ? this.i18n.tr('fav_remove') : this.i18n.tr('fav_add');
      btn.setAttribute('aria-label', btn.title);
      btn.disabled = !this.activeId;
    }
  }

  async open(torrentId) {
    if (this.abortCtrl) this.abortCtrl.abort();
    const ctrl = new AbortController();
    this.abortCtrl = ctrl;

    const idStr = String(torrentId);
    this.activeId = idStr;
    this.activeInfo = null;
    this.modal.classList.add('open');
    this.syncFavoriteUi();

    document.getElementById('files-modal-title').textContent = this.i18n.tr('files_loading');
    document.getElementById('files-modal-meta').textContent = '—';
    this.listEl.innerHTML = `<div style="padding:14px;color:var(--muted);">${Fmt.escapeHtml(this.i18n.tr('loading'))}</div>`;
    this.btnDownloadAll.classList.add('btn-disabled');
    this.btnDownloadAll.href = '#';

    try {
      const data = await this.gateway.getTorrentFiles(idStr, ctrl.signal);
      if (ctrl.signal.aborted || this.activeId !== idStr || !this.modal.classList.contains('open')) return;
      this.render(data);
    } catch (err) {
      if (err && err.name === 'AbortError') return;
      if (this.activeId !== idStr) return;
      this.listEl.innerHTML = `<div style="padding:14px;color:var(--danger);">${Fmt.escapeHtml(err.message)}</div>`;
    }
  }

  render(info) {
    if (!info) return;
    this.activeInfo = info;
    this.activeId = String(info.id);
    this.syncFavoriteUi();

    const files = info.files || [];
    const existing = files.filter(f => f.exists);
    const totalSize = files.reduce((s, f) => s + (f.size || 0), 0);

    document.getElementById('files-modal-title').textContent = info.name || info.id;
    document.getElementById('files-modal-meta').textContent =
      this.i18n.tr('files_meta', { total: files.length, exists: existing.length, size: Fmt.bytes(totalSize) });

    const dlLabel = document.getElementById('btn-download-all-label');
    if (existing.length === 0) {
      this.btnDownloadAll.classList.add('btn-disabled');
      this.btnDownloadAll.href = '#';
      dlLabel.textContent = this.i18n.tr('no_files_disk');
    } else if (existing.length === 1) {
      this.btnDownloadAll.classList.remove('btn-disabled');
      this.btnDownloadAll.href = `/api/torrents/${encodeURIComponent(info.id)}/files/${existing[0].index}`;
      dlLabel.textContent = this.i18n.tr('dl_file');
    } else {
      this.btnDownloadAll.classList.remove('btn-disabled');
      this.btnDownloadAll.href = `/api/torrents/${encodeURIComponent(info.id)}/archive.tar`;
      dlLabel.textContent = this.i18n.tr('dl_all_tar', { n: existing.length });
    }

    if (files.length === 0) {
      this.listEl.innerHTML = `<div style="padding:14px;color:var(--muted);">${Fmt.escapeHtml(this.i18n.tr('metadata_loading'))}</div>`;
      document.getElementById('btn-preview-first').style.display = 'none';
      return;
    }

    const playlist = [];
    for (const f of files) {
      const kind = f.exists ? Fmt.mediaKindForPath(f.path) : null;
      if (kind) {
        playlist.push({
          index: f.index, path: f.path, size: f.size, kind,
          inlineUrl: `/api/torrents/${encodeURIComponent(info.id)}/files/${f.index}?inline=1`,
          dlUrl: `/api/torrents/${encodeURIComponent(info.id)}/files/${f.index}`
        });
      }
    }
    this.mediaViewer.setPlaylist(playlist);

    const previewBtn = document.getElementById('btn-preview-first');
    const previewIco = document.getElementById('btn-preview-first-ico');
    const previewCnt = document.getElementById('btn-preview-first-count');
    if (playlist.length > 0) {
      const isImg = playlist[0].kind === 'image';
      previewBtn.style.display = 'inline-flex';
      previewIco.innerHTML = renderIconSvg(isImg ? 'eye' : 'play', 'ico ico-sm');
      previewCnt.textContent = String(playlist.length);
      previewBtn.title = isImg
        ? this.i18n.tr('view_photos', { n: playlist.length })
        : this.i18n.tr('watch_media', { n: playlist.length });
      previewBtn.setAttribute('aria-label', previewBtn.title);
    } else {
      previewBtn.style.display = 'none';
    }

    const prevTip = Fmt.escapeHtml(this.i18n.tr('preview'));
    const dlTip = Fmt.escapeHtml(this.i18n.tr('download'));
    let html = '';
    for (const f of files) {
      const pct = f.size > 0 ? Math.min(100, Math.round((f.done / f.size) * 100)) : 100;
      const dlUrl = `/api/torrents/${encodeURIComponent(info.id)}/files/${f.index}`;
      const safePath = Fmt.escapeHtml(f.path);
      const kind = f.exists ? Fmt.mediaKindForPath(f.path) : null;
      const pBtn = kind
        ? `<button type="button" class="btn btn-icon-xs btn-preview" data-preview-index="${f.index}" title="${prevTip}" aria-label="${prevTip}">${renderIconSvg(kind === 'image' ? 'eye' : 'play', 'ico ico-sm')}</button>`
        : '';
      html += `
        <div class="file-row">
          <div class="file-path" title="${safePath}">${safePath}</div>
          <div class="mono" style="text-align:right;">${Fmt.bytes(f.size)}</div>
          <div class="mono" style="text-align:right;color:${pct === 100 ? 'var(--accent)' : 'var(--muted)'};">${pct}%</div>
          <div class="file-row-actions">
            ${pBtn}
            <a class="btn btn-icon-xs ${f.exists ? '' : 'btn-disabled'}" href="${f.exists ? dlUrl : '#'}" download title="${dlTip}" aria-label="${dlTip}">${renderIconSvg('download', 'ico ico-sm')}</a>
          </div>
        </div>`;
    }
    this.listEl.innerHTML = html;
  }

  rerenderIfOpen() {
    if (this.modal.classList.contains('open') && this.activeInfo) {
      this.render(this.activeInfo);
    }
  }

  handleRemovedIds(removedIds) {
    if (!this.activeId) return;
    if (removedIds.includes(this.activeId)) {
      this.mediaViewer.close();
      this.close();
    }
  }

  async copyPath() {
    if (!this.activeInfo) return;
    const base = this.activeInfo.save_path || '';
    const first = (this.activeInfo.files || [])[0];
    let target = base;
    if (first && first.path) {
      const topDir = first.path.includes('/') ? first.path.split('/')[0] : first.path;
      target = base.replace(/\/+$/, '') + '/' + topDir;
    }
    try {
      await navigator.clipboard.writeText(target);
      this.toast.show(this.i18n.tr('toast_copied', { v: target }));
    } catch (_) {
      this.toast.show(target);
    }
  }

  close() {
    if (this.abortCtrl) { this.abortCtrl.abort(); this.abortCtrl = null; }
    this.modal.classList.remove('open');
    this.activeId = null;
    this.activeInfo = null;
  }
}

class DeleteModalController {
  constructor(store, i18n, onConfirm) {
    this.store = store;
    this.i18n = i18n;
    this.onConfirm = onConfirm;

    this.modal = document.getElementById('delete-modal');
    this.cbFiles = document.getElementById('delete-files-cb');
    this.warnEl = document.getElementById('delete-files-warn');
    this.confirmBtn = document.getElementById('btn-confirm-delete');
    this.textEl = document.getElementById('delete-modal-text');
    this.pendingIds = [];

    this.cbFiles.addEventListener('change', () => {
      const withFiles = this.cbFiles.checked;
      this.warnEl.style.display = withFiles ? 'block' : 'none';
      this.confirmBtn.textContent = withFiles ? this.i18n.tr('delete_with_files') : this.i18n.tr('delete');
    });

    this.confirmBtn.addEventListener('click', () => {
      const ids = this.pendingIds.slice();
      const withFiles = this.cbFiles.checked;
      this.close();
      if (ids.length > 0) this.onConfirm(ids, withFiles);
    });
  }

  open(ids, fallbackName = null) {
    if (!ids || ids.length === 0) return;
    this.pendingIds = ids.map(String);
    this.cbFiles.checked = false;
    this.warnEl.style.display = 'none';
    this.confirmBtn.textContent = this.i18n.tr('delete');
    if (this.pendingIds.length === 1) {
      const t = this.store.map.get(this.pendingIds[0]);
      const name = t ? t.name : (fallbackName || this.pendingIds[0]);
      this.textEl.textContent = this.i18n.tr('delete_one', { name });
    } else {
      this.textEl.textContent = this.i18n.tr('delete_many', { n: this.pendingIds.length });
    }
    this.modal.classList.add('open');
  }

  close() {
    this.modal.classList.remove('open');
    this.pendingIds = [];
  }
}

class AddTorrentController {
  constructor(gateway, i18n, toast, canAcceptDropFn) {
    this.gateway = gateway;
    this.i18n = i18n;
    this.toast = toast;
    this.canAcceptDrop = canAcceptDropFn;

    this.modal = document.getElementById('add-modal');
    this.magnetEl = document.getElementById('magnet-input');
    this.fileInput = document.getElementById('torrent-file');
    this.filesLabel = document.getElementById('modal-files-label');
    this.dropZone = document.getElementById('modal-drop-zone');
    this.dropOverlay = document.getElementById('drop-overlay');
    this.stagedFiles = [];
    this.dragDepth = 0;

    this._bindEvents();
  }

  _bindEvents() {
    document.getElementById('btn-open-add').addEventListener('click', () => this.open());
    document.getElementById('btn-submit-torrents').addEventListener('click', () => this.submit());

    this.fileInput.addEventListener('change', () => {
      this.stagedFiles = Array.from(this.fileInput.files || []);
      this.updateFilesLabel();
    });

    this.dropZone.addEventListener('dragover', (e) => {
      e.preventDefault(); e.stopPropagation();
      this.dropZone.classList.add('dragover');
    });
    this.dropZone.addEventListener('dragleave', () => this.dropZone.classList.remove('dragover'));
    this.dropZone.addEventListener('drop', (e) => {
      e.preventDefault(); e.stopPropagation();
      this.dropZone.classList.remove('dragover');
      this.dragDepth = 0;
      this.dropOverlay.classList.remove('active');
      const { files, magnets } = this._extractDropped(e.dataTransfer);
      if (files.length > 0) { this.stagedFiles = files; this.updateFilesLabel(); }
      if (magnets.length > 0) {
        this.magnetEl.value = (this.magnetEl.value ? this.magnetEl.value + '\n' : '') + magnets.join('\n');
      }
    });

    window.addEventListener('dragenter', (e) => {
      if (!this.canAcceptDrop() || this.modal.classList.contains('open')) return;
      e.preventDefault();
      this.dragDepth++;
      this.dropOverlay.classList.add('active');
    });
    window.addEventListener('dragover', (e) => {
      if (!this.canAcceptDrop()) return;
      e.preventDefault();
      if (e.dataTransfer) e.dataTransfer.dropEffect = 'copy';
    });
    window.addEventListener('dragleave', () => {
      if (!this.canAcceptDrop() || this.modal.classList.contains('open')) return;
      this.dragDepth = Math.max(0, this.dragDepth - 1);
      if (this.dragDepth === 0) this.dropOverlay.classList.remove('active');
    });
    window.addEventListener('drop', async (e) => {
      if (!this.canAcceptDrop()) return;
      e.preventDefault();
      this.dragDepth = 0;
      this.dropOverlay.classList.remove('active');
      if (this.modal.classList.contains('open')) return;
      const { files, magnets } = this._extractDropped(e.dataTransfer);
      if (files.length === 0 && magnets.length === 0) {
        this.toast.show(this.i18n.tr('toast_drop_hint'), true);
        return;
      }
      await this.upload(magnets, files);
    });
  }

  _extractDropped(dt) {
    const files = Array.from(dt.files || []).filter(
      f => /\.torrent$/i.test(f.name) || f.type === 'application/x-bittorrent'
    );
    const raw = dt.getData('text/uri-list') || dt.getData('text/plain') || '';
    const magnets = raw.split(/\r?\n/).map(s => s.trim()).filter(s => s.startsWith('magnet:?'));
    return { files, magnets };
  }

  updateFilesLabel() {
    if (this.stagedFiles.length === 0) this.filesLabel.textContent = '';
    else if (this.stagedFiles.length === 1) this.filesLabel.textContent = this.i18n.tr('file_selected_one', { name: this.stagedFiles[0].name });
    else this.filesLabel.textContent = this.i18n.tr('file_selected_many', { n: this.stagedFiles.length });
  }

  open() { this.modal.classList.add('open'); }
  close() {
    this.modal.classList.remove('open');
    this.stagedFiles = [];
    this.fileInput.value = '';
    this.updateFilesLabel();
  }

  async upload(magnets, files) {
    if (magnets.length === 0 && files.length === 0) return;
    let added = 0;
    const errors = [];
    if (magnets.length > 0) {
      try {
        const data = await this.gateway.addMagnets(magnets);
        added += data.added || 0;
        if (Array.isArray(data.errors)) errors.push(...data.errors);
      } catch (err) {
        errors.push(err.message);
      }
    }
    for (const file of files) {
      try {
        const data = await this.gateway.addTorrentFile(file);
        added += data.added || 1;
      } catch (err) {
        errors.push(`${file.name}: ${err.message}`);
      }
    }
    if (errors.length > 0) {
      this.toast.show(this.i18n.tr('toast_added_err', { n: added, e: errors.length, msg: errors[0] }), true);
    } else if (added > 0) {
      this.toast.show(this.i18n.tr('toast_added', { n: added }));
    }
  }

  async submit() {
    const magnets = this.magnetEl.value.split('\n').map(s => s.trim()).filter(Boolean);
    const files = this.stagedFiles.length > 0 ? this.stagedFiles : Array.from(this.fileInput.files || []);
    await this.upload(magnets, files);
    this.magnetEl.value = '';
    this.close();
  }
}
