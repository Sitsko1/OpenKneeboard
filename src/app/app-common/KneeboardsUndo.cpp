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
  mEntries.push_back({
    .mBefore = before,
    .mID = kneeboard,
    .mIsDeletion = HasView(before, kneeboard) && !HasView(after, kneeboard),
  });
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
    view->mVR = old->mVR;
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
