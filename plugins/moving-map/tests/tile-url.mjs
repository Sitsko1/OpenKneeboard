// Run with `node plugins/moving-map/tests/tile-url.mjs`; needs Node 22.7 or later.
import assert from "node:assert/strict";
import { tileUrl } from "../web/tile-url.js";

const used = {
  "https://tiles.example.com/{z}/{x}/{y}.png": "https://tiles.example.com/10/5/7.png",
  "https://example.com/?a={x}&b={x}&c={y}": "https://example.com/?a=5&b=5&c=7",
  "  HTTPS://example.com/{z}  ": "https://example.com/10",
  "https://{x}.example.com/{y}": "https://5.example.com/7",
  "http://localhost/{x}": "http://localhost/5",
  "http://LOCALHOST:8080/{x}": "http://localhost:8080/5",
  "http://127.0.0.1:8080/{x}": "http://127.0.0.1:8080/5",
  "http://10.1.2.3/": "http://10.1.2.3/",
  "http://172.16.0.1/": "http://172.16.0.1/",
  "http://172.31.255.255/": "http://172.31.255.255/",
  "http://192.168.1.20/": "http://192.168.1.20/",
  "http://[::1]:8080/": "http://[::1]:8080/",
  "http://[fd12:3456::1]/": "http://[fd12:3456::1]/",
  "http://[fc00::1]/": "http://[fc00::1]/",
  // Other notations of private addresses
  "http://192.168.1.20./": "http://192.168.1.20/",
  "http://2130706433/": "http://127.0.0.1/",
  "http://0x7f.1/": "http://127.0.0.1/",
  "http://0300.0250.0.1/": "http://192.168.0.1/",
  "http:\\\\localhost\\{x}": "http://localhost/5",
};
for (const [template, url] of Object.entries(used)) {
  assert.equal(tileUrl(template, 10, 5, 7), url, template);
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
  "http://0.0.0.0/",
  "http://169.254.169.254/",
  "http://{x}.8.8.8/",
  // Names that only look local
  "http://localhost.example.com/",
  "http://localhost./",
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
  "http://[fe80::1]/",
  "http://[::]/",
  "http://[fd::1]/",
  "http://[fc:1::1]/",
  "http://[::ffff:8.8.8.8]/",
  "http://[2001:db8::fd12]/",
  "http://localhost:99999/",
];
for (const template of refused) {
  assert.equal(tileUrl(template, 10, 5, 7), null, template);
}
console.log(`tile-url: ${Object.keys(used).length + refused.length} addresses checked`);
