// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include "ITab.hpp"

#include <OpenKneeboard/Bookmark.hpp>

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace OpenKneeboard {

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
  std::vector<PersistentBookmark> mPendingBookmarks;
  /// Without a persistent ID, but their page may come back
  std::vector<Bookmark> mHiddenBookmarks;
  /// The persistent IDs of `mBookmarks`. A page's can't be looked up any more
  /// once the page is gone.
  std::unordered_map<PageID, std::string> mBookmarkIDs;

  std::optional<std::string> GetPersistentIDForBookmark(PageID) const;
  void RememberBookmarkIDs();
  void OnContentChanged();
};

}// namespace OpenKneeboard
