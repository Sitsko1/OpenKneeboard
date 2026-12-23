# Kneeboards Redesign, Phase 1 (Desktop) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace tab-first navigation with Home, Apps and Kneeboards, where each kneeboard has its own apps and its position is edited in a drawing.

**Architecture:** A new per-profile settings section holds each kneeboard's app list and cycle switch. It's saved with the profile's apps, not with kneeboard positions, so lists and apps never come from different profiles. The rules about them, and the layout math, live in small files without UI or DirectX device dependencies, so they are unit tested. New WinUI pages are added next to the old ones and reached from the side menu; the old Tabs, Plugins and per-view pages are deleted only in Task 13, when everything they do has a new home. Plugin settings are declared in the manifest, stored with the app, and handed to its page by the app, so back ends and the WIT contract don't change.

**Tech Stack:** C++23, C++/WinRT, WinUI 3, DirectXTK SimpleMath, nlohmann::json, CEF process messages, GoogleTest. Rust (wasm32-wasip2) and plain JS for the moving map.

**Spec:** `docs/superpowers/specs/2026-12-21-kneeboards-redesign-design.md`. Mockup: `kneeboards-flow.html` (not in this repo), screens in `png\`. Screen numbers below refer to it.

## Global Constraints

- Work on branch `Rustify-16`, in a new worktree. Start from `master` after PR #18 merges; if it hasn't merged, start from `Rustify-15`.
- US English everywhere. UI text goes through `_()`. The interface says app and kneeboard; code identifiers, JSON keys, remote-control programs and the web API keep tab and view.
- Existing `Views.json`, `Tabs.json` and profiles load unchanged and behave as today. `Views.json` doesn't change format. The new `KneeboardApps.json` is optional.
- No **Place in VR**, **Adjust in the sim** or **When I recenter in Place in VR** controls. They come with phases 2 and 3.
- Kneeboards: 0 to 16 (`MaxViewCount`).
- Plugin settings: at most 32 per tab type; text values at most 2,048 characters.
- `openkneeboard:plugin@1.0.0` doesn't change. `OKBMinimumVersion` in the samples stays `"1.13"`, which hasn't been released.
- Standard WinUI controls and theme resources only; no fixed colors outside the layout drawing.
- Every drag has a keyboard or button equivalent, and every control has an accessible name.
- Destructive dialogs have **Cancel** as the default button.
- Removing an app, by any route, never deletes its settings unless the user picks the button that says so.
- Follow the existing page pattern: `.idl`, `.xaml`, `.xaml.h`, `.xaml.cpp`, registered in `src/app/app-winui3/CMakeLists.txt` like `UnitsSettingsPage`. Event listeners use `get_weak()` and are removed in the destructor.
- Stage files by explicit path. Never commit `build-tests/`, `.superpowers/` or `target/`.
- Commit messages end with the attribution lines the session gives.
- **C++ gate:** `cmake --build build-tests --config Debug --target OpenKneeboard-App-WinUI3 OpenKneeboard-Tests`, then `ctest --test-dir build-tests -C Debug`. Don't run it while the app is running.
- **Manual checks** use a copy of the settings folder (`%LocalAppData%\OpenKneeboard\Settings`), restored afterward. Never test against the user's only copy. Record results in the task report.

## Review Focus

1. **A kneeboard with no apps, and every button:** new kneeboards start empty, and today next page, previous page and the bookmark buttons dereference the missing app and crash. Task 3.
2. **Editing kneeboards in Default when another profile has its own apps:** the other profile must keep showing its apps. Tasks 1 and 3.
3. **Changing a position, opacity or visibility while flying:** each save runs `InitializeViews`, which today returns to the default app, undoes a swap and adds another repaint listener. Task 3.
4. **Zero kneeboards, then a joystick press, pen input or API event.** Task 3.
5. **Kneeboards behind the pilot, far away, or mirroring a mirror** (all possible in today's files): they load, stay reachable in the layout and can be deleted. Tasks 1, 8 and 9.

---

## File Structure

New, without UI (`src/app/app-common/`, headers in `include/OpenKneeboard/`):
- `KneeboardApps.{hpp,cpp}`: which apps a kneeboard shows; the saved lists; add, remove, delete and mirror rules.
- `KneeboardText.{hpp,cpp}`: "On Main and Notes", "17 cm left", and reading typed positions back.
- `NewInstallation.{hpp,cpp}`: `IsNewInstallation`.
- `KneeboardLayout.{hpp,cpp}`: positions to drawing and back.
- `PluginSettings.{hpp,cpp}`: checking declared settings, merging stored values with defaults.
- `IHasTextSize.hpp`: interface for apps that draw plain text.

New pages (`src/app/app-winui3/`): `HomePage`, `AppsPage`, `AppPage`, `KneeboardsPage`, `KneeboardPage`, `KneeboardLayoutPage`, `AssignAppsPage`, each with the four files.
New shared UI: `TabUIData.{idl,h,cpp}` (moved out of `TabsSettingsPage`), `AddAppMenu.{h,cpp}`, `PluginActions.{h,cpp}`, `KneeboardThumbnail.{h,cpp}`.

New tests (`src/tests/`): `KneeboardApps_test.cpp`, `KneeboardText_test.cpp`, `ViewsSettings_test.cpp`, `KneeboardLayout_test.cpp`, `PluginSettings_test.cpp`.

Deleted in Task 13: `TabsSettingsPage.*`, `PluginsSettingsPage.*`, `VRViewSettingsControl.*`, `IndependentVRViewSettingsControl.*`, `VRViewUIKinds.idl`, `IndependentVRViewUIKind.*`, `HorizontalMirrorVRViewUIKind.*`. Deleted in Task 2: `AppWindowViewModeDialog.*`.

---

### Task 1: App lists and kneeboard rules

**Files:**
- Create: `KneeboardApps.{hpp,cpp}`, `src/tests/KneeboardApps_test.cpp`, `src/tests/ViewsSettings_test.cpp`
- Modify: `src/app/app-common/CMakeLists.txt`, `src/tests/CMakeLists.txt` (compile `ViewsSettings.cpp` and `KneeboardApps.cpp` directly, as the file does for others)

**Interfaces:**
- Produces:

```cpp
struct KneeboardAppList {
  winrt::guid mID;            // the kneeboard: ViewSettings::mGuid
  bool mCycleAllApps {true};
  std::vector<winrt::guid> mApps;
};
/// KneeboardApps.json: {"Kneeboards": [{"ID", "CycleAllApps", "Apps"}], "RemovedApps": [...]}
struct KneeboardAppsSettings {
  std::vector<KneeboardAppList> mKneeboards;
  /// Removed with settings kept. Same shape as an entry in Tabs.json, bookmarks included.
  std::vector<nlohmann::json> mRemovedApps;
};
/// What the pages edit and Undo restores.
struct Kneeboards { ViewsSettings mViews; KneeboardAppsSettings mApps; };

