// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <OpenKneeboard/ViewsSettings.hpp>

#include <shims/nlohmann/json.hpp>

#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace OpenKneeboard {

struct KneeboardAppList {
  winrt::guid mID;// the kneeboard: ViewSettings::mGuid
  bool mCycleAllApps {true};
  std::vector<winrt::guid> mApps;

  bool operator==(const KneeboardAppList&) const noexcept = default;
};

/// KneeboardApps.json: {"Kneeboards": [{"ID", "CycleAllApps", "Apps"}],
/// "RemovedApps": [...]}
struct KneeboardAppsSettings {
  std::vector<KneeboardAppList> mKneeboards;
  /// Removed with settings kept. Same shape as an entry in Tabs.json,
  /// bookmarks included.
  std::vector<nlohmann::json> mRemovedApps;

  bool operator==(const KneeboardAppsSettings&) const noexcept = default;
};

/// What the pages edit and Undo restores.
struct Kneeboards {
  ViewsSettings mViews;
  KneeboardAppsSettings mApps;

  bool operator==(const Kneeboards&) const noexcept = default;
};

using Guids = std::vector<winrt::guid>;

/// The kneeboard's entry; a kneeboard without one cycles through all apps.
KneeboardAppList GetAppList(
  const KneeboardAppsSettings&,
  const winrt::guid& kneeboard);

/// `available` is every app in the profile, in Apps order.
/// Cycle on: the list first, then every other app. Off: only the list. Unknown
/// IDs are skipped.
Guids ResolveKneeboardApps(const KneeboardAppList&, const Guids& available);

/// Apps on at least one kneeboard. Decides which plugins run.
std::set<winrt::guid> GetAppsOnKneeboards(
  const Kneeboards&,
  const Guids& available);

/// Turning it off with a list that shows no available app first appends every
/// available app, so the kneeboard isn't blank.
void SetCycleAllApps(
  Kneeboards&,
  const winrt::guid& kneeboard,
  bool,
  const Guids& available);

/// Moves or inserts; never duplicates. `index` counts after the app is taken
/// out of `to`.
void PlaceApp(
  Kneeboards&,
  const winrt::guid& app,
  std::optional<winrt::guid> from,
  const winrt::guid& to,
  std::size_t index);

/// `PlaceApp` in front of `before`, or last. Returns false, and changes
/// nothing, if the app or a kneeboard is gone, or the app isn't on `from`
/// anymore.
bool PlaceAppBefore(
  Kneeboards&,
  const winrt::guid& app,
  std::optional<winrt::guid> from,
  const winrt::guid& to,
  std::optional<winrt::guid> before,
  const Guids& available);

/// Moves the app one place in the kneeboard's list, past apps that aren't
/// available. Returns false if it can't.
bool StepApp(
  Kneeboards&,
  const winrt::guid& kneeboard,
  const winrt::guid& app,
  bool up,
  const Guids& available);

/// The first of `apps` that's available, but that no kneeboard shows.
std::optional<winrt::guid> FindAppOnNoKneeboard(
  const Kneeboards&,
  const Guids& apps,
  const Guids& available);

/// What the page that assigns apps is opened for: an app, a kneeboard or
/// neither. Pages take it as text: "app:{...}", "kneeboard:{...}" or empty.
struct AssignAppsTarget {
  std::optional<winrt::guid> mApp;
  std::optional<winrt::guid> mKneeboard;

  std::string ToString() const;
  /// Neither if it's not valid
  static AssignAppsTarget Parse(std::string_view);

  bool operator==(const AssignAppsTarget&) const noexcept = default;
};

/// Puts these apps of the kneeboard's list in this order. Apps in the list that
/// aren't in `order`, such as removed ones, keep their places.
void ReorderApps(Kneeboards&, const winrt::guid& kneeboard, const Guids& order);

/// Takes the app out of this kneeboard's list only.
void TakeAppOff(
  Kneeboards&,
  const winrt::guid& kneeboard,
  const winrt::guid& app);

/// Empties this kneeboard's list only, including the places of removed apps.
/// The apps and their settings stay.
void TakeAllAppsOff(Kneeboards&, const winrt::guid& kneeboard);

/// Settings deleted: drops the app from every list, as a default app, and from
/// mRemovedApps.
void RemoveAppFromKneeboards(Kneeboards&, const winrt::guid& app);

/// The ID of an entry in Tabs.json or mRemovedApps. Zero if it has no usable
/// one, so a hand-edited file can't throw.
winrt::guid GetSavedAppID(const nlohmann::json& tab);

/// The title of such an entry. "Untitled" if it has no usable one.
std::string GetSavedAppTitle(const nlohmann::json& tab);

