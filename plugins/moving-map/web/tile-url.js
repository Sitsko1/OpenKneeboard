// Loopback, RFC 1918, link-local and, for IPv6, unique local addresses, and
// names that are only for these. `URL` has already turned every other notation
// of an IPv4 address, such as 0x7f.1, into this one.
const LOCAL =
  /^((.+\.)?localhost\.?|.+\.local\.?|(0|10|127)\.\d+\.\d+\.\d+|169\.254\.\d+\.\d+|172\.(1[6-9]|2\d|3[01])\.\d+\.\d+|192\.168\.\d+\.\d+|\[::1?\]|\[(f[cd][0-9a-f]|fe[89ab])[0-9a-f]:.*\])$/;

// With the numbers filled in, as they can be anywhere in it
function parse(template, z, x, y) {
  try {
    return new URL(template.replaceAll("{z}", z).replaceAll("{x}", x).replaceAll("{y}", y));
  } catch {
    return null;
  }
}

/// Whether it's a server on this computer or the home network. OpenKneeboard's
/// browser doesn't let plugins reach these: a request would wait forever.
export function isLocal(template) {
  const url = parse(template, 0, 0, 0);
  return !!url && LOCAL.test(url.hostname);
}

/// The address of one tile, or null if it mustn't be used: the template is
/// whatever the user typed. Returned as parsed, so that what was checked is
/// what gets loaded.
export function tileUrl(template, z, x, y) {
  const url = parse(template, z, x, y);
  if (!url || url.username || url.password) return null;
  return url.protocol === "https:" && !LOCAL.test(url.hostname) ? url.href : null;
}

/// Whether tiles fail to load; `onChange` is called when `failed` changes.
export class TileLoading {
  failed = false;
  #current = null;
  #timer;
  #onChange;
  #patience;

  constructor(onChange, patience = 5000) {
    this.#onChange = onChange;
    this.#patience = patience;
  }

  /// For a new set of `count` tiles. Returns the event handlers for each of
  /// them.
  start(count) {
    clearTimeout(this.#timer);
    const current = (this.#current = { loaded: false });
    let errors = 0;
    const set = (failed) => {
      // One that loads is enough: a server may not have every tile
      if (current !== this.#current || (failed && current.loaded)) return;
      if (!failed) {
        current.loaded = true;
        clearTimeout(this.#timer);
      }
      if (this.failed === failed) return;
      this.failed = failed;
      this.#onChange();
    };
    // Some servers never answer, or only for some tiles
    this.#timer = setTimeout(() => set(true), this.#patience);
    return {
      onload: () => set(false),
      onerror: () => {
        if (++errors === count) set(true);
      },
    };
  }

  stop() {
    clearTimeout(this.#timer);
    this.#current = null;
    this.failed = false;
  }
}