using Guids = std::vector<winrt::guid>;
/// The kneeboard's entry; a kneeboard without one cycles through all apps.
KneeboardAppList GetAppList(const KneeboardAppsSettings&, const winrt::guid& kneeboard);
/// `available` is every app in the profile, in Apps order.
/// Cycle on: the list first, then every other app. Off: only the list. Unknown IDs are skipped.
Guids ResolveKneeboardApps(const KneeboardAppList&, const Guids& available);
/// Apps on at least one kneeboard. Decides which plugins run.
std::set<winrt::guid> GetAppsOnKneeboards(const Kneeboards&, const Guids& available);
/// Turning it off with an empty list first fills the list with every available app.
void SetCycleAllApps(Kneeboards&, const winrt::guid& kneeboard, bool, const Guids& available);
/// Moves or inserts; never duplicates. `index` counts after the app is taken out of `to`.
void PlaceApp(Kneeboards&, const winrt::guid& app,
  std::optional<winrt::guid> from, const winrt::guid& to, std::size_t index);
/// Settings deleted: drops the app from every list, as a default app, and from mRemovedApps.
void RemoveAppFromKneeboards(Kneeboards&, const winrt::guid& app);
/// Settings kept: stores the entry, replacing one with the same ID. Its places in lists stay,
/// and are skipped until it's restored.
void KeepRemovedApp(Kneeboards&, nlohmann::json tab);
/// Takes the entry out of mRemovedApps. nullopt if it isn't there.
std::optional<nlohmann::json> TakeRemovedApp(Kneeboards&, const winrt::guid& app);
/// After the app list was replaced: drops IDs that are neither available nor in mRemovedApps.
/// A list that had apps and now shows none turns cycle on, so the kneeboard isn't blank.
void DropMissingApps(Kneeboards&, const Guids& available);

std::optional<uint8_t> ClampActiveKneeboard(uint8_t current, std::size_t count);
/// Position with mirrors followed. nullopt for a missing source or a cycle.
std::optional<VRPose> ResolvePose(const ViewSettings&, const std::vector<ViewSettings>&);
/// Cycle off, no apps, first free "Kneeboard N". nullopt at MaxViewCount.
std::optional<winrt::guid> AddKneeboard(Kneeboards&);
/// Kneeboards mirroring it, directly or through another, keep the position they had.
void DeleteKneeboard(Kneeboards&, const winrt::guid&);

/// A profile with its own apps but no saved lists must not use its parent's lists.
bool ShouldInheritKneeboardApps(
  bool hasOwnFile, const nlohmann::json& tabs, const nlohmann::json& parentTabs);
