# Home, Apps and Kneeboards: app redesign

Mockup: `kneeboards-flow.html` (not in this repo) (69 screens; numbers
in this document refer to `png\`). Where the mockup and this document differ, this document
wins and says so. Decisions marked "owner" were made by the project owner; "my call" marks a
choice made while writing that the owner can overturn in review.

## 1. Intent

Placing kneeboards should be spatial, and deciding what each one shows should be visual.
Today every view shows every tab, positions are typed as numbers three levels deep in
Settings, and an app's options are spread over several Settings pages.

**Success:** a new user gets two kneeboards placed and filled with apps without reading the
docs, and what the layout shows matches what they see in the headset.

## 2. Words

The interface changes its words. Code identifiers, JSON keys, remote-control programs and the
web dashboard API keep theirs.

| In the interface | In code and files |
|---|---|
| App | Tab (`ITab`, `Tabs.json`) |
| Kneeboard | View (`ViewSettings`, `Views.json`) |
| Next app, Previous app | `NEXT_TAB`, `PREVIOUS_TAB` |

## 3. Scope

| Phase | Contents | Detail here |
|---|---|---|
| 1. Desktop | Home, Apps, app pages, Kneeboards, layout, assigning apps, plugin settings, Settings cleanup | Full; the plan covers this phase |
| 2. Place in VR | Hardware tests first, then the placement app | Requirements; own design and plan after the tests |
| 3. Adjust in the sim | Move a kneeboard while flying | Requirements; own design and plan |

Phase 1 ships alone. It has no **Place in VR** or **Adjust in the sim** buttons, and no
"Not connected" states for them, until the phase that makes them work.

**Non-goals**
- Kneeboards on the flat screen. Upstream removed that overlay (939e765a, November 2025), and
  the owner chose VR placement only.
- Renaming code, JSON keys or API names.
- A plugin store or catalog.
- VR controller input inside the running game.

**Constraints**
- WinUI 3 and C++ for the app; Rust for the VR placement app (my call, section 9).
- Existing profiles, `Views.json` and `Tabs.json` load unchanged and behave as they do today.
- `Views.json` keeps its format, so an older OpenKneeboard can still open it and ignores the
  new `KneeboardApps.json`. The exception is a profile with no kneeboards, which older versions
  can't open.

## 4. Data model (phase 1)

### 4.1 Which apps a kneeboard shows

A new per-profile file, `KneeboardApps.json`, has an entry for each kneeboard: whether it cycles
through all apps, and an ordered list of app IDs.

- **Cycle on:** the listed apps first, then every other app (screen 21).
- **Cycle off:** only the listed apps, in that order.
- **No entry:** cycles through all apps. This is today's behavior, so existing files need no
  migration.
- Turning the switch off when the list is empty first fills it with all current apps, so nothing
  disappears.
- Kneeboards added in the new interface start with the switch off and no apps.
- One app can be on several kneeboards. Each keeps its own page, as today.

**Why a separate file:** a profile can have its own apps while using Default's kneeboard
positions. If the lists were saved with the positions, giving a kneeboard its own list in Default
would hide the other profile's apps. So the lists follow the apps: a profile that shares
Default's apps shares its lists, and one with its own apps has its own, or cycles through all
until it does. Positions are shared as they are today.

### 4.2 App IDs

- An ID with no matching app is skipped when showing, but kept in the file.
- **Removing an app asks whether to keep its settings** (owner). This applies to **Remove app**,
  **Uninstall plugin** and **Restore default apps**. Settings are deleted only when the user picks
  the button that says so; **Cancel** is the default.
  - **Keep:** the app's saved entry, with its settings and bookmarks, moves to `RemovedApps` in
    `KneeboardApps.json`. Its ID stays in the kneeboards' lists, so it returns to its places.
  - **Delete:** the entry and its ID in every list are deleted.
  - **Removed apps,** in **Add an app or plugin**, restores a kept app or deletes its settings.
- **Restore default apps** drops IDs that no longer exist and weren't kept. A kneeboard left with nothing turns
  its cycle switch on instead of going blank.

### 4.3 No kneeboards

Zero kneeboards becomes a supported state. Today it isn't: `InitializeViews` computes
`count - 1`, and `SetVRSettings` calls `mViews.at(mGlobalInputViewIndex)` unchecked. Every use
of `mViews.at`, `front` and the active-view functions is checked for the empty case.

- **New installation** (no `Profiles` folder and no legacy `Settings.json`): start with no
  kneeboards and show the first-run screens (48, 49).
- **Existing installation without `Views.json`:** keeps today's default "Kneeboard 1".
  The default value in code therefore stays as it is; only the new-installation path saves an
  empty list.

### 4.4 Behavior that follows

- **Next app / Previous app** move within the active kneeboard's list, and loop as set today.
- **Set-tab requests** by name or ID, for an app not on that kneeboard, do nothing and log why.
  By position, they count within that kneeboard's list.
- **Swap first two kneeboards** swaps what they show, lists included, until the next change to
  either one's apps. Moving or restyling a kneeboard doesn't undo it. As today, a swap isn't
  saved.
- **Plugin back ends** run during a mission when one of the plugin's apps is on at least one
  kneeboard. This is what the Phase 3 spec intended ("for plugins assigned to a kneeboard");
  with one shared list, "in the profile" meant the same thing. The flight log therefore records
  only while it's on a kneeboard. The owner confirmed that unassigned plugins don't run.
- **Plugin status** is shown on the Apps page and the app's page, including for plugins on no
  kneeboard: needs approval, add it to a kneeboard, starts with your next mission, running, or
  stopped and why.
- **Limit:** 16 kneeboards (`MaxViewCount`). **Add kneeboard** is disabled at 16, with the
  reason shown.

### 4.5 The app window has its own view

The main window always uses its own view, with every app in it. Today it does that only in the
"Independent" mode; by default it shares the active in-game view. With apps on separate
kneeboards, the window must be able to show an app that isn't on the active one.

- The **App window view** setting and its dialog are removed. The stored value is ignored and
  left in the file.
- **What users lose,** unless they had chosen "Independent":
  - Clicking an app in the window no longer changes the in-game kneeboard. **Show now** replaces
    this (owner). It's on the app's page and the kneeboard's page, and also sends the page you
    have open in the window (owner).
  - Turning a page or opening a bookmark in the window no longer does it in the game until you
    press **Show now**.
  - The window no longer follows what the headset shows, for example on a second monitor.
- Bindings pressed while the app window is in front act on that window, as they do today in
  "Independent" mode.

## 5. Screens (phase 1)

The side menu is Home, Apps, Kneeboards, Help and Settings, with the profile switcher on top.
The list of tabs leaves the side menu. Back uses the window's own page history, so **Done** on
Assign apps returns to the exact page it was opened from (second review, F5).

### 5.1 Home (01, 48)
Two tiles, **Apps** with its icons and **Kneeboards** with a picture of the layout. The app opens here.

### 5.2 Apps (02, 06, 64)
- One row per app: icon, name, type, the kneeboards it's on, and **Change kneeboards** or
  **Add to a kneeboard**.
- Drag, or Alt+Up and Alt+Down, reorders. The order matters to kneeboards that cycle through
  all apps.
- **Add an app or plugin** has today's add menu plus **Install a plugin…**.
- **More** has **Restore default apps**. Its confirmation says what happens to kneeboards, and
  that in a profile other than Default it brings back Default's apps.
- Problems show in the row, with the button that fixes them: file missing, plugin missing,
  needs approval.
- After installing a plugin, adding its app leads to Assign apps, because it won't run until it's
  on a kneeboard.

### 5.3 App page (07, 08, 09, 65 to 69)
- Preview on the left with page buttons, bookmarks, drawing and full size. This is today's tab
  page.
- Settings on the right: the name, that app type's settings from today's Tabs page, and for
  plugins their own settings (section 6), permissions, version and **Uninstall plugin…**.
- **Text size** appears on apps that draw plain text: files and folders, the mission briefing, and the radio log. It's
  a new optional value per app. When it's missing, the app uses the size saved in `Text.json`,
  so nothing changes for existing users. The global control goes away.
- **Bookmarks:** a list with go to and rename. Today they're only in the side menu.
- **Show now** puts this app, at the page shown, on a kneeboard.
- **Remove app** and **Uninstall plugin** name the kneeboards affected and ask whether to keep the
  settings (4.2). Uninstalling removes that plugin's apps from the active profile. Profiles with
  their own apps keep them, marked as missing.
- **Revoke approval** stops the back end and shows the approval bar.

### 5.4 Kneeboards (11, 17, 18, 26, 49 to 55)
- One card per kneeboard: name, where it sits, a small picture of its position, and its apps.
  Selecting a card opens its page.
- **While flying** lists the shared buttons (Recenter, Next app, Previous app), with a warning
  when one isn't set. It says to recenter first in the sim, that Recenter can share the sim's
  button, and that the others should be buttons the sim doesn't use.
- Kneeboards are described by position ("17 cm left, 62 cm below eye level"), not "On your left
  leg" as in the mockup.

### 5.5 Edit layout (12 to 16, 19)
Two linked drawings: the view from the pilot's seat, and the view from above.

- Both are computed from the real saved positions in meters. The seat drawing is only a guide,
  and the page says that cockpits differ.
- In the seat view, dragging moves a kneeboard around the pilot at the same distance. In the
  view from above, dragging changes distance and the grip turns it.
- Exact fields: left or right, eye level, forward, tilt, turn, maximum width and height.
- Keyboard: arrow keys move the selected kneeboard 1 cm along that drawing's directions, Page Up
  and Page Down change distance, Shift with an arrow key resizes. Focus is always visible.
- Adding, moving, resizing and deleting take effect at once and save automatically. **Undo**
  steps back through the changes made since the page was opened. Delete doesn't ask, so its Undo
  is protected: it survives a change made by a remote-control program, and is still offered on the
  Kneeboards page afterward.
- New kneeboards appear at the default position, shifted so they don't cover another.
- **A mirrored kneeboard** can't be dragged; it follows its source and says so. Deleting the
  source turns the mirror into a normal kneeboard at the position it had.

### 5.6 Kneeboard page (20 to 23, 56)
- **Apps:** the list, reorder, remove, **Show now**, and **Cycle through all apps**.
- **Position:** the exact fields plus roll, and **Recenter now**. Tilt is 0° upright and 90° flat;
  today's page measures it the other way. The fields no longer wait for a recenter; a note says
  when you haven't recentered since the app started.
- **Looks:** show in VR, zoom when you look at it, zoom level, look area, both opacities,
  toolbar and footer, mirror.
- **Opens with:** a chosen app, or **The first app**. The mockup says "The app you used last";
  the app doesn't do that today, so the wording changes, not the behavior.
- **When I recenter in Place in VR** (owner: optional per kneeboard): **Stay where it is**, the
  default, or **Move with me**. It appears in phase 2, when it has an effect. It isn't drawn in
  the mockup.

Every control in today's `VRViewSettingsControl` and `IndependentVRViewSettingsControl` has a
place here. The plan includes a checklist that maps each one.

**Names:** adding a kneeboard asks for its name, with the first free "Kneeboard N" filled in. A
kneeboard can be renamed on its own page and on the layout page, where it can be undone.

### 5.7 Assign apps (03 to 05, 24, 25, 27, 28, 31, 53, 54)
- The list of apps on one side, one column per kneeboard on the other. Drag an app onto a
  column; dropping between two apps sets the order. Dragging from the list adds; dragging
  between columns moves.
- Without a mouse: select an app, then **Add** on a kneeboard. Alt+Up and Alt+Down reorder.
- With more than three kneeboards the columns scroll sideways.
- Every column has the **Cycle through all apps** switch. While it's on, the column shows its
  list, then "and every other app".
- **Clear all** on a column takes every app off that kneeboard. It can be undone, keeps the
  apps and their settings, and doesn't change **Cycle through all apps**.

### 5.8 Settings (10)
Settings holds only what applies to all of OpenKneeboard (owner).

| Today | New place |
|---|---|
| Tabs | Apps, and each app's page |
| Plugins: permissions and approval | The plugin's app page |
| Plugins: **Install a plugin…** | **Add an app or plugin** |
| Plugins page | Removed (owner) |
| Virtual Reality: views | Kneeboards, and each kneeboard's page |
| Virtual Reality: OpenXR, SteamVR | Stays |
| Display: text size | Each app's page |
| Display: tint, brightness, in-game interface | Stays |
| Input, Units | Stays, with the new words |
| Advanced: change the active view by looking | Virtual Reality |
| Advanced: app window view | Removed (4.5) |
| Advanced: everything else | Stays |

**A plugin with no app left** would otherwise be impossible to uninstall. Installed plugins are
listed in **Add an app or plugin**, each with its apps to add and **Uninstall…**. The mockup
doesn't draw this menu.

**Restore defaults** on Virtual Reality resets only what's left on that page, never kneeboards.

### 5.9 All screens
- Light, dark and high-contrast themes, using standard WinUI controls and theme colors. The
  mockup shows dark only.
- Every drag has a keyboard or button equivalent, and every control has a name for screen
  readers.
- Usable in a window 800 by 600: the two-column pages stack into one. The app sets no minimum
  size today, and this doesn't add one.

## 6. Plugin settings (phase 1)

A plugin declares its settings; OpenKneeboard draws the controls, stores the values and gives
them to the plugin's page.

**Manifest.** An entry in `TabTypes` in `v2.json` may have `Settings`:

```ts
"Settings" ?: [{
  "ID": string,              // unique within the tab type
  "Name": string,
  "Description" ?: string,
  "Type": "Text" | "Choice",
  "Default": string,
  "Choices" ?: [{ "Value": string, "Name": string }] // Choice, required there
}]
```

- Only the two types the moving map needs. Numbers and switches can be added when a plugin needs
  them (my call).
- At most 32 settings, and 2,048 characters per text value.
- A manifest with a duplicate ID, an unknown type, or a default that doesn't fit its type is
  refused at install, and the message says which setting is wrong.
- Works with or without a `Component`. Plugins that use it set `OKBMinimumVersion` to
  1.13, which hasn't been released.

**Storage.** Values are saved with the app in `Tabs.json`, so they belong to one app in one
profile, and two apps from the same plugin can differ. Only values that differ from the default
are stored. Unknown or invalid stored values are ignored, and the default is used.

**Page API.** `OpenKneeboard.GetAppSettings()` returns all values, defaults included. An
`appSettingsChanged` event sends them again after a change, so the page updates without
reloading. Pages can't write settings.

**Back ends don't receive settings.** They run only during a mission, and no current plugin
needs it; a page can pass a value on in a message. This leaves the `openkneeboard:plugin@1.0.0`
contract unchanged.

**Moving map.** It declares tile server URL (text), zoom when opened (choice) and grid spacing
(choice). The URL box leaves the map. The zoom buttons stay on the map, larger, and change zoom
for that session only. Its back end no longer stores settings, so `StoragePluginDir` is dropped.
A saved tile URL must be entered again; the sample hasn't been released (my call).

Values are user text shown by the plugin's own page. OpenKneeboard never opens them itself, and
the documentation tells authors to treat them as untrusted.

## 7. Errors (phase 1)

| Case | What the user sees |
|---|---|
| File for an app is missing | Row and page say so, with **Choose another file** (66) |
| Plugin missing | Row says so; its kneeboard places are kept |
| Plugin needs approval | Row and page show **Approve…** (65) |
| Kneeboard with no apps | In the headset: "No apps. Add some in OpenKneeboard." |
| Settings can't be saved | Today's handling, unchanged |

## 8. Testing (phase 1)

**Automated**
- Resolving a kneeboard's apps: cycle all, a list, unknown IDs, an app removed, an empty list,
  and turning the cycle switch off.
- Which profile's lists are used, for profiles with and without their own apps.
- Deleting, adding and placing kneeboards, including mirrors of mirrors and broken mirrors.
- Loading today's `Views.json` gives the same apps as before; new fields survive save and load.
- Which apps count as on a kneeboard, which decides the plugins that run.
- Plugin settings: manifest checks, defaults, bad stored values.
- Layout math: position to drawing and back returns the same position.

**By hand, in the running app**
- A kneeboard with no apps, and no kneeboards at all: every button, pen input and remote-control
  program, VR settings and a profile switch. The app classes can't run in the test program.
- An assignment made on default apps still works after a restart.
- A plugin starts and stops as its app is put on and taken off a kneeboard.
- The first-run path to two kneeboards with apps, by mouse, then by keyboard only.
- The same layout checked in the headset against the drawing.
- An existing user's settings folder opened in the new version.
- Light, dark and high-contrast themes at the smallest window size.

**Docs:** update `docs/features` (multiple views, dual kneeboards, window and profile pages),
`plugins-v2.md`, the changelog, and the screenshots.

## 9. Phase 2: Place in VR (requirements)

**First, tests on the owner's Quest 3 through Virtual Desktop.** Nothing else in this phase
starts before the results are known.

| Test | If it fails |
|---|---|
| Virtual Desktop shows the room through a key color painted by a PC app, with acceptable edges | Ship with the plain drawn seat only |
| Hand tracking reaches a PC app through Virtual Desktop | Controllers, and joystick button plus head |
| The placement app can run while DCS is open | Tell the user to close the sim first |

**The app**
- A separate program started by **Place in VR**, not part of the in-game layer. My call: Rust,
  so it can reuse the plane, pinch, hand and panel code of an existing headset app and this repo's `okb-vr` math.
- It receives the kneeboards from OpenKneeboard and sends each change back. OpenKneeboard
  checks and saves them, so a crash loses nothing that was already placed.
- It uses the same recenter rule as the in-game layer (head position and direction), so a
  kneeboard placed from the same pose lands in the same spot.

**Steps:** show the headset view; optionally show the room; line up; place (33 to 43, 57 to 63).
- Room: starts in the plain seat, paints the key color, asks "Can you see your room?", and
  returns to the plain seat after 15 seconds without an answer. Everything over the room is
  opaque, and kneeboard pixels that match the key color are shifted slightly.
- Line up names the button that recenters in the sim, because kneeboards don't line up there
  until it's pressed.
- Place: move, resize, tilt, draw a new one, delete, undo. **Delete** is never next to
  **Done**. Targets are at least 22 mm, 12 mm apart.
- Recentering while placing follows each kneeboard's own choice (5.6). A mirrored kneeboard
  follows its source.
- Instructions match the input in use: hands, controllers, or joystick button plus head.
- Losing the headset keeps the work and says so on the desktop (45).
- Panels follow the selected kneeboard, so they stay in view when looking down (my call).

## 10. Phase 3: Adjust in the sim (requirements)

- Look at a kneeboard and hold one joystick button. It follows your head: turn to move it, lean
  for distance, tilt your head to tilt it. Letting go saves (44).
- New work: bindings need "held" as well as today's action on release, and the in-game layer
  must report the new position back to the app.
- Zoom when looked at is off while adjusting.
- No VR controller input, because an OpenXR session accepts controller bindings only once and
  the game has already used that.
- The page says that the sim also sees the button.
- A mirrored kneeboard moves its source.
- Any new shared-memory data follows the versioning rules from Phase 2 of the Rust port, and a
  mismatch between app and layer turns this feature off rather than failing.

## 11. Risks

| Risk | Answer |
|---|---|
| Users who changed the in-game tab from the window lose that | **Show now** on the kneeboard page, and a changelog entry |
| The drawing doesn't match a real cockpit | It's labeled as a guide; phase 2 is the accurate way |
| Phase 1 is large | The plan orders it so the app works after each task: data model, kneeboards, assign, apps, plugin settings, then removing the old pages |
| Conflicts with upstream's settings pages | Accepted; the fork has already diverged there |

## 12. Changes after the critique of the built app (2026-12-23, owner approved)

These replace what sections 5.1 to 5.6 say.

- **Home:** until a kneeboard shows an app, a **Start here** card comes first. It has three steps
  (place a kneeboard, add apps, assign them), a button for the next one, and the Quick Start guide.
- **Apps:** has an empty state. The button on each row and on the app's page is
  **Assign to kneeboards**. The DCS apps are named **DCS Aircraft**, **DCS Mission** and
  **DCS Theater**.
- **Kneeboards:** has **Add kneeboard**, and names the kneeboards without apps.
- **Assign apps:** the side menu shrinks to icons while the window is under 1500 wide. Each
  kneeboard has **Rename**. A dot means the user put the app on a kneeboard; cycling doesn't count.
  The menu highlights **Kneeboards**, or **Apps** when it was opened for an app.
- **Kneeboard page:** every change can be undone, as on Assign apps and Edit layout. The app that's
  showing is marked **Showing now**; the app's page says so too. **While flying** is only on the
  Kneeboards page, with a link to it (owner). Clearer labels: **Zoom amount**, **Opacity when looked
  at**, **Toolbar and footer**, **App it starts with**.
- **Edit layout:** is titled that, and has **Rename** in words.
- **Quick Start:** `docs/quick-start.md` replaces the PDF in Help.
