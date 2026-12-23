// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/KneeboardsUndo.hpp>

#include <algorithm>
#include <ranges>
#include <utility>

namespace OpenKneeboard {

namespace {
auto FindView(auto& k, const winrt::guid& id) {
  return std::ranges::find(k.mViews.mViews, id, &ViewSettings::mGuid);
}
bool HasView(const Kneeboards& k, const winrt::guid& id) {
  return FindView(k, id) != k.mViews.mViews.end();
}

/// Without the apps that are gone since
void RestoreAppList(
  Kneeboards& k,
  const Kneeboards& before,
  const winrt::guid& kneeboard,
  const Guids& available) {
  auto& lists = k.mApps.mKneeboards;
  const auto& oldLists = before.mApps.mKneeboards;
  const auto old =
    std::ranges::find(oldLists, kneeboard, &KneeboardAppList::mID);
  if (old == oldLists.end()) {
    std::erase_if(lists, [&](const auto& it) { return it.mID == kneeboard; });
    return;
  }
  auto restored = *old;
  // Deleting an app takes it off every list, but a list can have apps that
  // weren't there to begin with
  std::erase_if(restored.mApps, [&](const winrt::guid& app) {
    return !(
      std::ranges::contains(available, app)
      || std::ranges::contains(k.mApps.mRemovedApps, app, &GetSavedAppID)
      || std::ranges::any_of(lists, [&](const auto& it) {
           return std::ranges::contains(it.mApps, app);
         }));
  });
  const auto it = std::ranges::find(lists, kneeboard, &KneeboardAppList::mID);
  if (it == lists.end()) {
    lists.push_back(restored);
  } else {
    *it = restored;
  }
}
}// namespace

KneeboardsUndo::KneeboardsUndo(Kneeboards current)
  : mCurrent(std::move(current)) {}

void KneeboardsUndo::Update(const Kneeboards& current) {
  if (current == mCurrent) {
    return;
  }
  mCurrent = current;
  std::erase_if(mEntries, [&](const Entry& entry) {
    return !entry.mIsDeletion || HasView(current, entry.mID);
  });
}

void KneeboardsUndo::Add(
  const Kneeboards& before,
  const Kneeboards& after,
  const winrt::guid& kneeboard) {
  this->Update(before);
  if (before == after) {
    return;
  }
  mCurrent = after;
  Entry entry {
    .mBefore = before,
    .mID = kneeboard,
    .mIsDeletion = HasView(before, kneeboard) && !HasView(after, kneeboard),
  };
  for (const auto& view: before.mViews.mViews) {
    if (
      HasView(after, view.mGuid)
      && GetAppList(before.mApps, view.mGuid)
        != GetAppList(after.mApps, view.mGuid)) {
      entry.mAppLists.push_back(view.mGuid);
    }
  }
  mEntries.push_back(std::move(entry));
}

bool KneeboardsUndo::CanUndo() const {
  return !mEntries.empty()
    && (!mEntries.back().mIsDeletion
        || HasRoomToRestore(mCurrent, mEntries.back().mBefore));
}

std::optional<KneeboardsUndo::Entry> KneeboardsUndo::Undo(
  Kneeboards& k,
  const Guids& available) {
  this->Update(k);
  if (!this->CanUndo()) {
    return std::nullopt;
  }
  auto entry = std::move(mEntries.back());
  mEntries.pop_back();

  // Only what the page changes, not all of `mBefore`: that can have apps that
  // were deleted since
  const auto old = FindView(entry.mBefore, entry.mID);
  if (old == entry.mBefore.mViews.mViews.end()) {
    DeleteKneeboard(k, entry.mID);
  } else if (
    const auto view = FindView(k, entry.mID); view != k.mViews.mViews.end()) {
    view->mName = old->mName;
    view->mVR = old->mVR;
    if (
      old->mDefaultTabID == winrt::guid {}
      || std::ranges::contains(available, old->mDefaultTabID)) {
      view->mDefaultTabID = old->mDefaultTabID;
    }
    for (const auto& id: entry.mAppLists) {
      RestoreAppList(k, entry.mBefore, id, available);
    }
  } else {
    RestoreKneeboard(k, entry.mBefore, entry.mID, available);
  }
  mCurrent = k;
  return entry;
}

std::optional<KneeboardsUndo::Entry> KneeboardsUndo::GetLastDeletion() const {
  for (const auto& entry: mEntries | std::views::reverse) {
    if (entry.mIsDeletion) {
      return entry;
    }
  }
  return std::nullopt;
}

}// namespace OpenKneeboard