```

`AddKneeboard` slots, tried in order; take the first at least 0.10 m from the resolved position of every kneeboard, mirrors and hidden ones included: for `mEyeY` in −0.7, −0.4, −0.1, 0.2 (row r = 0 to 3), for x in 0.15, −0.15, 0.50, −0.50, `mZ` = −0.4 − 0.1r. The first slot is exactly the default `VRPose`, and the second is its mirror. The others face the eyes: `mRX` = atan2(y, hypot(x, z)), `mRY` = −atan2(x, −z), `mRZ` = 0. Slots are 0.3 m apart, so 15 kneeboards can't block all 16.

- [ ] **Step 1: Write the failing tests.** `A`, `B`, `C`, `X` are fixed app GUIDs; `K1`, `K2` are kneeboards.

```cpp
TEST(KneeboardApps, NoEntryShowsEverythingInAppsOrder) {
  EXPECT_EQ(ResolveKneeboardApps(GetAppList({}, K1), {A, B, C}), (Guids {A, B, C}));
}
TEST(KneeboardApps, CycleShowsListFirst) {
  EXPECT_EQ(ResolveKneeboardApps({K1, true, {C}}, {A, B, C}), (Guids {C, A, B}));
}
TEST(KneeboardApps, ListKeepsItsOrderAndSkipsUnknown) {
  EXPECT_EQ(ResolveKneeboardApps({K1, false, {C, X, A}}, {A, B, C}), (Guids {C, A}));
}
TEST(KneeboardApps, TurningCycleOffKeepsWhatWasShown) {
  // K1 without an entry, available {A, B, C}: off gives the list {A, B, C}.
  // K1 with {true, {C}}: off gives {C}. On again keeps {C}.
}
TEST(KneeboardApps, AppsOnKneeboards) {
  // No kneeboards: empty. One with {false, {A, X}}: {A}. Plus one that cycles: {A, B, C}.
  // A list entry whose kneeboard no longer exists doesn't count.
}
TEST(KneeboardApps, DropMissingApps) {
  // Lists {A, X} and {X}: {A} still off; {} turned on. A default app X becomes null.
  // A list that was already empty stays off.
}
TEST(KneeboardApps, PlaceApp) {
  // Insert; move from K1 to K2 (gone from K1); {A, B, C} with C to 0 gives {C, A, B};
  // `from` null and already there: moved, not duplicated; index past the end appends.
}
TEST(KneeboardApps, RemoveApp) {
  // Lists {A, B} and {B}, default B: {A}, {} still off, default null.
}
TEST(KneeboardApps, KeptAppGoesBackToItsPlaces) {
  // Lists {A, B} and {B}, default B. KeepRemovedApp(B), available {A}: shows {A} and {}.
  // TakeRemovedApp(B) returns the same JSON, then available {A, B}: shows {A, B} and {B},
  // default still B. Taking it twice gives nullopt. Keeping it twice stores it once.
}
TEST(KneeboardApps, DropMissingKeepsPlacesOfKeptApps) {
  // List {B}, B kept, available {C}: list still {B}, and cycle is on.
}
TEST(KneeboardApps, ActiveIndex) {
  EXPECT_EQ(ClampActiveKneeboard(0, 0), std::nullopt);
  EXPECT_EQ(ClampActiveKneeboard(3, 2), 1);
  EXPECT_EQ(ClampActiveKneeboard(1, 2), 1);
}
TEST(KneeboardApps, AddSixteen) {
  // From none: 16 succeed, the 17th gives nullopt. First is VRPose {}; names 1 to 16.
  // Every pair is at least 0.10 m apart. Each one faces the eyes: dot(normal, -center) > 0.3
  // of the distance.
}
TEST(KneeboardApps, AddAvoidsAMirror) {
  // Kneeboard 1 at the default and its mirror: the new one is at x = 0.50.
}
TEST(KneeboardApps, DeleteSourceKeepsMirrors) {
  // Source x = 0.2, mRY = 0.3; M1 mirrors it, disabled in VR; M2 mirrors M1.
  // After deleting the source: M1 independent at x = -0.2, mRY = -0.3, still disabled,
  // with the source's size, zoom and opacity; M2 still mirrors M1.
  // Deleting M1 instead: M2 becomes independent at x = 0.2.
}
TEST(KneeboardApps, BrokenMirrorsDoNotCrash) {
  // A mirror of itself, two mirrors of each other, and a mirror of a missing GUID:
  // ResolvePose gives nullopt; add and delete still work.
}
TEST(KneeboardApps, Inheritance) {
  EXPECT_TRUE(ShouldInheritKneeboardApps(false, tabsA, tabsA));
  EXPECT_FALSE(ShouldInheritKneeboardApps(false, tabsB, tabsA));
  EXPECT_FALSE(ShouldInheritKneeboardApps(true, tabsA, tabsA));
}
```

In `ViewsSettings_test.cpp`: a literal of today's format with a mirror loads and saves unchanged; an empty `mViews` survives save and load; `KneeboardAppsSettings` round-trips.

- [ ] **Step 2: Run** the build. Expect a failure on the missing header.
- [ ] **Step 3: Implement.** Never call `GetIndependentSettings()` on a mirror: it ends the process.
- [ ] **Step 4: Run** `ctest --test-dir build-tests -C Debug -R "KneeboardApps|ViewsSettings"`. Expect PASS. Then the full C++ gate.
- [ ] **Step 5: Commit** `feat(views): app lists per kneeboard`.

### Task 2: The app window always has its own view

This comes before Task 3 so that zero kneeboards never leaves the window without a view.

**Files:**
- Modify: `KneeboardState.cpp` (`InitializeViews`, `GetAppWindowView`), `AdvancedSettingsPage.*` (remove **App window view**), `VRSettingsPage.xaml.cpp` (`AddView`), `MainWindow.*`
- Delete: `AppWindowViewModeDialog.*`

**Interfaces:**
- Produces: `GetAppWindowView()` never returns null once `KneeboardState::Init` has finished, and never returns an in-game kneeboard.

- [ ] **Step 1:** Always create `mAppWindowView`; drop the switch on `mAppWindowMode`. Keep the enum and the JSON field so the stored value survives, and mark it unused in a comment.
- [ ] **Step 2:** Remove the setting, the dialog and `PromptForViewMode`.
- [ ] **Step 3: Run** the C++ gate.
- [ ] **Step 4: Manual checks:** changing tab in the window leaves the viewer unchanged. With the window in front, next app moves the window; with a game in front, it moves the kneeboard. The stored `AppWindowMode` is still in `Views.json` after a save.
- [ ] **Step 5: Commit** `feat(app): the app window has its own view`.

### Task 3: Use the lists in the running app; support empty and zero kneeboards

**Files:**
- Create: `NewInstallation.{hpp,cpp}`
- Modify: `KneeboardState.{hpp,cpp}`, `Settings.{hpp,cpp}`, `PluginRuntime.cpp:255-275`, `KneeboardView.{hpp,cpp}`, `UserActionHandler.cpp`, `BookmarksUILayer.cpp`, `HeaderUILayer.*`, `ToolbarItems/{SwitchTabFlyout,SwitchTabAction,NextTabAction,PreviousTabAction}.cpp`, `src/tests/ViewsSettings_test.cpp`, `src/tests/CMakeLists.txt`

**Interfaces:**
- Consumes: Tasks 1 and 2.
- Produces:
  - `KneeboardApps` as a per-profile settings section (`mSettings.mKneeboardApps`).
  - `Kneeboards KneeboardState::GetKneeboards() const;` and `task<void> KneeboardState::SetKneeboards(const Kneeboards&);`: both parts under one lock, one save. `SetViewsSettings` stays for changes that don't touch lists.
  - `std::vector<std::shared_ptr<ITab>> KneeboardState::GetTabsForKneeboard(const winrt::guid&) const;`
  - `Event<> KneeboardView::evTabsChangedEvent;` and a public `GetRootTabs()`.
  - `bool IsNewInstallation(const std::filesystem::path& settingsDirectory);`

- [ ] **Step 1: Write the failing test** for `IsNewInstallation`, with temporary folders. True: missing, empty, or holding only `Profiles.json`, which already exists on a real first launch. False: with a `Profiles\` folder, or with `Settings.json`.
- [ ] **Step 2: New installations start empty.** In `Settings::Load`, for the default profile, evaluate it before `MigrateToProfiles`, and clear `mViews.mViews` when it's true. Don't change the default in `ViewsSettings`.
- [ ] **Step 3: Load and save the lists.** `Load`: when `ShouldInheritKneeboardApps` is false and the profile has no file of its own, use an empty `KneeboardAppsSettings`. `Save`: write `KneeboardApps.json` whole, not as differences, whenever the profile has its own `Tabs.json` or its lists differ from the parent's.
- [ ] **Step 4: One place decides the apps.** `GetTabsForKneeboard` wraps `ResolveKneeboardApps`. Use it in `InitializeViews` and in the `evTabsChangedEvent` handler for `mViews`. `mAppWindowView` keeps every app.
- [ ] **Step 5: A saved change must not disturb a kneeboard.** For a view that already existed, `InitializeViews`:
  - doesn't add the repaint listener again;
  - calls `SetTabs` only when that kneeboard's resolved list differs from the last one applied, so a swap survives a nudge;
  - applies `mDefaultTabID` only when it differs from the last one applied, on a profile switch, or when the app being shown has left the list. `mSettings` is already overwritten by then, so keep both "last applied" values per view.
- [ ] **Step 6: A kneeboard with no apps.** Guard a null `mCurrentTabView` in `PostUserAction` (page and bookmark actions do nothing), `GetBookmark`, `GetBookmarks`, the add, remove and has-bookmark functions, `PostCustomAction`, `SwitchTabAction` and `BookmarksUILayer`. It draws "No apps. Add some in OpenKneeboard."
- [ ] **Step 7: Zero kneeboards.** Replace the `count - 1` logic with `ClampActiveKneeboard`. Guard `mViews.at`, `mViews.front` and the results of `GetViewForGlobalInput()` and `GetInGameViewForGlobalInput()`. `SetVRSettings` (line ~793) is a known crash. List every use and what it now does in the task report.
- [ ] **Step 8: In-game toolbar.** The switch-app menu and the next and previous buttons use the kneeboard's own apps instead of the global list, and refresh on `evTabsChangedEvent`. Bookmark buttons for an app that has left the kneeboard go away.
- [ ] **Step 9: Set-tab requests.** By position: the index counts within the target kneeboard's list. By name or ID, when the app isn't on that kneeboard: log and return before changing its page. Today `SetCurrentTab` would change the page of the wrong app.
- [ ] **Step 10: Plugin back ends.** `Reschedule` builds its set of tab types from `GetAppsOnKneeboards`. Call `Reschedule()` after `SetKneeboards`, `SetViewsSettings` and a profile switch. Keep `UnassignedPluginDoesNotRun` passing.
- [ ] **Step 11: Run** the C++ gate.
- [ ] **Step 12: Manual checks,** editing the files by hand with the app closed. For each, press every bound action, send set-tab and plugin custom actions from the remote-control programs, change a VR setting and switch profile:
  - one kneeboard with `"CycleAllApps": false` and two apps; next and previous stay within those two, and so does the in-game menu;
  - the same with `"Apps": []`;
  - `"Views": []`; also open the old Virtual Reality page;
  - an unmodified settings folder: every kneeboard shows every app, as before.
- [ ] **Step 13: More manual checks:**
  - Profile B has an extra app; give a kneeboard its own list in Default; switch to B: it still shows all of B's apps.
  - Show the third app, nudge the kneeboard: still the third app. Swap, nudge: still swapped.
  - A plugin app on no kneeboard during a mission: its back end doesn't start. Add it: it starts. Remove it: it stops.
- [ ] **Step 14: Commit** `feat(views): show each kneeboard's own apps`.

### Task 4: Apps page

**Files:**
- Create: `AppsPage.*`, `AddAppMenu.{h,cpp}`, `PluginActions.{h,cpp}`
- Create: `KneeboardText.{hpp,cpp}`, `src/tests/KneeboardText_test.cpp`
- Modify: `MainWindow.*`, `TabsSettingsPage.*`, `PluginsSettingsPage.*`, both `CMakeLists.txt`

**Interfaces:**
- Produces:

