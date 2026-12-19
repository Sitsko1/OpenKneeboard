# Plugin host

Version 2 plugins ship a WebAssembly component (`v2.json` with a `Component`
path and a `Permissions` block). The app validates the component against the
declared permissions with the plugin host (`OpenKneeboard-PluginHost.dll`,
x64 only) before installing, and records the approved permissions in the app
settings (`PluginApprovals`).

## Plugin zip file names

The names inside a plugin zip (`.OpenKneeboardPlugin`) are checked before
anything is installed; the whole zip is refused if any name breaks the rules.
`\` is treated as `/`; a trailing `/` marks a directory. Which rules apply
depends on the plugin:

* Plugins without a component (`v1.json`, or `v2.json` with no `Component`)
  keep their existing freedom with names. Only these are refused: empty names,
  NUL, a `:` anywhere, absolute paths, drive letters, and `..` segments.
  `__MACOSX/` and `.DS_Store` entries install as before.
* Plugins with a component (they run code) must use strict names:
  * Each path segment starts with a letter, digit, `_` or `-`, and then
    contains only letters, digits, `_`, `-`, `.` and spaces (ASCII only: no `~`,
    `:`, `$`, or non-ASCII characters; no leading dots).
  * A segment does not end in a dot or space, and its name before the first `.`
    is not a Windows device name (`CON`, `PRN`, `AUX`, `NUL`, `COM0`-`COM9`,
    `LPT0`-`LPT9`).
  * No empty, `.` or `..` segments.
  * No two entries may differ only by case, and no name may be both a file and
    a directory.

Which kind of plugin a zip is comes from the manifest: an entry that Windows
would resolve to `v2.json` (ignoring case, `.` segments, and trailing dots and
spaces) is the manifest, and two such entries are refused. All files are
extracted create-new only into a fresh directory, and a zip whose extraction
leaves a `v2.json` that was not the chosen manifest is refused.

## Phase 3a manual checks

The install and update dialogs have no automated UI test; check them by hand.

### Building a test plugin by hand

1. Build the `full` guest, using the same command as
   `rust/crates/okb-plugin-host/tests/common/mod.rs`:

   ```
   cargo build --release --target wasm32-wasip2 --manifest-path rust/test-guests/Cargo.toml --target-dir <some dir>
   ```

   (`rustup target add wasm32-wasip2` first if needed.) The component is
   `<some dir>/wasm32-wasip2/release/full.wasm`.
2. Write `v2.json`. The install code still requires a non-empty `Metadata`
   (name, readable version, semantic version, minimum version) and at least one
   tab type whose ID starts with `<ID>;`:

   ```json
   {
     "ID": "full.manual-check.invalid",
     "Metadata": {
       "PluginName": "Full Test Plugin",
       "PluginReadableVersion": "1",
       "PluginSemanticVersion": "1.0.0",
       "OKBMinimumVersion": "1.10",
       "Author": "Manual check"
     },
     "Component": { "Path": "plugin.wasm" },
     "Permissions": {
       "UITab": true,
       "StoragePluginDir": true,
       "NetHttp": { "Hosts": ["api.example.invalid", "localhost"] },
       "SimDcsRead": true
     },
     "TabTypes": [
       {
         "ID": "full.manual-check.invalid;tab",
         "Name": "Full Test Tab",
         "Glyph": "\uE80F",
         "Implementation": "WebBrowser",
         "ImplementationArgs": {
           "URI": "plugin://index.html",
           "InitialSize": { "Width": 800, "Height": 1200 }
         }
       }
     ]
   }
   ```

   Add an `index.html` too if you want the tab to show something.
3. Zip `v2.json`, `plugin.wasm` (the copied `full.wasm`) and `index.html`, with
   the files at the root of the zip, and give the zip the extension
   `.OpenKneeboardPlugin`. Open it with OpenKneeboard.

### Checks

* Installing the zip above shows "Install Plugin?" with the plugin name and
  author, "This plugin will be able to:", and all four lines: "Exchange
  messages with its own kneeboard pages", "Store its own files on this
  computer", "Connect to: api.example.invalid, localhost", "Read your aircraft,
  position, fuel, route and messages from DCS".
* Cancel: nothing is installed (no folder in the plugins directory) and
  `PluginApprovals` in the settings has no entry for the plugin.
* Install: the plugin installs and `PluginApprovals` has an entry with exactly
  the declared permissions.
* Update: raise `PluginSemanticVersion` and remove `SimDcsRead` from the
  permissions; the update dialog shows the old text with no extra section, and
  after updating, the approval no longer has `SimDcsRead` (updates narrow the
  approval). Raise the version again and add `SimDcsRead` back: the dialog adds
  "This update also asks to:" with only the DCS line.
* A component plugin that declares no permissions shows "This plugin doesn't ask
  for any permissions." and still stores an approval with everything off.
* A zip whose component imports something it did not declare (for example,
  build the `full` guest but remove `NetHttp` from `Permissions`) shows the
  install error with the host's message and installs nothing.
* A `NetHttp` host that is not a plain host name (`https://x.com`, `x.com:443`,
  `*.x.com`, `""`), a duplicate host, or more than 32 hosts is refused with
  the host's message and installs nothing.
* A plugin name or author with a newline or bidi control (U+202E) shows
  U+FFFD in its place; a name over 100 characters is cut with an ellipsis.
* A `Component` path of `../x.wasm`, `/x.wasm`, `C:/x.wasm` or an empty path is
  refused with an error.
* A zip with entry names that collide on Windows (for example `plugin.wasm` and
  `Plugin.wasm`, or two `v2.json` entries), or with a `..` or absolute entry
  name, is refused with an error and installs nothing.
* A zip for a plugin with a component containing a file whose name has a
  `~`, a non-ASCII character, a leading dot, or a `:` (for example
  `PLUGIN~1.WAS`, `é.wasm`, `a:b`) is refused with an error and installs
  nothing.
* A `v1.json` zip made on a Mac (with `__MACOSX/` and `.DS_Store` entries)
  installs.
* A `v1.json` zip that also contains `v2.json::$DATA` (or any other alias that
  makes a `v2.json`) is refused and installs nothing.
* A `v1.json`-only plugin (and a `v2.json` without a `Component`) installs with
  the old dialog ("Do you want to install the plugin '...'?") and stores no
  approval.
* A v2 plugin that is already in the plugins folder loads at startup (this
  covers `PluginStore` preferring `v2.json` over `v1.json`, which has no
  automated test): restart OpenKneeboard after installing, and check the
  plugin is still listed and its tab opens. A folder holding both files uses
  `v2.json`.
