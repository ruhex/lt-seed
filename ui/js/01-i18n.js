// ============================================================================
// 01-i18n.js — Open/Closed I18n Service (auto-discovers all bundled LOCALES)
// ============================================================================
class I18nService {
  constructor(locales) {
    this.locales = locales;
    this.codes = Object.keys(locales);
    this.listeners = new Set();
    this.lang = this._detectInitial();
  }

  _detectInitial() {
    try {
      const saved = localStorage.getItem('ltseed_lang');
      if (saved && this.locales[saved]) return saved;
    } catch (_) {}
    const nav = (navigator.language || '').slice(0, 2).toLowerCase();
    if (this.locales[nav]) return nav;
    return this.locales.ru ? 'ru' : (this.codes[0] || 'en');
  }

  tr(key, vars) {
    const dict = this.locales[this.lang] || this.locales.ru || {};
    const fallback = this.locales.en || this.locales.ru || {};
    let str = dict[key] !== undefined ? dict[key] : (fallback[key] !== undefined ? fallback[key] : key);
    if (vars) {
      for (const [k, v] of Object.entries(vars)) {
        str = str.replaceAll('{' + k + '}', String(v));
      }
    }
    return str;
  }

  localeTag() {
    return this.lang === 'en' ? 'en-US' : (this.lang === 'ru' ? 'ru-RU' : this.lang);
  }

  setLang(code) {
    if (!this.locales[code]) return;
    this.lang = code;
    document.documentElement.lang = code;
    try { localStorage.setItem('ltseed_lang', code); } catch (_) {}
    this.applyDom(document);
    for (const fn of this.listeners) fn(code);
  }

  toggle() {
    const idx = this.codes.indexOf(this.lang);
    const next = this.codes[(idx + 1) % this.codes.length] || 'ru';
    this.setLang(next);
  }

  onChange(fn) {
    this.listeners.add(fn);
    return () => this.listeners.delete(fn);
  }

  applyDom(root) {
    const langBtn = root.getElementById ? root.getElementById('lang-btn') : null;
    if (langBtn) langBtn.textContent = this.lang.toUpperCase();
    root.querySelectorAll('[data-i18n]').forEach(el => {
      el.textContent = this.tr(el.dataset.i18n);
    });
    root.querySelectorAll('[data-i18n-html]').forEach(el => {
      el.innerHTML = this.tr(el.dataset.i18nHtml);
    });
    root.querySelectorAll('[data-i18n-placeholder]').forEach(el => {
      el.placeholder = this.tr(el.dataset.i18nPlaceholder);
    });
    root.querySelectorAll('[data-i18n-title]').forEach(el => {
      const txt = this.tr(el.dataset.i18nTitle);
      el.title = txt;
      el.setAttribute('aria-label', txt);
    });
  }
}