```cpp
// AddAppMenu.h: fills `flyout` with app types, plugin app types, "Install a plugin…"
// and "Installed plugins". Moved from TabsSettingsPage::CreateAddTabMenu and its Create*Tab.
// Pages have no XamlRoot in their constructor, so it's fetched when an item is clicked.
void FillAddAppMenu(MenuFlyout, std::function<XamlRoot()>, audited_ptr<KneeboardState>,
  std::function<task<void>(std::vector<std::shared_ptr<ITab>>)> addTabs);
// PluginActions.h: moved from PluginsSettingsPage.
bool IsOwnInstall(const Plugin&);
task<void> RevokePluginApproval(KneeboardState*, Plugin);
enum class RemoveChoice { Cancel, KeepSettings, DeleteSettings };
task<RemoveChoice> AskHowToRemove(XamlRoot, std::string title, std::string message);
task<bool> RestoreApp(audited_ptr<KneeboardState>, winrt::guid app);
task<bool> UninstallPlugin(XamlRoot, audited_ptr<KneeboardState>, Plugin);
task<bool> RemoveApp(XamlRoot, audited_ptr<KneeboardState>, std::shared_ptr<ITab>);
enum class AppProblem { None, FileMissing, PluginMissing, PluginTooNew, NeedsApproval };
AppProblem GetAppProblem(KneeboardState*, const std::shared_ptr<ITab>&);
/// One line for plugins with a component, else empty.
std::string DescribePluginStatus(KneeboardState*, const std::shared_ptr<ITab>&);
// KneeboardText.h
std::string DescribeKneeboards(const Kneeboards&, const winrt::guid& app, const Guids& available);
```

`DescribeKneeboards`: "On Main", "On Main and Notes", "On Main, Notes and Map", "Not on any kneeboard". A kneeboard that cycles through all apps counts.

`DescribePluginStatus`, first match: "Not running: needs your approval", "Not running: add it to a kneeboard", "Stopped: {reason}", "Running", "Starts with your next mission". Approval is checked by comparing the plugin's permissions with the saved approval, because the scheduler doesn't look at plugins that aren't on a kneeboard.

- [ ] **Step 1: The window stays on the new pages.** In `MainWindow::OnTabChanged`, navigate only when the current page is `TabPage`, or nothing is shown yet. Otherwise adding or reordering an app would leave the page. Add a temporary **Apps** item to `FooterMenuItems`, handled like `HelpNavItem`; an item in the tab list would break `OnTabSettingsChanged`, which reads a JSON tag from every item.
- [ ] **Step 2: Test `DescribeKneeboards`** in `KneeboardText_test.cpp` with those four results and a cycle-all kneeboard.
- [ ] **Step 3: Move the add-app and plugin code** into the two shared files, and make the old pages call them with their own `addTabs`. Build the web address dialog in code, since it's XAML owned by the old page today. The old pages must still work.
- [ ] **Step 4: Ask what happens to settings.** `AskHowToRemove` is a dialog with three buttons: **Remove, keep settings**, **Remove and delete settings**, and **Cancel** (default, and what Escape does). `RemoveApp`, `UninstallPlugin` and Restore default apps all use it. Keep: `KeepRemovedApp` for each app and save, then remove the tabs, so a failure in between never loses anything. Delete: remove the tabs, then `RemoveAppFromKneeboards`. Add `nlohmann::json TabsList::GetTabSettings(const std::shared_ptr<ITab>&) const`, split out of `GetSettings()`, and make `LoadTabFromJSON` public.
- [ ] **Step 5: Change `UninstallPlugin`.** Today it keeps the plugin's apps and their "Plugin Not Installed" state. Now it also removes the plugin's apps from the active profile. Dialog text: "This removes {apps} from this profile ({kneeboards}). If you keep their settings, you can restore them with their bookmarks and places on kneeboards after installing the plugin again. Profiles with their own apps keep them, but they stop working until then. Files the plugin saved are kept either way. To update a plugin, install the new version over this one." A plugin with no apps in the profile gets a plain **Uninstall** and **Cancel**.
- [ ] **Step 6: `RemoveApp`:** "Remove {name}?" with "It's on {kneeboards}. If you keep its settings, you can restore it later with its bookmarks and places on kneeboards." For file and folder apps, add "The original file isn't deleted."
- [ ] **Step 7: Removed apps:** a submenu of the add menu, hidden when there are none. Each has **Restore** and **Delete settings…**, which asks first. `RestoreApp` loads the saved entry with its old ID, adds it at the end of Apps, saves, and only then takes it out of `mRemovedApps`; if loading fails, it stays there. If an app with that ID is already in the profile, it isn't added twice. After installing a plugin that has kept apps, the offer is **Restore {apps}** instead of adding new ones.
- [ ] **Step 8: Build the page** (screens 02, 06, 64): a reorderable `ListView`, row contents as in spec 5.2, Alt+Up and Alt+Down on the selected row. **Change kneeboards** and **Add to a kneeboard** are added in Task 10. Plugin rows show `DescribePluginStatus`. A row with a problem says what it is, keeps its kneeboard names, and has a button: **Choose another file**, **Approve…**, or **Install a plugin…**.
- [ ] **Step 9: More > Restore default apps.** In Default: "This replaces all apps in this profile with the ones OpenKneeboard starts with. Kneeboards left without apps will show all of them." In another profile, where the reset really brings back Default's apps: "This replaces this profile's apps with the ones in Default. Kneeboards left without apps will show all of them." The buttons are **Replace, keep settings**, **Replace and delete settings** and **Cancel**. Only apps whose ID doesn't come back are kept as removed. Then `ResetTabsSettings()` and `DropMissingApps`.
- [ ] **Step 10: Installed plugins** submenu: each plugin with its app types to add, and **Uninstall…** when `IsOwnInstall`.
- [ ] **Step 11: Run** the C++ gate.
- [ ] **Step 12: Manual checks:** add each app type from the new page and the old one; install and uninstall a sample plugin; uninstall a plugin with no app left; remove an app that's on two kneeboards and see both lists change; switch to a profile with its own apps and see that it kept them; restore defaults in Default and in another profile; revoke approval for a plugin on no kneeboard and see the status. Remove an app with bookmarks that's on two kneeboards, keep its settings, restart, restore it: same bookmarks, settings and places. Do it again with delete: nothing is left in the files. Press Escape in each dialog: nothing changes. Uninstall a plugin and keep settings, reinstall, restore.
- [ ] **Step 13: Commit** `feat(app): Apps page`.

### Task 5: App page

**Files:**
- Create: `AppPage.*`, `TabUIData.{idl,h,cpp}`
- Modify: `TabsSettingsPage.*` (use the moved `TabUIData` types), `TabPage.*`, `AppsPage.*`, `MainWindow.*`, `CMakeLists.txt`

**Interfaces:**
- Consumes: Task 4.
- Produces: navigation to `AppPage` with the app's boxed `ITab::RuntimeID` (`uint64_t`), as `TabPage` takes today.

