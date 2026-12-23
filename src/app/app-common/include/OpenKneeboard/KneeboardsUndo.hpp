// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <OpenKneeboard/KneeboardApps.hpp>

#include <optional>
#include <vector>

namespace OpenKneeboard {

/** The changes one page made to kneeboards, newest last.
 *
 * Once anything else changes them, undoing the page's older changes would undo
 * that too, so they're dropped. Deletions stay: undoing one only adds the
 * kneeboard again.
 */
class KneeboardsUndo {
 public:
  struct Entry {
    /// From just before the change
    Kneeboards mBefore;
    /// The kneeboard that was changed, added or deleted
    winrt::guid mID;
    bool mIsDeletion {false};
    /// The kneeboards that were there and whose apps it changed: moving an app
    /// changes two
    Guids mAppLists;
  };

  explicit KneeboardsUndo(Kneeboards current = {});

  /// Call when they may have been changed by something else
  void Update(const Kneeboards& current);
  /// A change by the page. Does nothing if `before` and `after` are the same.
  void Add(
    const Kneeboards& before,
    const Kneeboards& after,
    const winrt::guid& kneeboard);

  /// False if a kneeboard can't come back because there's no room
  bool CanUndo() const;
  /// Undoes the newest change. Never brings back an app that isn't `available`
  /// or kept. nullopt if there's nothing to undo.
  std::optional<Entry> Undo(Kneeboards&, const Guids& available);

  std::optional<Entry> GetLastDeletion() const;

 private:
  Kneeboards mCurrent;
  std::vector<Entry> mEntries;
};

}// namespace OpenKneeboard
