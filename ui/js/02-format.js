// ============================================================================
// 02-format.js — Pure Formatting & Media Classification Utilities
// ============================================================================
const Fmt = {
  escapeHtml(s) {
    return String(s)
      .replace(/&/g, '&amp;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;');
  },
  bytes(b) {
    if (!b || b <= 0) return '0 B';
    const k = 1024;
    const units = ['B', 'KB', 'MB', 'GB', 'TB', 'PB'];
    const i = Math.min(units.length - 1, Math.floor(Math.log(b) / Math.log(k)));
    return (b / Math.pow(k, i)).toFixed(i > 1 ? 2 : 0) + ' ' + units[i];
  },
  rate(b) {
    return (!b || b <= 0) ? '—' : Fmt.bytes(b) + '/s';
  },
  bitsRate(bytesPerSec) {
    const bits = (bytesPerSec || 0) * 8;
    if (bits >= 1e9) return (bits / 1e9).toFixed(2) + ' Gbps';
    if (bits >= 1e6) return (bits / 1e6).toFixed(1) + ' Mbps';
    if (bits >= 1e3) return (bits / 1e3).toFixed(0) + ' Kbps';
    return '0.0 Mbps';
  },
  pad2(n) {
    return n < 10 ? '0' + n : String(n);
  },
  addedDate(sec) {
    if (!sec || sec <= 0) return '—';
    const d = new Date(sec * 1000);
    return `${Fmt.pad2(d.getDate())}.${Fmt.pad2(d.getMonth() + 1)} ${Fmt.pad2(d.getHours())}:${Fmt.pad2(d.getMinutes())}`;
  },
  addedTitle(sec, i18n) {
    if (!sec || sec <= 0) return i18n.tr('added_unknown');
    return new Date(sec * 1000).toLocaleString(i18n.localeTag());
  },
  mediaKindForPath(path) {
    if (!path) return null;
    const m = /\.([a-z0-9]+)$/i.exec(path);
    if (!m) return null;
    const ext = m[1].toLowerCase();
    if (['mp4', 'm4v', 'webm', 'mov', 'mkv', 'ogv'].includes(ext)) return 'video';
    if (['jpg', 'jpeg', 'png', 'webp', 'gif', 'avif'].includes(ext)) return 'image';
    if (['mp3', 'm4a', 'ogg', 'flac', 'wav'].includes(ext)) return 'audio';
    return null;
  },
  debounce(fn, waitMs) {
    let timer = null;
    return (...args) => {
      if (timer) clearTimeout(timer);
      timer = setTimeout(() => { timer = null; fn(...args); }, waitMs);
    };
  }
};