- [ ] **Step 1: Move** `TabUIData` and its subclasses into their own files. No behavior change.
- [ ] **Step 2: Preview** (left): a `Frame` hosting `TabPage`. `OnNavigatedTo` calls `GetAppWindowView()->SetCurrentTabByRuntimeID(id)`. If the window's app changes while the page is open (next-app binding), the page switches to that app. **Full size** navigates to `TabPage` alone (09). `MainWindow::FrameTick` paints only a `TabPage` that is the window's own page, so `AppPage` exposes its hosted one and `FrameTick` paints that too. When hosted, `TabPage` hides its approval bar, because the app page has its own and a link in the preview would open inside the preview.
- [ ] **Step 3: Show now** in the page's header: puts this app, at the page shown in the preview, on a kneeboard. One kneeboard with this app: a button, "Show on {name}". Several: a menu of them. None: hidden. `KneeboardState::ShowOnKneeboard(const winrt::guid& kneeboard, ITab::RuntimeID, bool withPage)` sets the kneeboard's app, and with `withPage` its page, from `GetAppWindowView()`. Only a normal page is sent, not the contents view. It returns quietly if the app isn't on that kneeboard.
- [ ] **Step 4: Settings** (right): name, the per-type settings from today's Tab Settings templates, and debug information where the app has it.
- [ ] **Step 5: Bookmarks:** a list of the app's bookmarks, each with go to and rename. Today they're only listed in the side menu, which goes away in Task 13. Hide it when bookmarks are off in Advanced.
- [ ] **Step 6: Plugins** (07, 65): `DescribePluginStatus`, permission lines, **Approve…** or **Revoke approval**, version, **Uninstall plugin…**. `TabPage`'s **Plugin settings** link now opens the app page.
- [ ] **Step 7: Missing file** (66): for single-file and folder apps, when the path doesn't exist, an `InfoBar` with **Choose another file** or **Choose another folder**, which calls `SetPath`.
- [ ] **Step 8: Layout:** two columns, stacked below 900 px of page width. **Remove app** is at the top right, and `DescribeKneeboards` is under the title.
- [ ] **Step 9: Removed while open:** if the app disappears (removed, profile switched), go to the Apps page and drop stale `AppPage` entries from the back stack, as `MainWindow` does for `TabPage`.
- [ ] **Step 10: Run** the C++ gate.
- [ ] **Step 11: Manual checks:** every app type opens and each setting still saves. Draw on a page with the mouse. Rename a bookmark. Turn to page 5 of a PDF, **Show now**: the viewer shows page 5. Rename a PDF, then use **Choose another file**. Switch profile with the page open.
- [ ] **Step 12: Commit** `feat(app): one page per app`.

### Task 6: Text size per app

**Files:**
- Create: `IHasTextSize.hpp`
- Modify: `PlainTextPageSource.{hpp,cpp}`, `PlainTextFilePageSource.*`, `FilePageSource.*`, `FolderPageSource.*`, `SingleFileTab.*`, `FolderTab.*`, `DCSRadioLogTab.*`, `DCSBriefingTab.*`, `AppPage.*`, `DisplaySettingsPage.*` (remove the control)

**Interfaces:**
- Produces: `struct IHasTextSize { virtual std::optional<float> GetTextSize() const = 0; virtual void SetTextSize(std::optional<float>) = 0; };` and `PlainTextPageSource::SetTextSize(std::optional<float>)`.

- [ ] **Step 1:** `PlainTextPageSource` uses its own value, or `GetTextSettings().mFontSize` when it has none. Both `OnSettingsChanged` and `SetTextSize` rebuild the text format and pages.
- [ ] **Step 2:** The four tabs implement `IHasTextSize`, save it as `FontSize` in their settings when set, and pass it to page sources, including those created later by a folder change. A single file or folder has it only when what it shows is plain text; `SingleFileTab` already tells PDF, web and image files apart.
- [ ] **Step 3:** `AppPage` shows **Text size** for these apps, with the Display page's range, and **Use default** to clear it.
- [ ] **Step 4: Run** the C++ gate.
- [ ] **Step 5: Manual checks:** two text files with different sizes, side by side; the old global size still applies to apps without one; restart keeps both.
- [ ] **Step 6: Commit** `feat(app): text size per app`.

### Task 7: Kneeboards page and kneeboard page

**Files:**
- Create: `KneeboardsPage.*`, `KneeboardPage.*`
- Modify: `MainWindow.*` (a temporary **Kneeboards** footer item), `CMakeLists.txt`

**Interfaces:**
- Consumes: Task 1; `GetAllViewsInFixedOrder()`.
- Produces: navigation to `KneeboardPage` with the kneeboard's boxed `winrt::guid`.

- [ ] **Step 1: Test and write the position text** in `KneeboardText`: `std::string FormatOffset(float meters, std::string_view negative, std::string_view positive)` and `std::optional<float> ParseOffset(std::string_view, negative, positive)`.
  - −0.17 with "left", "right" gives "17 cm left"; 0 gives "0 cm"; 0.055 gives "5.5 cm right".
  - Read back: "17 cm left", "17 left", "-17" and "−17 cm" give −0.17; "17" and "17 cm right" give 0.17; "abc", "" and "17 cm up" give nothing.
  - `DescribePosition(const VRPose&)`: "17 cm left, 62 cm below eye level". It doesn't claim a leg, as the mockup does.
- [ ] **Step 2: Kneeboards page** (11, 17, 18, 49 to 52): one card per kneeboard, wrapping, with `DescribePosition` and its apps. With none: a centered prompt with **Add kneeboard**, and no VR button. While any kneeboard has no apps, the subtitle is "Next, choose which apps it shows." and **Assign apps** is the main button (Task 10 adds it). Pictures come in Task 9.
- [ ] **Step 3: While flying:** Recenter, Next app and Previous app with their current bindings from `GetInputDevices()`, using the labels the Input page uses. "Not set" is a warning. **Set** or **Edit** opens the Input page. Caption: "In the sim, sit as you fly and press Recenter first. Recenter can share the sim's own recenter button. For the others, pick buttons the sim doesn't use. All kneeboards share these."
- [ ] **Step 4: Kneeboard page** (20 to 23, 56). Every current control has a place:

