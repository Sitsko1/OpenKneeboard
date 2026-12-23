// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/KneeboardApps.hpp>

#include <OpenKneeboard/config.hpp>
#include <OpenKneeboard/json.hpp>
#include <OpenKneeboard/utf8.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <stdexcept>

namespace OpenKneeboard {

OPENKNEEBOARD_DEFINE_SPARSE_JSON(KneeboardAppList, mID, mCycleAllApps, mApps)
OPENKNEEBOARD_DEFINE_SPARSE_JSON(
  KneeboardAppsSettings,
  mKneeboards,
  mRemovedApps)

namespace {
constexpr std::string_view AppPrefix {"app:"};
constexpr std::string_view KneeboardPrefix {"kneeboard:"};

/// The kneeboard's entry, added if it doesn't have one.
KneeboardAppList& MutableAppList(Kneeboards& k, const winrt::guid& id) {
  auto& lists = k.mApps.mKneeboards;
  const auto it = std::ranges::find(lists, id, &KneeboardAppList::mID);
  if (it != lists.end()) {
    return *it;
  }
  return lists.emplace_back(KneeboardAppList {.mID = id});
}

/// The entry in `tabs` with this ID. Null if there is none.
const nlohmann::json* FindSavedApp(
  const nlohmann::json& tabs,
  const winrt::guid& id) {
  if (id == winrt::guid {}) {
    return nullptr;
  }
  for (const auto& tab: tabs) {
    if (GetSavedAppID(tab) == id) {
      return &tab;
    }
  }
  return nullptr;
}

void SetNewID(nlohmann::json& tab) {
  tab["ID"] = winrt::to_string(winrt::to_hstring(random_guid()));
}

/// The default position, its mirror, then more of both further out and higher,
/// facing the eyes.
std::vector<VRPose> GetNewKneeboardSlots() {
  std::vector<VRPose> ret;
  float z = -0.4f;
  for (const auto y: {-0.7f, -0.4f, -0.1f, 0.2f}) {
    for (const auto x: {0.15f, -0.15f, 0.50f, -0.50f}) {
      ret.push_back({
        .mX = x,
        .mEyeY = y,
        .mZ = z,
        .mRX = std::atan2(y, std::hypot(x, z)),
        .mRY = -std::atan2(x, -z),
        .mRZ = 0,
      });
    }
    z -= 0.1f;
  }
  ret[0] = {};
  ret[1] = VRPose {}.GetHorizontalMirror();
  return ret;
}
}// namespace

winrt::guid GetSavedAppID(const nlohmann::json& tab) {
  if (!(tab.is_object() && tab.contains("ID") && tab.at("ID").is_string())) {
    return {};
  }
  try {
    return winrt::guid {tab.at("ID").get<std::string>()};
  } catch (const std::invalid_argument&) {
    return {};
  }
}

std::string GetSavedAppTitle(const nlohmann::json& tab) {
  if (tab.is_object() && tab.contains("Title") && tab.at("Title").is_string()) {
    if (auto title = tab.at("Title").get<std::string>(); !title.empty()) {
      return title;
    }
  }
  return _("Untitled");
}

KneeboardAppList GetAppList(
  const KneeboardAppsSettings& apps,
  const winrt::guid& kneeboard) {
  const auto it =
    std::ranges::find(apps.mKneeboards, kneeboard, &KneeboardAppList::mID);
  if (it != apps.mKneeboards.end()) {
    return *it;
  }
  return {.mID = kneeboard};
}

Guids ResolveKneeboardApps(
  const KneeboardAppList& list,
  const Guids& available) {
  Guids ret;
  const auto add = [&](const winrt::guid& id) {
    if (
      std::ranges::contains(available, id) && !std::ranges::contains(ret, id)) {
      ret.push_back(id);
    }
  };
  std::ranges::for_each(list.mApps, add);
  if (list.mCycleAllApps) {
    std::ranges::for_each(available, add);
  }
  return ret;
}

std::set<winrt::guid> GetAppsOnKneeboards(
  const Kneeboards& k,
  const Guids& available) {
  std::set<winrt::guid> ret;
  for (const auto& view: k.mViews.mViews) {
    ret.insert_range(
      ResolveKneeboardApps(GetAppList(k.mApps, view.mGuid), available));
  }
  return ret;
}

void SetCycleAllApps(
  Kneeboards& k,
  const winrt::guid& kneeboard,
  const bool cycle,
  const Guids& available) {
  auto& list = MutableAppList(k, kneeboard);
  const auto shown = [&](const winrt::guid& id) {
    return std::ranges::contains(available, id);
  };
  if (list.mCycleAllApps && !cycle && std::ranges::none_of(list.mApps, shown)) {
    // After the existing entries, so a restored app returns to its place
    list.mApps.append_range(available);
  }
  list.mCycleAllApps = cycle;
}

void PlaceApp(
  Kneeboards& k,
  const winrt::guid& appRef,
  const std::optional<winrt::guid> from,
  const winrt::guid& toRef,
  const std::size_t index) {
  // Copies: the arguments may live in the lists being edited
  const auto app = appRef;
  const auto to = toRef;
  if (from) {
    std::erase(MutableAppList(k, *from).mApps, app);
  }
  auto& apps = MutableAppList(k, to).mApps;
  std::erase(apps, app);
  apps.insert(apps.begin() + std::min(index, apps.size()), app);
}

bool PlaceAppBefore(
  Kneeboards& k,
  const winrt::guid& app,
  const std::optional<winrt::guid> from,
  const winrt::guid& to,
  const std::optional<winrt::guid> before,
  const Guids& available) {
  const auto exists = [&](const winrt::guid& id) {
    return std::ranges::contains(k.mViews.mViews, id, &ViewSettings::mGuid);
  };
  if (
    !std::ranges::contains(available, app) || !exists(to)
    || (from
        && !(exists(*from)
             && std::ranges::contains(GetAppList(k.mApps, *from).mApps, app)))) {
    return false;
  }
  const auto apps = GetAppList(k.mApps, to).mApps;
  const auto end = before ? std::ranges::find(apps, *before) : apps.end();
  // `PlaceApp` counts without the app itself
  const auto index = std::ranges::count_if(
    apps.begin(), end, [&](const auto& id) { return id != app; });
  PlaceApp(k, app, from, to, static_cast<std::size_t>(index));
  return true;
}

bool StepApp(
  Kneeboards& k,
  const winrt::guid& kneeboard,
  const winrt::guid& app,
  const bool up,
  const Guids& available) {
  auto list = GetAppList(k.mApps, kneeboard);
  list.mCycleAllApps = false;
  const auto shown = ResolveKneeboardApps(list, available);
  const auto from = std::ranges::find(shown, app) - shown.begin();
  const auto count = std::ssize(shown);
  if (from == count || from == (up ? 0 : count - 1)) {
    return false;
  }
  const auto next = up ? from - 1 : from + 2;
  return PlaceAppBefore(
    k,
    app,
    kneeboard,
    kneeboard,
    next < count ? std::optional {shown.at(next)} : std::nullopt,
    available);
}

std::optional<winrt::guid> FindAppOnNoKneeboard(
  const Kneeboards& k,
  const Guids& apps,
  const Guids& available) {
  const auto shown = GetAppsOnKneeboards(k, available);
  const auto it = std::ranges::find_if(apps, [&](const auto& app) {
    return std::ranges::contains(available, app) && !shown.contains(app);
  });
  return it == apps.end() ? std::nullopt : std::optional {*it};
}

std::string AssignAppsTarget::ToString() const {
  if (mApp) {
    return std::format(
      "{}{}", AppPrefix, winrt::to_string(winrt::to_hstring(*mApp)));
  }
  if (mKneeboard) {
    return std::format(
      "{}{}",
      KneeboardPrefix,
      winrt::to_string(winrt::to_hstring(*mKneeboard)));
  }
  return {};
}

AssignAppsTarget AssignAppsTarget::Parse(const std::string_view text) {
  const auto getID =
    [text](const std::string_view prefix) -> std::optional<winrt::guid> {
    if (!text.starts_with(prefix)) {
      return std::nullopt;
    }
    auto id = text.substr(prefix.size());
    if (id.starts_with('{') && id.ends_with('}')) {
      id = id.substr(1, id.size() - 2);
    }
    try {
      return winrt::guid {id};
    } catch (const std::invalid_argument&) {
      return std::nullopt;
    }
  };
  return {.mApp = getID(AppPrefix), .mKneeboard = getID(KneeboardPrefix)};
}

void ReorderApps(
  Kneeboards& k,
  const winrt::guid& kneeboard,
  const Guids& order) {
  auto& apps = MutableAppList(k, kneeboard).mApps;
  // A hand-edited list can have duplicates
  Guids unique;
  for (const auto& id: apps) {
    if (!std::ranges::contains(unique, id)) {
      unique.push_back(id);
    }
  }
  apps = unique;

  auto next = order.begin();
  for (auto& it: apps) {
    if (!std::ranges::contains(order, it)) {
      continue;
    }
    next = std::find_if(next, order.end(), [&](const auto& id) {
      return std::ranges::contains(unique, id);
    });
    it = *next++;
  }
}

void TakeAppOff(
  Kneeboards& k,
  const winrt::guid& kneeboard,
  const winrt::guid& appRef) {
  // A copy: the argument may live in the list being edited
  const auto app = appRef;
  std::erase(MutableAppList(k, kneeboard).mApps, app);
}

void TakeAllAppsOff(Kneeboards& k, const winrt::guid& kneeboard) {
  MutableAppList(k, kneeboard).mApps.clear();
}

void RemoveAppFromKneeboards(Kneeboards& k, const winrt::guid& appRef) {
  // A copy: the argument may live in the data being edited
  const auto app = appRef;
  for (auto& list: k.mApps.mKneeboards) {
    std::erase(list.mApps, app);
  }
  for (auto& view: k.mViews.mViews) {
    if (view.mDefaultTabID == app) {
      view.mDefaultTabID = {};
    }
  }
  TakeRemovedApp(k, app);
}

void KeepRemovedApp(Kneeboards& k, nlohmann::json tab) {
  auto& removed = k.mApps.mRemovedApps;
  if (std::ranges::contains(removed, tab)) {
    return;
  }
  // The new one keeps the ID: it's the one that has the places in lists
  const auto id = GetSavedAppID(tab);
  for (auto& it: removed) {
    if (id != winrt::guid {} && GetSavedAppID(it) == id) {
      SetNewID(it);
    }
  }
  removed.push_back(std::move(tab));
}

void SeparateRemovedApps(Kneeboards& k, const nlohmann::json& tabs) {
  auto& removed = k.mApps.mRemovedApps;
  std::erase_if(removed, [&](const auto& it) {
    const auto app = FindSavedApp(tabs, GetSavedAppID(it));
    return app && *app == it;
  });
  for (auto& it: removed) {
    if (FindSavedApp(tabs, GetSavedAppID(it))) {
      SetNewID(it);
    }
  }
}

std::optional<nlohmann::json> GetAppToRestore(
  nlohmann::json removed,
  const nlohmann::json& tabs) {
  if (const auto app = FindSavedApp(tabs, GetSavedAppID(removed))) {
    if (*app == removed) {
      return std::nullopt;
    }
    SetNewID(removed);
  }
  return removed;
}

std::vector<nlohmann::json> GetRemovedPluginApps(
  const KneeboardAppsSettings& apps,
  const std::vector<std::string>& pluginTabTypeIDs) {
  std::vector<nlohmann::json> ret;
  for (const auto& tab: apps.mRemovedApps) {
    if (GetSavedAppID(tab) == winrt::guid {} || !tab.contains("Settings")) {
      continue;
    }
    const auto& settings = tab.at("Settings");
    if (!(settings.is_object() && settings.contains("PluginTabTypeID"))) {
      continue;
    }
    if (std::ranges::any_of(pluginTabTypeIDs, [&](const auto& id) {
          return settings.at("PluginTabTypeID") == id;
        })) {
      ret.push_back(tab);
    }
  }
  return ret;
}

std::optional<nlohmann::json> TakeRemovedApp(
  Kneeboards& k,
  const winrt::guid& app) {
  auto& removed = k.mApps.mRemovedApps;
  const auto it = std::ranges::find(removed, app, &GetSavedAppID);
  if (it == removed.end()) {
    return std::nullopt;
  }
  auto ret = std::move(*it);
  removed.erase(it);
  return ret;
}

void DropMissingApps(Kneeboards& k, const Guids& available) {
  const auto missing = [&](const winrt::guid& id) {
    return !(
      std::ranges::contains(available, id)
      || std::ranges::contains(k.mApps.mRemovedApps, id, &GetSavedAppID));
  };
  for (auto& list: k.mApps.mKneeboards) {
    if (list.mApps.empty()) {
      continue;
    }
    std::erase_if(list.mApps, missing);
    if (std::ranges::none_of(list.mApps, [&](const auto& id) {
          return std::ranges::contains(available, id);
        })) {
      list.mCycleAllApps = true;
    }
  }
  for (auto& view: k.mViews.mViews) {
    if (missing(view.mDefaultTabID)) {
      view.mDefaultTabID = {};
    }
  }
}

void DropDeletedApps(
  KneeboardAppsSettings& apps,
  const nlohmann::json& savedTabs) {
  if (!savedTabs.is_array()) {
    return;
  }
  const auto& removed = apps.mRemovedApps;
  if (std::ranges::contains(savedTabs, winrt::guid {}, &GetSavedAppID)) {
    // It could be any of the missing ones
    return;
  }
  const auto isDeleted = [&](const winrt::guid& id) {
    return !(
      std::ranges::contains(savedTabs, id, &GetSavedAppID)
      || std::ranges::contains(removed, id, &GetSavedAppID));
  };
  for (auto& list: apps.mKneeboards) {
    if (std::erase_if(list.mApps, isDeleted) && list.mApps.empty()) {
      list.mCycleAllApps = true;
    }
  }
}

std::optional<uint8_t> ClampActiveKneeboard(
  const uint8_t current,
  const std::size_t count) {
  if (count == 0) {
    return std::nullopt;
  }
  return static_cast<uint8_t>(std::min<std::size_t>(current, count - 1));
}

std::optional<IndependentViewVRSettings> ResolveSettings(
  const ViewSettings& view,
  const std::vector<ViewSettings>& views) {
  auto it = &view;
  bool mirrored = false;
  // A chain longer than the list is a cycle
  for (std::size_t i = 0; i <= views.size(); ++i) {
    switch (it->mVR.GetType()) {
      case ViewVRSettings::Type::Independent: {
        auto ret = it->mVR.GetIndependentSettings();
        if (mirrored) {
          ret.mPose = ret.mPose.GetHorizontalMirror();
        }
        return ret;
      }
      case ViewVRSettings::Type::HorizontalMirror: {
        const auto source = std::ranges::find(
          views, it->mVR.GetMirrorOfGUID(), &ViewSettings::mGuid);
        if (source == views.end()) {
          return std::nullopt;
        }
        it = &*source;
        mirrored = !mirrored;
        break;
      }
      default:
        return std::nullopt;
    }
  }
  return std::nullopt;
}

std::optional<VRPose> ResolvePose(
  const ViewSettings& view,
  const std::vector<ViewSettings>& views) {
  return ResolveSettings(view, views).transform([](const auto& it) {
    return it.mPose;
  });
}

std::string GetNewKneeboardName(const ViewsSettings& settings) {
  std::string name;
  for (int i = 1; name.empty()
       || std::ranges::contains(settings.mViews, name, &ViewSettings::mName);
       ++i) {
    name = std::format(_("Kneeboard {}"), i);
  }
  return name;
}

std::optional<winrt::guid> AddKneeboard(Kneeboards& k, std::string name) {
  auto& views = k.mViews.mViews;
  if (views.size() >= MaxViewCount) {
    return std::nullopt;
  }

  const auto isFree = [&](const VRPose& slot) {
    return std::ranges::none_of(views, [&](const auto& view) {
      const auto p = ResolvePose(view, views);
      return p
        && std::hypot(p->mX - slot.mX, p->mEyeY - slot.mEyeY, p->mZ - slot.mZ)
        < 0.10f;
    });
  };
  // There are 16 slots, far enough apart that each kneeboard blocks at most
  // one, so one is always free
  const auto slots = GetNewKneeboardSlots();
  const auto pose = *std::ranges::find_if(slots, isFree);

  const ViewSettings view {
    .mName = name.empty() ? GetNewKneeboardName(k.mViews) : std::move(name),
    .mVR = ViewVRSettings::Independent({.mPose = pose}),
  };
  views.push_back(view);
  MutableAppList(k, view.mGuid).mCycleAllApps = false;
  return view.mGuid;
}

void DeleteKneeboard(Kneeboards& k, const winrt::guid& idRef) {
  // A copy: the argument may be the ID of the kneeboard being erased
  const auto id = idRef;
  auto& views = k.mViews.mViews;
  // Resolve against the old list: changing one mirror can change what another
  // resolves to
  const auto before = views;
  for (std::size_t i = 0; i < views.size(); ++i) {
    auto& vr = views[i].mVR;
    if (
      views[i].mGuid == id
      || vr.GetType() != ViewVRSettings::Type::HorizontalMirror
      || vr.GetMirrorOfGUID() != id) {
      continue;
    }
    vr.SetIndependentSettings(ResolveSettings(before[i], before)
                                .value_or(IndependentViewVRSettings {}));
  }
  std::erase_if(views, [&](const auto& it) { return it.mGuid == id; });
  std::erase_if(
    k.mApps.mKneeboards, [&](const auto& it) { return it.mID == id; });
}

bool HasRoomToRestore(const Kneeboards& k, const Kneeboards& before) {
  return k.mViews.mViews.size()
    < std::max<std::size_t>(MaxViewCount, before.mViews.mViews.size());
}

bool RestoreKneeboard(
  Kneeboards& k,
  const Kneeboards& before,
  const winrt::guid& id,
  const Guids& available) {
  auto& views = k.mViews.mViews;
  const auto& oldViews = before.mViews.mViews;
  const auto deleted = std::ranges::find(oldViews, id, &ViewSettings::mGuid);
  if (
    deleted == oldViews.end() || !HasRoomToRestore(k, before)
    || std::ranges::contains(views, id, &ViewSettings::mGuid)) {
    return false;
  }

  auto after = before;
  DeleteKneeboard(after, id);
  using Type = ViewVRSettings::Type;
  for (auto& view: views) {
    const auto old =
      std::ranges::find(oldViews, view.mGuid, &ViewSettings::mGuid);
    const auto changed =
      std::ranges::find(after.mViews.mViews, view.mGuid, &ViewSettings::mGuid);
    if (
      old != oldViews.end() && old->mVR.GetType() == Type::HorizontalMirror
      && old->mVR.GetMirrorOfGUID() == id
      && view.mVR.GetType() == Type::Independent
      && view.mVR.GetIndependentSettings()
        == changed->mVR.GetIndependentSettings()) {
      view.mVR.SetHorizontalMirrorOf(id);
    }
  }

  const auto index = static_cast<std::size_t>(deleted - oldViews.begin());
  const auto& oldLists = before.mApps.mKneeboards;
  const auto list = std::ranges::find(oldLists, id, &KneeboardAppList::mID);

  // On its own, so the other kneeboards stay as they are
  Kneeboards restored;
  restored.mViews.mViews = {*deleted};
  restored.mApps.mRemovedApps = k.mApps.mRemovedApps;
  if (list != oldLists.end()) {
    restored.mApps.mKneeboards = {*list};
  }
  DropMissingApps(restored, available);

  views.insert(
    views.begin() + std::min(index, views.size()),
    restored.mViews.mViews.front());
  for (const auto& it: restored.mApps.mKneeboards) {
    MutableAppList(k, id) = it;
  }
  return true;
}

void StopMirroring(Kneeboards& k, const winrt::guid& kneeboard) {
  auto& views = k.mViews.mViews;
  const auto it = std::ranges::find(views, kneeboard, &ViewSettings::mGuid);
  if (it == views.end()) {
    return;
  }
  it->mVR.SetIndependentSettings(
    ResolveSettings(*it, views).value_or(IndependentViewVRSettings {}));
}

bool ShouldInheritKneeboardApps(
  const bool hasOwnFile,
  const nlohmann::json& tabs,
  const nlohmann::json& parentTabs) {
  return !hasOwnFile && tabs == parentTabs;
}

bool ShouldSaveKneeboardApps(
  const bool isDefaultProfile,
  const KneeboardAppsSettings& apps,
  const KneeboardAppsSettings& parentApps,
  const nlohmann::json& tabs,
  const nlohmann::json& parentTabs) {
  if (isDefaultProfile) {
    return apps != KneeboardAppsSettings {};
  }
  return tabs != parentTabs || apps != parentApps;
}

bool ShouldShowDefaultApp(
  const winrt::guid& defaultApp,
  const std::optional<winrt::guid>& lastApplied,
  const bool shownAppStays) {
  return defaultApp != winrt::guid {}
  && (!shownAppStays || defaultApp != lastApplied);
}

}// namespace OpenKneeboard
