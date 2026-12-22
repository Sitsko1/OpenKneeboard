// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/Events.hpp>
#include <OpenKneeboard/TabBase.hpp>

#include <algorithm>
#include <unordered_set>

namespace OpenKneeboard {

static winrt::guid EnsureNonNullGuid(const winrt::guid& guid) {
  if (guid != winrt::guid {}) {
    return guid;
  }

  return random_guid();
}

// Only used if the page does not have a 'real' persistent ID
static constexpr std::string_view FirstPageFallbackBookmarkPersistentId {
  "___OKB_FIRST_PAGE___"};

TabBase::TabBase(const winrt::guid& persistentID, std::string_view title)
  : mPersistentID(EnsureNonNullGuid(persistentID)),
    mTitle(title) {
  AddEventListener(
    this->evContentChangedEvent,
    std::bind_front(&TabBase::OnContentChanged, this));
}

TabBase::~TabBase() { this->RemoveAllEventListeners(); }

ITab::RuntimeID TabBase::GetRuntimeID() const { return mRuntimeID; }

winrt::guid TabBase::GetPersistentID() const { return mPersistentID; }

std::string TabBase::GetTitle() const { return mTitle; }

void TabBase::SetTitle(const std::string& title) {
  if (title == mTitle) {
    return;
  }
  mTitle = title;
  evSettingsChangedEvent.Emit();
}

std::vector<Bookmark> TabBase::GetBookmarks() const { return mBookmarks; }

void TabBase::SetBookmarks(const std::vector<Bookmark>& bookmarks) {
  std::unordered_set<PageID> seenPages;
  for (const auto& bookmark: bookmarks) {
    if (bookmark.mTabID != mRuntimeID) {
      throw std::logic_error("Trying to set bookmark for a different tab");
    }

    if (seenPages.contains(bookmark.mPageID)) {
      throw std::logic_error("Trying to add two bookmarks for the same page");
    }
    seenPages.insert(bookmark.mPageID);
  }

  mBookmarks = bookmarks;
  this->RememberBookmarkIDs();
  evAvailableFeaturesChangedEvent.Emit();
  evBookmarksChangedEvent.Emit();
  evSettingsChangedEvent.Emit();
}

void TabBase::SetPersistentBookmarks(
  std::vector<PersistentBookmark> persistent) {
  if (this->GetPageIDs().empty()) {
    this->SetBookmarks({});
    mPendingBookmarks = std::move(persistent);
    return;
  }

  mPendingBookmarks.clear();
  // Content already loaded (e.g. folder scan completed before we were
  // called): apply immediately instead of waiting for evContentChangedEvent.
  std::vector<Bookmark> restored;
  for (auto&& [persistentID, title]: persistent) {
    if (persistentID == FirstPageFallbackBookmarkPersistentId) {
      restored.emplace_back(mRuntimeID, this->GetPageIDs().front(), title);
      continue;
    }

    const auto pageID = this->GetPageIDFromPersistentID(persistentID);
    if (pageID) {
      restored.emplace_back(mRuntimeID, *pageID, title);
    } else {
      mPendingBookmarks.emplace_back(persistentID, title);
    }
  }
  // Event listeners are not set up yet at this point, so emitting events
  // here is safe and harmless.
  this->SetBookmarks(restored);
}

std::vector<ITab::PersistentBookmark> TabBase::GetPersistentBookmarks() const {
  std::vector<PersistentBookmark> ret;
  ret.reserve(mBookmarks.size() + mPendingBookmarks.size());
  for (const auto& bookmark: mBookmarks) {
    if (auto id = this->GetPersistentIDForBookmark(bookmark.mPageID)) {
      ret.emplace_back(std::move(*id), bookmark.mTitle);
    }
  }
  ret.append_range(mPendingBookmarks);
  return ret;
}

std::optional<std::string> TabBase::GetPersistentIDForBookmark(
  const PageID page) const {
  if (auto id = this->GetPersistentIDForPage(page)) {
    return id;
  }
  const auto pages = this->GetPageIDs();
  if (!(pages.empty() || std::ranges::contains(pages, page))) {
    return std::nullopt;
  }
  // The page or its file is gone
  const auto it = mBookmarkIDs.find(page);
  if (
    it != mBookmarkIDs.end()
    && (pages.empty() || it->second != FirstPageFallbackBookmarkPersistentId)) {
    return it->second;
  }
  if (!pages.empty() && page == pages.front()) {
    return std::string {FirstPageFallbackBookmarkPersistentId};
  }
  return std::nullopt;
}

void TabBase::RememberBookmarkIDs() {
  decltype(mBookmarkIDs) ids;
  for (const auto& bookmark: mBookmarks) {
    if (auto id = this->GetPersistentIDForBookmark(bookmark.mPageID)) {
      ids.emplace(bookmark.mPageID, std::move(*id));
    }
  }
  mBookmarkIDs = std::move(ids);
}

void TabBase::OnContentChanged() {
  const auto pageIDs = this->GetPageIDs();
  if (pageIDs.empty()) {
    // Still loading, or a missing file or plugin: they come back with the pages
    mPendingBookmarks = this->GetPersistentBookmarks();
    mBookmarks.clear();
    mBookmarkIDs.clear();
    return;
  }

  std::vector<Bookmark> restored;
  for (auto bookmark: mBookmarks) {
    if (!std::ranges::contains(pageIDs, bookmark.mPageID)) {
      // Reloading a file can replace all its pages at once
      const auto id = mBookmarkIDs.find(bookmark.mPageID);
      if (
        id == mBookmarkIDs.end()
        || id->second == FirstPageFallbackBookmarkPersistentId) {
        mHiddenBookmarks.push_back(bookmark);
        continue;
      }
      const auto page = this->GetPageIDFromPersistentID(id->second);
      if (!page) {
        // A page like "[file deleted]" stands in for the missing ones
        if (
          this->IsPageHiddenByLayout(id->second)
          || std::ranges::none_of(pageIDs, [this](const auto& it) {
               return this->GetPersistentIDForPage(it).has_value();
             })) {
          mPendingBookmarks.emplace_back(id->second, bookmark.mTitle);
        }
        continue;
      }
      bookmark.mPageID = *page;
    }
    if (!std::ranges::contains(
          restored, bookmark.mPageID, &Bookmark::mPageID)) {
      restored.push_back(bookmark);
    }
  }
  bool modified = restored != mBookmarks;

  std::erase_if(mHiddenBookmarks, [&](const Bookmark& bookmark) {
    if (!std::ranges::contains(pageIDs, bookmark.mPageID)) {
      return false;
    }
    if (!std::ranges::contains(
          restored, bookmark.mPageID, &Bookmark::mPageID)) {
      restored.push_back(bookmark);
      modified = true;
    }
    return true;
  });

  for (auto it = mPendingBookmarks.begin(); it != mPendingBookmarks.end();) {
    const auto& [persistentID, title] = *it;
    const auto runtimeID =
      (persistentID == FirstPageFallbackBookmarkPersistentId)
      ? std::optional {pageIDs.front()}
      : this->GetPageIDFromPersistentID(persistentID);
    if (!runtimeID) {
      ++it;
      continue;
    }

    if (std::ranges::contains(restored, *runtimeID, &Bookmark::mPageID)) {
      it = mPendingBookmarks.erase(it);
      continue;
    }

    modified = true;
    restored.emplace_back(mRuntimeID, *runtimeID, title);
    it = mPendingBookmarks.erase(it);
  }

  if (modified) {
    this->SetBookmarks(restored);
  } else {
    // An edited file changes its pages' persistent IDs
    this->RememberBookmarkIDs();
  }
}

}// namespace OpenKneeboard
