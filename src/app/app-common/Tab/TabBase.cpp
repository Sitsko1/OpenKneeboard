// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/Events.hpp>
#include <OpenKneeboard/TabBase.hpp>

#include <OpenKneeboard/dprint.hpp>

#include <shims/nlohmann/json.hpp>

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

std::vector<ITab::PersistentBookmark> ParseSavedBookmarks(
  const nlohmann::json& saved) {
  std::vector<ITab::PersistentBookmark> ret;
  if (!saved.is_array()) {
    return ret;
  }
  const auto isText = [](const nlohmann::json& entry, const char* key) {
    return entry.is_object() && entry.contains(key)
      && entry.at(key).is_string();
  };
  for (const auto& entry: saved) {
    if (!(isText(entry, "PersistentID") && isText(entry, "Title"))) {
      dprint.Warning("Skipping a damaged bookmark");
      continue;
    }
    ret.push_back({
      entry.at("PersistentID").get<std::string>(),
      entry.at("Title").get<std::string>(),
    });
  }
  return ret;
}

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

  // These were added or removed by the user: what was kept for their pages is
  // out of date
  const auto forgetChanged = [this](const auto& from, const auto& other) {
    for (const auto& bookmark: from) {
      if (std::ranges::contains(other, bookmark.mPageID, &Bookmark::mPageID)) {
        continue;
      }
      const auto id = this->GetPersistentIDForBookmark(bookmark.mPageID);
      std::erase_if(mPendingBookmarks, [&](const PendingBookmark& it) {
        return it.mPageID == bookmark.mPageID || (id && it.mPersistentID == id);
      });
    }
  };
  forgetChanged(mBookmarks, bookmarks);
  forgetChanged(bookmarks, mBookmarks);

  this->ApplyBookmarks(bookmarks);
  mSavedBookmarks = this->GetPersistentBookmarks();
  evSettingsChangedEvent.Emit();
}

void TabBase::ApplyBookmarks(std::vector<Bookmark> bookmarks) {
  mBookmarks = std::move(bookmarks);
  this->RememberBookmarkIDs();
  evAvailableFeaturesChangedEvent.Emit();
  evBookmarksChangedEvent.Emit();
}

void TabBase::SetPersistentBookmarks(
  std::vector<PersistentBookmark> persistent) {
  mBookmarks.clear();
  mBookmarkIDs.clear();
  mPendingBookmarks.clear();
  for (const auto& [persistentID, title]: persistent) {
    mPendingBookmarks.push_back({PageID {}, persistentID, title});
  }
  // Loading alone is no reason to save
  mSavedBookmarks = std::move(persistent);
  // Restores what it can, e.g. if a folder scan completed before we were called
  this->OnContentChanged();
}

std::vector<ITab::PersistentBookmark> TabBase::GetPersistentBookmarks() const {
  std::vector<PersistentBookmark> ret;
  ret.reserve(mBookmarks.size() + mPendingBookmarks.size());
  for (const auto& bookmark: mBookmarks) {
    if (auto id = this->GetPersistentIDForBookmark(bookmark.mPageID)) {
      ret.emplace_back(std::move(*id), bookmark.mTitle);
    }
  }
  for (const auto& bookmark: mPendingBookmarks) {
    if (bookmark.mPersistentID) {
      ret.emplace_back(*bookmark.mPersistentID, bookmark.mTitle);
    }
  }
  return ret;
}

std::optional<std::string> TabBase::GetPersistentIDForBookmark(
  const PageID page) const {
  if (auto id = this->GetPersistentIDForPage(page)) {
    return id;
  }
  const auto pages = this->GetPageIDs();
  // The page or its file is gone, maybe only for a moment, e.g. a reload that
  // nothing was told about
  const auto it = mBookmarkIDs.find(page);
  if (
    it != mBookmarkIDs.end()
    && (!std::ranges::contains(pages, page) || it->second != FirstPageFallbackBookmarkPersistentId)) {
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

  // Pages can be gone for now: a missing file or plugin, cleared or reloading
  // content, or a text size with fewer pages
  std::vector<Bookmark> restored;
  for (const auto& bookmark: mBookmarks) {
    if (std::ranges::contains(pageIDs, bookmark.mPageID)) {
      restored.push_back(bookmark);
      continue;
    }
    const auto id = mBookmarkIDs.find(bookmark.mPageID);
    mPendingBookmarks.push_back({
      bookmark.mPageID,
      id == mBookmarkIDs.end() ? std::nullopt : std::optional {id->second},
      bookmark.mTitle,
    });
  }

  std::erase_if(mPendingBookmarks, [&](const PendingBookmark& pending) {
    if (pageIDs.empty()) {
      return false;
    }
    const auto& [pageID, persistentID, title] = pending;
    std::optional<PageID> page;
    if (std::ranges::contains(pageIDs, pageID)) {
      page = pageID;
    } else if (persistentID == FirstPageFallbackBookmarkPersistentId) {
      page = pageIDs.front();
    } else if (persistentID) {
      page = this->GetPageIDFromPersistentID(*persistentID);
    }
    if (!page) {
      return false;
    }
    if (!std::ranges::contains(restored, *page, &Bookmark::mPageID)) {
      restored.push_back({mRuntimeID, *page, title});
    }
    return true;
  });

  std::ranges::stable_sort(restored, {}, [&](const Bookmark& bookmark) {
    return std::ranges::find(pageIDs, bookmark.mPageID) - pageIDs.begin();
  });

  if (restored != mBookmarks) {
    this->ApplyBookmarks(std::move(restored));
  } else {
    // An edited file changes its pages' persistent IDs
    this->RememberBookmarkIDs();
  }

  // Not on every change: a profile being switched away from loses its pages
  // too, and that must not be saved
  auto saved = this->GetPersistentBookmarks();
  const auto same = [](const auto& a, const auto& b) {
    return a.mPersistentID == b.mPersistentID && a.mTitle == b.mTitle;
  };
  if (!std::ranges::is_permutation(saved, mSavedBookmarks, same)) {
    mSavedBookmarks = std::move(saved);
    evSettingsChangedEvent.Emit();
  }
}

}// namespace OpenKneeboard
