// Run with `node plugins/moving-map/tests/tile-url.mjs`.
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";

// Older versions of Node take a .js file for CommonJS
const source = readFileSync(new URL("../web/tile-url.js", import.meta.url), "utf8");
const { TileLoading, isLocal, tileUrl } = await import(
  `data:text/javascript,${encodeURIComponent(source)}`
);

const used = {
  "https://tiles.example.com/{z}/{x}/{y}.png": "https://tiles.example.com/10/5/7.png",
  "https://example.com/?a={x}&b={x}&c={y}": "https://example.com/?a=5&b=5&c=7",
  "  HTTPS://example.com/{z}  ": "https://example.com/10",
  "https://{x}.example.com/{y}": "https://5.example.com/7",
  "https://8.8.8.8/": "https://8.8.8.8/",
  // Next to a private range, or names that only look local
  "https://172.15.0.1/": "https://172.15.0.1/",
  "https://172.32.0.1/": "https://172.32.0.1/",
  "https://192.169.0.1/": "https://192.169.0.1/",
  "https://[2001:db8::fd12]/": "https://[2001:db8::fd12]/",
  "https://localhost.example.com/": "https://localhost.example.com/",
  "https://notlocalhost/": "https://notlocalhost/",
  "https://127.0.0.1.example.com/": "https://127.0.0.1.example.com/",
  "https://fd12.example.com/": "https://fd12.example.com/",
};
for (const [template, url] of Object.entries(used)) {
  assert.equal(tileUrl(template, 10, 5, 7), url, template);
  assert.equal(isLocal(template), false, template);
}

const refused = [
  "",
  "   ",
  "nonsense",
  "/tiles/{x}.png",
  "//example.com/{x}.png",
  "javascript:alert(1)",
  "data:image/png;base64,AAAA",
  "file:///C:/tiles/{x}.png",
  "ftp://localhost/{x}",
  "blob:https://example.com/1",
  "http://example.com/{z}/{x}/{y}.png",
  "http:example.com/",
  // Public addresses, also next to a private range or in another notation
  "http://8.8.8.8/",
  "http://134744072/",
  "http://172.15.0.1/",
  "http://172.32.0.1/",
  "http://192.169.0.1/",
  "http://11.0.0.1/",
  "http://{x}.8.8.8/",
  // Names that only look local
  "http://localhost.example.com/",
  "http://notlocalhost/",
  "http://127.0.0.1.example.com/",
  "http://10.example.com/",
  "http://192.168.1.1.example.com./",
  "http://fd12.example.com/",
  // Who it's sent to is after the @
  "http://localhost@example.com/",
  "http://localhost:80@example.com/",
  "http://127.0.0.1%2F@example.com/",
  "http://example.com\\@localhost/",
  "http://user@localhost/",
  "https://user:password@example.com/",
  "http://[2001:db8::1]/",
  "http://[fd::1]/",
  "http://[fc:1::1]/",
  "http://[::ffff:8.8.8.8]/",
  "http://[2001:db8::fd12]/",
  "http://localhost:99999/",
];
for (const template of refused) {
  assert.equal(tileUrl(template, 10, 5, 7), null, template);
}

// Refused as well, with a message of their own
const local = [
  "localhost/{x}",
  "LOCALHOST:8080/{x}",
  "localhost./",
  "tiles.localhost/",
  "nas.local/{z}/{x}/{y}.png",
  "127.0.0.1:8080/{x}",
  "10.1.2.3/",
  "172.16.0.1/",
  "172.31.255.255/",
  "192.168.1.20/",
  "169.254.169.254/",
  "0.0.0.0/",
  "[::]/",
  "[::1]:8080/",
  "[fd12:3456::1]/",
  "[fc00::1]/",
  "[fe80::1]/",
  "192.168.1.{x}/",
  // Other notations
  "192.168.1.20./",
  "2130706433/",
  "0x7f.1/",
  "0300.0250.0.1/",
  // Where it's sent to is after the @
  "example.com@localhost/",
];
for (const address of local) {
  for (const template of [`http://${address}`, `https://${address}`]) {
    assert.equal(tileUrl(template, 10, 5, 7), null, template);
    assert.equal(isLocal(template), true, template);
  }
}
for (const template of ["", "nonsense", "http://example.com/", "http://localhost@example.com/"]) {
  assert.equal(isLocal(template), false, template);
}

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
{
  let changes = 0;
  const loading = new TileLoading(() => changes++, 20);
  let tile = loading.start(2);
  tile.onload();
  tile.onerror(); // such as one outside the area that the server has
  await sleep(40);
  assert.equal(loading.failed, false, "one of them loaded");
  assert.equal(changes, 0);

  const old = tile;
  tile = loading.start(2);
  old.onerror();
  assert.equal(loading.failed, false, "not one of the current tiles");
  tile.onerror();
  assert.equal(loading.failed, false, "the other one can still load");
  assert.equal(changes, 0);
  tile.onerror();
  assert.equal(loading.failed, true, "none loaded");
  assert.equal(changes, 1);
  tile = loading.start(2);
  assert.equal(loading.failed, true, "no news about the new tiles yet");
  tile.onload();
  assert.equal(loading.failed, false, "a tile loaded");
  assert.equal(changes, 2);

  loading.start(2);
  await sleep(40);
  assert.equal(loading.failed, true, "nothing came");
  loading.start(2).onload();
  loading.start(2).onerror();
  assert.equal(loading.failed, false, "the other one can still load");
  await sleep(40);
  assert.equal(loading.failed, true, "it never came");
  loading.stop();
  assert.equal(loading.failed, false, "another server");
  tile = loading.start(2);
  loading.stop();
  tile.onerror();
  await sleep(40);
  assert.equal(loading.failed, false, "stopped");
}

const count = Object.keys(used).length + refused.length + 2 * local.length;
console.log(`tile-url: ${count} addresses checked`);
