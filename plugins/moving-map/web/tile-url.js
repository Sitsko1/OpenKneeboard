// Networks that are never on the internet: loopback, RFC 1918 and, for IPv6,
// unique local addresses. `URL` has already turned every other notation of an
// IPv4 address, such as 0x7f.1, into this one.
const PRIVATE =
  /^(localhost|127\.\d+\.\d+\.\d+|10\.\d+\.\d+\.\d+|172\.(1[6-9]|2\d|3[01])\.\d+\.\d+|192\.168\.\d+\.\d+|\[::1\]|\[f[cd][0-9a-f]{2}:.*\])$/;

/// The address of one tile, or null if it mustn't be used: the template is
/// whatever the user typed. Checked with the numbers filled in, as they can be
/// anywhere in it, and returned as parsed, so that it's what gets loaded.
export function tileUrl(template, z, x, y) {
  let url;
  try {
    url = new URL(template.replaceAll("{z}", z).replaceAll("{x}", x).replaceAll("{y}", y));
  } catch {
    return null;
  }
  if (url.username || url.password) return null;
  const allowed =
    url.protocol === "https:" || (url.protocol === "http:" && PRIVATE.test(url.hostname));
  return allowed ? url.href : null;
}