| Today's control | Here |
|---|---|
| Enabled in VR | **Show in VR** |
| Positioning and size: mirror of… | **Mirror**: Off, or "Opposite {name}" |
| Default tab | **Opens with**: **The first app**, or an app on this kneeboard |
| Width, height limit | **Max width**, **Max height**, in cm |
| Eye level, left-to-right, forward | **Eye level** (`mEyeY`, below or above), **Left or right** (`mX`), **Forward** (−`mZ`, behind or ahead), using `FormatOffset` and `ParseOffset` in a `NumberBox` formatter like `MetersNumberFormatter` |
| Pitch, yaw, roll | **Tilt** is −`mRX` (0° upright, 90° flat; today's page shows `mRX` + 90°, so its numbers change), **Turn** is −`mRY` and **Roll** is −`mRZ` as today, in degrees |
| Position fields off until you recenter in this session | Dropped, because the drawing shows where they are. Instead: "You haven't recentered since OpenKneeboard started." |
| Recenter now, Go to bindings | **Recenter now**; bindings are under **While flying** |
| Header, footer and bookmarks cropped | **Toolbar, footer**: Shown, Hidden |
| Gaze target size, horizontal and vertical | **Look area**: Small 0.5, Normal 1, Large 2, or Custom with both numbers |
| Gaze zoom, zoom level | **Zoom when you look at it**, **Zoom** |
| Opacity, both | **Opacity**, **When looked at** |

- [ ] **Step 5: A stored value that doesn't match a choice** (such as a look area of 1.3) shows as Custom and is never changed by opening the page. Fields show the stored value rounded and write only what the user edits.
- [ ] **Step 6: Apps list:** reorder by drag or Alt+Up and Alt+Down, remove, and **Show now**, which calls `ShowOnKneeboard`. It sends the page too if that app's page has been open in the window since OpenKneeboard started; otherwise the kneeboard stays on its own page, instead of jumping to page 1. `KneeboardState` keeps the set of apps opened that way; `AppPage` adds to it. **Cycle through all apps** calls `SetCycleAllApps`, with "On: these first, then every other app" or "Off: only the apps above".
- [ ] **Step 7: Rename, Delete and Undo.** Rename also updates the running view's name. Delete uses `DeleteKneeboard`, goes back to Kneeboards, and offers **Undo** there. Turning a mirror on also offers **Undo**, because the kneeboard's own position, size, zoom and opacity are replaced. Turning it off copies its source, mirrored, as today.
- [ ] **Step 8: Mirrored kneeboard:** position fields are disabled, with "Follows {name}". The menu doesn't offer itself or another mirror, and is off for one that has mirrors. Existing files with a mirror of a mirror still load; `ResolvePose` handles them.
- [ ] **Step 9: Live changes:** nudges, opacity or visibility changed from a remote-control program while the page is open show up, without overwriting a field being edited. `evSettingsChangedEvent` also reports the page's own saves, and late: ignore it when the settings equal what the page last wrote.
- [ ] **Step 10: A kneeboard that's gone** (deleted, undone, profile switched): the page goes to Kneeboards instead of ending the app as the old controls do, and its entries leave the back stack. The same goes for every page that takes a kneeboard's ID.
- [ ] **Step 11: Run** the C++ gate.
- [ ] **Step 12: Manual checks:** each control against `Views.json`; open and leave the page with unusual values and compare the file before and after (no difference); delete a mirrored kneeboard's source; with eight apps and cycle on, turn it off (all eight stay) and remove one; press Back after deleting.
- [ ] **Step 13: Commit** `feat(app): Kneeboards pages`.

### Task 8: Layout math

**Files:**
- Create: `KneeboardLayout.{hpp,cpp}`, `src/tests/KneeboardLayout_test.cpp`
- Modify: both `CMakeLists.txt`

**Interfaces:**
- Produces:

```cpp
namespace OpenKneeboard::KneeboardLayout {
using Vec3 = DirectX::SimpleMath::Vector3;
struct Point { float mX {}, mY {}; };
/// Seen from the pilot's eyes, looking 35 degrees down.
struct SeatCamera {
  float mScale, mCenterX, mCenterY;
  static SeatCamera ForSize(float width, float height); // 0.52w, 0.5w, 0.43h
};
std::array<Vec3, 4> GetCorners(const VRPose&, Geometry2D::Size<float>); // TL, TR, BR, BL; origin = eyes
std::optional<Point> Project(const SeatCamera&, const Vec3&); // nullopt if depth < 0.05 m
Vec3 GetDirection(const SeatCamera&, Point);                  // unit vector
VRPose DragInSeatView(const SeatCamera&, const VRPose&, Point delta);
VRPose DragFromAbove(const VRPose&, float dxMeters, float dzMeters);
VRPose TurnTo(const VRPose&, float dxMeters, float dzMeters); // grip position relative to center
VRPose ChangeDistance(const VRPose&, float meters);           // along the line from the eyes
}
```

- World axes as in `VRKneeboard.cpp`: x right, y up, −z forward. Corners use its rotation order (X, then Y, then Z, then translation).
- With f = −z and the 35° pitch p: depth = −y·sin p + f·cos p, up = y·cos p + f·sin p, and the point is (cx + s·x/depth, cy − s·up/depth).
- `DragInSeatView` moves the projected center by `delta`, keeps the distance from the eyes, and keeps rotation. If the center doesn't project, it returns the pose unchanged.
- Distance is kept between 0.10 m and 3.00 m by functions that change it, but a stored value outside that isn't touched until it's dragged.

- [ ] **Step 1: Write the failing tests:**

```cpp
constexpr auto Cam = [] { return SeatCamera::ForSize(640, 420); };
TEST(KneeboardLayout, ProjectsKnownPoint) {
  const auto p = Project(Cam(), {-0.17f, -0.62f, -0.42f});
  ASSERT_TRUE(p);
  EXPECT_NEAR(p->mX, 239.1f, 0.2f);
  EXPECT_NEAR(p->mY, 307.6f, 0.2f);
}
TEST(KneeboardLayout, BehindThePilotDoesNotProject) {
  EXPECT_FALSE(Project(Cam(), {0, 0, 0.5f}));
}
TEST(KneeboardLayout, DirectionInvertsProject) {
  // For five points: GetDirection(Project(v)) * v.Length() is within 1e-4 of v.
}
TEST(KneeboardLayout, SeatDragKeepsDistanceAndRotation) {
  // Default pose, delta (30, -20): distance within 1e-4, rotations equal,
  // new center projects to old center + (30, -20) within 0.05.
}
TEST(KneeboardLayout, CornersMatchTheRenderer) {
  // Pose with mRX, mRY and mRZ all non-zero: the center and the edge directions match
  // what VRKneeboard gives for a head at the origin, within 1e-4. GetKneeboardPose is
  // private: use the TestableVRKneeboard and GetLayers pattern in VRKneeboard_test.cpp,
  // with gaze off and recenter count 0.
}
TEST(KneeboardLayout, DefaultPoseFacesThePilot) {
  // The face normal points toward the eyes: dot(normal, -center) > 0.
}
TEST(KneeboardLayout, TurnGrip) {
  // Grip straight toward the pilot (0, +0.2): mRY == 0.
  // Grip to the left of that (-0.2, 0.2): mRY == -pi/4 within 1e-4. mRX, mRZ unchanged.
}
TEST(KneeboardLayout, DistanceLimits) {
  // ChangeDistance by -5 gives 0.10 m; by +5 gives 3.00 m; direction unchanged.
}
```

- [ ] **Step 2: Run,** expect a build failure. **Step 3: Implement.** **Step 4: Run** `ctest -R KneeboardLayout`, expect PASS, then the full gate.
- [ ] **Step 5: Commit** `feat(views): kneeboard layout math`.

### Task 9: Edit layout page

**Files:**
- Create: `KneeboardLayoutPage.*`, `KneeboardThumbnail.{h,cpp}`
- Modify: `KneeboardsPage.*`, `KneeboardPage.*`, `CMakeLists.txt`

**Interfaces:**
- Consumes: Tasks 1, 7 and 8.
- Produces: `Canvas CreateKneeboardThumbnail(const ViewSettings&, const std::vector<ViewSettings>& all, Size)`; navigation to `KneeboardLayoutPage` with an optional kneeboard `guid` to select.

- [ ] **Step 1: The drawing.** A XAML `Canvas` for each view, with the seat shapes from `seat()` in the mockup's `build.py` (its "desk" look). Each kneeboard is a focusable `ContentControl` holding a `Polygon` and its name, with an accessible name such as "Notes, 17 cm right, 62 cm below eye level, 42 cm forward". Mirrors are drawn at their mirrored position. The caption says "A guide only; cockpits differ."
- [ ] **Step 2: Out of view.** Kneeboards that don't project, or whose center is outside the seat view, are listed as buttons under it: "Not in this view: Map". Selecting one selects it in both. The view from above scales so that every kneeboard fits, with at least 0.8 m shown.
- [ ] **Step 3: Dragging.** Pointer moves redraw only. The position is saved once, on release. Escape or lost capture puts it back. Seat view: `DragInSeatView`. From above: `DragFromAbove`; its grip: `TurnTo`. Corner grips change maximum width and height, at least 0.01 m.
- [ ] **Step 4: Keyboard,** on the focused kneeboard: in 1 cm steps. From the seat: arrows move left, right, up and down at the same distance. From above: arrows move left, right, farther and nearer. In both, Page Up is farther, Page Down nearer, Shift and arrows resize, and Delete deletes. Turn and tilt use the fields. Tab enters each drawing once, and Ctrl+arrow or the list of names picks another kneeboard inside it. The new position is announced to screen readers. Key repeat redraws at once and saves when the key is released.
- [ ] **Step 5: Exact fields** for the selected kneeboard as in screen 12, sharing Task 7's conversions, with **More settings**, **Assign apps** (Task 10) and **Delete**.
- [ ] **Step 6: Undo.** Before each change, push the current `Kneeboards`. **Undo** and Ctrl+Z restore the last one. When someone else changes the settings (a remote-control program; tell them apart as in Task 7), older entries can no longer be restored whole, so they're dropped, except deletions: those become "put this kneeboard back", which adds only that kneeboard, its apps and the mirrors it had. A profile switch drops everything. After **Done**, the Kneeboards page still offers **Undo** for the last deletion.
- [ ] **Step 7: Add kneeboard** uses `AddKneeboard` and selects it. At 16 it's disabled, with the reason in a tooltip and in its accessible description.
- [ ] **Step 8: Mirrored kneeboards** can be selected but not dragged; the fields say "Follows {name}".
- [ ] **Step 9: Thumbnails** on the Kneeboards page and in its cards.
- [ ] **Step 10: Run** the C++ gate.
- [ ] **Step 11: Manual checks:** drag while a kneeboard shows something other than its first app; it must not change. Watch `Views.json`: one write per drag. Set forward to −50 cm and recover it from the page. Delete a kneeboard, nudge another from a remote-control program, then Undo: the deleted one returns and the nudge stays. Do everything with the keyboard only. Compare the drawing with the headset for three positions.
- [ ] **Step 12: Commit** `feat(app): edit the kneeboard layout`.

### Task 10: Assign apps page

**Files:**
- Create: `AssignAppsPage.*`
- Modify: `AppsPage.*`, `AppPage.*`, `KneeboardsPage.*`, `KneeboardPage.*`, `KneeboardLayoutPage.*`, `CMakeLists.txt`

**Interfaces:**
- Consumes: `PlaceApp`.
- Produces: navigation with a boxed string: `app:<guid>` (from an app), `kneeboard:<guid>` (from a kneeboard) or empty.

- [ ] **Step 1: Build the page** (03 to 05, 24, 27): the app list, and one `ListView` per kneeboard in a horizontal `ScrollViewer`. Dragging from the list adds; between columns moves; within a column reorders. All call `PlaceApp`.
- [ ] **Step 2: Without a mouse:** with an app selected, each column has **Add {app}**. In a column, Alt+Up and Alt+Down reorder and Delete removes. Focus stays on the item that moved.
- [ ] **Step 3: Every column has the Cycle through all apps switch** (24), using `SetCycleAllApps`. While it's on, the column shows its list, then "and every other app".
- [ ] **Step 4: No kneeboards:** say so, with **Add kneeboard**.
- [ ] **Step 5: Undo** as in Task 9. **Done** calls `Frame().GoBack()`, so it returns to the page it came from.
- [ ] **Step 6: Link it** from the buttons in the five pages: **Change kneeboards**, **Add to a kneeboard**, **Assign apps**.
- [ ] **Step 7: After installing a plugin,** adding its app opens this page with that app selected, because it won't run until it's on a kneeboard.
- [ ] **Step 8: Run** the C++ gate.
- [ ] **Step 9: Manual checks:** screens 03 to 06 by mouse, then by keyboard; five kneeboards; one app on two kneeboards; open from each of the five pages and check where **Done** goes; assign on a fresh default profile, restart, and check the apps are still there.
- [ ] **Step 10: Commit** `feat(app): assign apps to kneeboards`.

### Task 11: Plugin settings: manifest, checks and storage

**Files:**
- Create: `PluginSettings.{hpp,cpp}`, `src/tests/PluginSettings_test.cpp`, `src/tests/data/plugin-v2-settings.json`
- Modify: `Plugin.{hpp,cpp}`, `PluginStore.cpp`, `PluginTab.{hpp,cpp}`, `InstallPlugin.cpp`, both `CMakeLists.txt`

**Interfaces:**
- Produces:

```cpp
// Plugin::TabType gains: std::vector<Setting> mSettings;  (JSON "Settings")
struct Setting {
  enum class Type { Invalid, Text, Choice };
  struct Choice { std::string mValue; std::string mName; };
  std::string mID, mName, mDescription;
  Type mType {Type::Invalid};
  std::string mDefault;
  std::vector<Choice> mChoices;
};
/// A message naming the plugin's setting that's wrong, or nullopt.
std::optional<std::string> ValidatePluginSettings(const Plugin::TabType&);
bool IsValidSettingValue(const Plugin::TabType::Setting&, const nlohmann::json&); // false if not a string
/// Every declared ID with its stored value, or its default if missing or invalid.
nlohmann::json ResolvePluginSettings(const Plugin::TabType&, const nlohmann::json& stored);
// PluginTab
nlohmann::json GetAppSettings() const;              // resolved
void SetAppSetting(std::string_view id, nlohmann::json value); // ignores invalid values
```

Stored in the app's `Settings` in `Tabs.json` as `"AppSettings"`: only values that differ from the default. Stored values whose ID isn't declared are kept in the file and not returned, so a downgrade and upgrade doesn't lose them.

- [ ] **Step 1: Write the failing tests:**
  - The data file (one setting of each type) parses with every field.
  - `ValidatePluginSettings` passes that file, and fails, naming the setting, for: duplicate ID; empty ID or name; unknown type; `Choice` with no choices, duplicate values, or a default that isn't one; `Text` default over 2,048 characters; 33 settings.
  - `IsValidSettingValue`: 2,048 characters pass and 2,049 fail; a number instead of a string fails; a `Choice` value that isn't listed fails.
  - `ResolvePluginSettings`: defaults for an empty object, for `null`, and for a wrong type; a stored valid value; unknown IDs left out.
- [ ] **Step 2: Run,** expect a build failure. **Step 3: Implement.**
- [ ] **Step 4: Refuse at install,** in the loop over `TabTypes` (`InstallPlugin.cpp:351-373`), before anything is copied. Not next to `ValidatePluginComponent`, which only runs for plugins with a component. At load (registry plugins skip install), bad settings are dropped and logged, and the plugin still loads. A wrong JSON type inside `Settings` would throw and skip the whole plugin, so parse that part so that it can't.
- [ ] **Step 5:** `PluginTab` stores and saves values, and keeps them when the plugin isn't installed.
- [ ] **Step 6: Run** the C++ gate.
- [ ] **Step 7: Commit** `feat(plugins): settings declared in the manifest`.

### Task 12: Plugin settings: controls, page API and the moving map

**Files:**
- Modify: `AppPage.*`, `ChromiumPageSource.*`, `ChromiumPageSource_Client.*`, `WebPageSourceSettings`, `PluginTab.cpp`, `data/OpenKneeboardAPI.js`, `data/OpenKneeboard.d.ts`, `plugins/moving-map/{v2.json,src/lib.rs,src/map.rs,web/index.html,web/app.js}`, `rust/crates/okb-plugin-host/tests/samples.rs`, `docs/api/web-dashboards/plugins-v2.md`

**Interfaces:**
- Consumes: Task 11.
- Produces: `OpenKneeboard.GetAppSettings(): Promise<object>`, event `appSettingsChanged` with the same object as `detail`; `void ChromiumPageSource::SetAppSettings(nlohmann::json)`.

- [ ] **Step 1: Page API.** The first values travel with the page source's runtime-only settings, in their own field, so they're there before the page's first script. Allow the call by `Kind::Plugin`, not by `mPluginID`: that's only set for plugins with a component, and setting it for others would turn on the back-end API. `GetAppSettings` reads the current values on every call, so F5 gets new ones. The event goes to every open browser of that page source, as `unitsChanged` does. Pages that aren't plugin apps get the error "This page is not a plugin app". Only that app's page is told, not other apps of the same plugin.
- [ ] **Step 2: Controls** on the app page, in manifest order: `TextBox` or `ComboBox`. The description goes below. Text is saved on losing focus or Enter, not on each key. Names and descriptions go through `PluginDisplayText`.
- [ ] **Step 3: Moving map manifest:**

| ID | Name | Type | Default | Other |
|---|---|---|---|---|
| `tileUrl` | Tile server URL | Text | empty | "An https: server on the internet. {z}, {x} and {y} are filled in. Leave empty for a plain grid." |
| `zoom` | Zoom when opened | Choice | `50` | `25` Close, `50` Medium, `100` Far |
| `grid` | Grid spacing | Choice | `10000` | `5000` 5 km, `10000` 10 km, `20000` 20 km, `50000` 50 km |

- [ ] **Step 4: Moving map page.** Remove the URL box. Zoom buttons are at least 44 px, top right, with labels for screen readers, and change zoom for that session only. Only `https:` addresses of servers on the internet are used as tile URLs; anything else shows the grid and "Check the tile server URL in this app's settings."
- [ ] **Step 5: Moving map back end:** remove `MapSettings`, the `settings` message and the settings file, and drop `StoragePluginDir` from `v2.json`. Update its tests and `samples.rs`.
- [ ] **Step 6: Docs:** a "Settings" section in `plugins-v2.md` with the manifest shape, limits, API, event, and "Treat text values as untrusted: the user can type anything."
- [ ] **Step 7: Run** the C++ gate, and for the samples: `cargo fmt --check`, `cargo test` and `cargo build --release --target wasm32-wasip2`, each with `--manifest-path plugins/Cargo.toml`; `cargo nextest run` in `rust/`.
- [ ] **Step 8: Manual checks:** two moving maps with different URLs; change one and see only it update, with no reload; F5; restart; a mission with the map on a kneeboard; an old moving map install updated to this one.
- [ ] **Step 9: Commit** `feat(plugins): app settings for plugin pages`.

### Task 13: Home, the side menu and Settings cleanup

**Files:**
- Create: `HomePage.*`
- Modify: `MainWindow.*`, `SettingsPage.*`, `VRSettingsPage.*`, `AdvancedSettingsPage.*`, `InputBindingsControl.*` (words only), `LaunchURI.hpp`, `InstallPlugin.cpp`, `CMakeLists.txt`
- Delete: the files listed under File Structure

- [ ] **Step 1: Home** (01, 48): two tiles, as drawn. **Apps:** up to nine app icons with names, then "{n} apps. {name} isn't on any kneeboard." **Kneeboards:** the picture from `CreateKneeboardThumbnail`, each kneeboard with its number of apps (at most four, then "and {n} more"), and the next-app button. With no kneeboards: "Two steps: place your kneeboards, then assign apps" and **Place a kneeboard**. The window opens here.
- [ ] **Step 2: Side menu:** Home, Apps, Kneeboards; Help and Settings in the footer; profile switcher on top. The matching item is selected for each page and its subpages. Remove `NavigationItems`, `NavigationTag`, `RenameTab`, `RenameBookmark` and what's left of the automatic navigation in `OnTabChanged`. An app change never moves the window to another page.
- [ ] **Step 3: Settings** (10): Virtual Reality, Display, Input, Units, Advanced. Virtual Reality keeps the System section and gains **Change the active kneeboard by looking** from Advanced. Its **Restore defaults** calls only `ResetVRSettings()`.
- [ ] **Step 4: Links:** `Settings/Tabs` opens Apps, so existing links work. After installing a plugin, its messages point to Apps.
- [ ] **Step 5: Words:** Next app, Previous app, kneeboard instead of view, everywhere the user reads them: the Input and Advanced pages (including the **Tabs** looping switch), toolbar tooltips, `InstallPlugin.cpp` ("add tabs", "Tab Settings"; lines ~441, 484, 631, 659 to 688), and the plugin error texts. Search all `_()` and XAML text for "tab" and "view". Remove "Both kneeboards use the same set of tabs", which is no longer true.
- [ ] **Step 6: Delete the old pages.** `grep` for each deleted type name finds nothing. Go through every control on the deleted pages once more against Tasks 4 to 7.
- [ ] **Step 7: Profile switch:** pages about one app or kneeboard go to Apps or Kneeboards; others stay and refresh.
- [ ] **Step 8: Run** the C++ gate.
- [ ] **Step 9: Manual checks:** a new installation (empty settings folder) to two kneeboards with apps, without docs; an existing folder; every link and Back; `Restore defaults` on Virtual Reality leaves kneeboards alone.
- [ ] **Step 10: Commit** `feat(app): Home, Apps and Kneeboards navigation`.

### Task 14: Accessibility, themes, docs and final check

**Files:**
- Modify: as found; `docs/features/{multiple-views,dual-kneeboards,index,profiles,bookmarks,vr-zoom}.md`, `docs/how-to/`, `docs/screenshots/`, release notes text in the PR

- [ ] **Step 1: Keyboard and Narrator** pass over all seven new pages: every action reachable, focus visible, moves and undo announced.
- [ ] **Step 2: Themes:** light, dark and high contrast, in an 800 by 600 window and at 200% scaling. Fix what fails.
- [ ] **Step 3: Docs** with the new words and screenshots. Release notes name the changes users will notice: the three window changes in spec 4.5, plugins run only when on a kneeboard, removed apps can be restored, text size moved, tilt is measured from upright, uninstalling removes a plugin's apps.
- [ ] **Step 4: The spec's by-hand list** (section 8), in full, including the headset comparison by the user.
- [ ] **Step 5: Repeat Task 3's manual checks** in the finished app.
- [ ] **Step 6: Full gates** in Debug and Release, and `git diff master --stat` read for anything unintended.
- [ ] **Step 7: Commit** `docs: Home, Apps and Kneeboards`.
