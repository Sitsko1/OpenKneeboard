// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include "ITab.hpp"

#include <OpenKneeboard/Bookmark.hpp>

#include <shims/nlohmann/json_fwd.hpp>

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace OpenKneeboard {

/// Skips entries that can't be used. Saved as an array of
/// `{"PersistentID": "...", "Title": "..."}`.
std::vector<ITab::PersistentBookmark> ParseSavedBookmarks(
  const nlohmann::json&);

class TabBase : public virtual ITab, public virtual EventReceiver {
 public:
  TabBase() = delete;
  ~TabBase();

  virtual RuntimeID GetRuntimeID() const override final;
  virtual winrt::guid GetPersistentID() const override final;
  virtual std::string GetTitle() const override final;
  virtual void SetTitle(const std::string&) override final;

  virtual std::vector<Bookmark> GetBookmarks() const override final;
  virtual void SetBookmarks(const std::vector<Bookmark>&) override final;

  virtual void SetPersistentBookmarks(
    std::vector<PersistentBookmark> pending) override;
  virtual std::vector<PersistentBookmark> GetPersistentBookmarks()
    const override;

 protected:
  TabBase(const winrt::guid& persistentID, std::string_view title);

 private:
  const winrt::guid mPersistentID;
  const RuntimeID mRuntimeID;
  std::string mTitle;
  std::vector<Bookmark> mBookmarks;
  /// A bookmark whose page can't be found. Only the user removes a bookmark.
  struct PendingBookmark {
    /// Only for this session
    PageID mPageID;
    /// Without one, it can't be saved
    std::optional<std::string> mPersistentID;
    std::string mTitle;
  };
  std::vector<PendingBookmark> mPendingBookmarks;
  /// What the last `evSettingsChangedEvent` was about
  std::vector<PersistentBookmark> mSavedBookmarks;
  /// The persistent IDs of `mBookmarks`. A page's can't be looked up any more
  /// once the page is gone.
  std::unordered_map<PageID, std::string> mBookmarkIDs;

  std::optional<std::string> GetPersistentIDForBookmark(PageID) const;
  void RememberBookmarkIDs();
  void ApplyBookmarks(std::vector<Bookmark>);
  void OnContentChanged();
};

}// namespace OpenKneeboard