/// Settings kept: stores the entry. Its places in lists stay, and are skipped
/// until it's restored. The same entry isn't stored twice; a different one with
/// the same ID gets a new ID, so neither is lost.
void KeepRemovedApp(Kneeboards&, nlohmann::json tab);

/// Call when apps with the IDs of removed ones may be in the profile again.
/// `tabs` is the profile's Tabs.json. A removed entry that is the same as the
/// app is dropped, and a different one gets a new ID. The places in lists stay
/// with the app in the profile.
void SeparateRemovedApps(Kneeboards&, const nlohmann::json& tabs);

/// What to add to the profile to restore a removed entry: with a new ID if a
/// different app has it, and nullopt if the same app is already there.
std::optional<nlohmann::json> GetAppToRestore(
  nlohmann::json removed,
  const nlohmann::json& tabs);

/// The removed apps that are one of these plugin tab types.
std::vector<nlohmann::json> GetRemovedPluginApps(
  const KneeboardAppsSettings&,
  const std::vector<std::string>& pluginTabTypeIDs);

/// Takes the entry out of mRemovedApps. nullopt if it isn't there.
std::optional<nlohmann::json> TakeRemovedApp(
  Kneeboards&,
  const winrt::guid& app);

/// After the app list was replaced: drops IDs that are neither available nor in
/// mRemovedApps. A list that had apps and now shows none turns cycle on, so the
/// kneeboard isn't blank.
void DropMissingApps(Kneeboards&, const Guids& available);

/// After loading a profile, whose apps may have been changed in the profile it
/// follows: drops IDs that are neither in the saved apps nor in mRemovedApps.
/// An app that fails to load is still in `savedTabs`, so it keeps its places. A
/// list that this leaves empty turns cycle on.
///
/// `ViewSettings::mDefaultTabID` can still be a deleted app: the kneeboards may
/// be the default profile's, and changing them would stop following those.
void DropDeletedApps(KneeboardAppsSettings&, const nlohmann::json& savedTabs);

std::optional<uint8_t> ClampActiveKneeboard(uint8_t current, std::size_t count);

/// The settings of the kneeboard it shows, with the pose mirrored as needed.
/// nullopt for a missing source or a cycle.
std::optional<IndependentViewVRSettings> ResolveSettings(
  const ViewSettings&,
  const std::vector<ViewSettings>&);

/// The position from `ResolveSettings`
std::optional<VRPose> ResolvePose(
  const ViewSettings&,
  const std::vector<ViewSettings>&);

/// First free "Kneeboard N"
std::string GetNewKneeboardName(const ViewsSettings&);

/// Cycle off, no apps. Without a name, it's `GetNewKneeboardName`. nullopt at
/// MaxViewCount.
std::optional<winrt::guid> AddKneeboard(Kneeboards&, std::string name = {});

/// Kneeboards mirroring it, directly or through another, keep the position they
/// had.
void DeleteKneeboard(Kneeboards&, const winrt::guid&);

/// Undoes `DeleteKneeboard`, and nothing else that changed since. `before` is
/// from just before it. Kneeboards that mirrored it do so again, unless they
/// were changed since. Apps that are gone since are dropped from it, as in
/// `DropMissingApps`. Returns false if it's there already or there's no room.
bool RestoreKneeboard(
  Kneeboards&,
  const Kneeboards& before,
  const winrt::guid&,
  const Guids& available);

/// Whether `RestoreKneeboard` has room for one more.
bool HasRoomToRestore(const Kneeboards&, const Kneeboards& before);

/// Gives a mirror its own settings, so it stays where it is.
void StopMirroring(Kneeboards&, const winrt::guid& kneeboard);

/// A profile with its own apps but no saved lists must not use its parent's
/// lists.
bool ShouldInheritKneeboardApps(
  bool hasOwnFile,
  const nlohmann::json& tabs,
  const nlohmann::json& parentTabs);

/// Whether the profile needs its own KneeboardApps.json. Otherwise it follows
/// its parent; the default profile has none, and an empty file says nothing.
bool ShouldSaveKneeboardApps(
  bool isDefaultProfile,
  const KneeboardAppsSettings&,
  const KneeboardAppsSettings& parentApps,
  const nlohmann::json& tabs,
  const nlohmann::json& parentTabs);

/// Whether applying settings switches a kneeboard to its default app.
/// `lastApplied` is nullopt for a new kneeboard. Without a reason to switch,
/// the user keeps the app they are looking at.
bool ShouldShowDefaultApp(
  const winrt::guid& defaultApp,
  const std::optional<winrt::guid>& lastApplied,
  bool shownAppStays);

OPENKNEEBOARD_DECLARE_SPARSE_JSON(KneeboardAppsSettings);

}// namespace OpenKneeboard
