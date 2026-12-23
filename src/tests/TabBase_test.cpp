// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/TabBase.hpp>

#include <shims/nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <ranges>

using namespace OpenKneeboard;

namespace {
/// Its persistent page IDs are the texts in `mPages`; an empty one is for a
/// page without a persistent ID.
class FakeTab final : public TabBase {
 public:
  FakeTab() : TabBase({}, "Fake") {
    AddEventListener(evSettingsChangedEvent, [this] { ++mSaves; });
  }
  ~FakeTab() { RemoveAllEventListeners(); }

  int mSaves = 0;

  std::vector<std::pair<PageID, std::string>> mPages;

  void SetPages(std::vector<std::string> pages) {
    mPages.clear();
    for (auto& it: pages) {
      mPages.emplace_back(PageID {}, std::move(it));
    }
    evContentChangedEvent.Emit();
  }

  void Bookmark(std::size_t page, std::string title) {
    auto bookmarks = GetBookmarks();
    bookmarks.push_back({GetRuntimeID(), mPages.at(page).first, title});
    SetBookmarks(bookmarks);
  }

  /// "persistent ID=title"
  std::vector<std::string> Saved() const {
    return GetPersistentBookmarks() | std::views::transform([](const auto& it) {
             return it.mPersistentID + "=" + it.mTitle;
           })
      | std::ranges::to<std::vector>();
  }
  /// "page index=title"
  std::vector<std::string> Shown() const {
    std::vector<std::string> ret;
    for (const auto& it: GetBookmarks()) {
      const auto page = std::ranges::find(
        mPages, it.mPageID, &std::pair<PageID, std::string>::first);
      ret.push_back(std::to_string(page - mPages.begin()) + "=" + it.mTitle);
    }
    return ret;
  }

  PageIndex GetPageCount() const override {
    return static_cast<PageIndex>(mPages.size());
  }
  std::vector<PageID> GetPageIDs() const override {
    return mPages | std::views::keys | std::ranges::to<std::vector>();
  }
  std::optional<PreferredSize> GetPreferredSize(PageID) override {
    return std::nullopt;
  }
  task<void> RenderPage(RenderContext, PageID, PixelRect) override {
    co_return;
  }
  std::optional<std::string> GetPersistentIDForPage(PageID id) const override {
    for (const auto& [page, persistent]: mPages) {
      if (page == id && !persistent.empty()) {
        return persistent;
      }
    }
    return std::nullopt;
  }
  std::optional<PageID> GetPageIDFromPersistentID(
    std::string_view id) const override {
    for (const auto& [page, persistent]: mPages) {
      if (persistent == id) {
        return page;
      }
    }
    return std::nullopt;
  }
  std::string GetGlyph() const override { return {}; }
  task<void> Reload() override { co_return; }
};

using Texts = std::vector<std::string>;
}// namespace

TEST(TabBase, BookmarksSurviveATimeWithoutPages) {
  FakeTab tab;
  tab.SetPages({"a", "b", "c"});
  tab.Bookmark(0, "first");
  tab.Bookmark(2, "last");
  const Texts saved {"a=first", "c=last"};
  EXPECT_EQ(tab.Saved(), saved);

  // The pages are gone, but nobody was told yet
  const auto pages = std::exchange(tab.mPages, {});
  EXPECT_EQ(tab.Saved(), saved);

  tab.SetPages({});
  EXPECT_EQ(tab.Shown(), Texts {});
  EXPECT_EQ(tab.Saved(), saved);
  tab.SetPages({});
  EXPECT_EQ(tab.Saved(), saved);

  tab.SetPages({"a", "b", "c"});
  EXPECT_EQ(tab.Shown(), (Texts {"0=first", "2=last"}));
  EXPECT_EQ(tab.Saved(), saved);
}

TEST(TabBase, FirstPageBookmarkWithoutAPersistentIDComesBack) {
  FakeTab tab;
  tab.SetPages({"", ""});
  tab.Bookmark(0, "first");
  const auto saved = tab.Saved();
  ASSERT_EQ(saved.size(), 1);

  tab.SetPages({});
  EXPECT_EQ(tab.Saved(), saved);
  tab.SetPages({"", ""});
  EXPECT_EQ(tab.Shown(), (Texts {"0=first"}));
  EXPECT_EQ(tab.Saved(), saved);
}

TEST(TabBase, ClearedBookmarksStayCleared) {
  FakeTab tab;
  tab.SetPages({"a", "b"});
  tab.Bookmark(1, "x");
  tab.SetBookmarks({});
  EXPECT_EQ(tab.Saved(), Texts {});
  tab.SetPages({});
  EXPECT_EQ(tab.Saved(), Texts {});
  tab.SetPages({"a", "b"});
  EXPECT_EQ(tab.Shown(), Texts {});
}

TEST(TabBase, UsesTheCurrentPersistentID) {
  FakeTab tab;
  tab.SetPages({"a", "b"});
  tab.Bookmark(1, "x");
  // The file was edited, and its pages kept their IDs
  tab.mPages[1].second = "b2";
  tab.evContentChangedEvent.Emit();
  EXPECT_EQ(tab.Saved(), (Texts {"b2=x"}));
  tab.SetPages({});
  EXPECT_EQ(tab.Saved(), (Texts {"b2=x"}));
}

TEST(TabBase, BookmarkOfAFileThatLeftAFolderComesBackWithIt) {
  FakeTab tab;
  tab.SetPages({"a", "b"});
  tab.Bookmark(1, "x");

  tab.mPages.pop_back();
  tab.evContentChangedEvent.Emit();
  EXPECT_EQ(tab.Shown(), Texts {});
  EXPECT_EQ(tab.Saved(), (Texts {"b=x"}));

  tab.mPages.emplace_back(PageID {}, "b");
  tab.evContentChangedEvent.Emit();
  EXPECT_EQ(tab.Shown(), (Texts {"1=x"}));
  EXPECT_EQ(tab.Saved(), (Texts {"b=x"}));
}

TEST(TabBase, BookmarksFollowTheirPersistentID) {
  FakeTab tab;
  tab.SetPages({"a", "b", "c"});
  tab.Bookmark(1, "x");
  tab.Bookmark(2, "y");
  const Texts saved {"b=x", "c=y"};
  // The file was replaced by a copy, or found in another place: all pages are
  // new, and nothing was sent in between
  tab.SetPages({"new", "a", "b", "c"});
  EXPECT_EQ(tab.Shown(), (Texts {"2=x", "3=y"}));
  EXPECT_EQ(tab.Saved(), saved);
  tab.SetPages({"c", "b"});
  // Listed in page order
  EXPECT_EQ(tab.Shown(), (Texts {"0=y", "1=x"}));
  EXPECT_EQ(tab.Saved(), (Texts {"c=y", "b=x"}));
}

TEST(TabBase, FollowingThePersistentIDAddsNoDuplicates) {
  FakeTab tab;
  // Two copies of the same file in a folder
  tab.SetPages({"a", "a"});
  tab.Bookmark(0, "first copy");
  tab.Bookmark(1, "second copy");
  tab.SetPages({"a"});
  EXPECT_EQ(tab.Shown(), (Texts {"0=first copy"}));
}

TEST(TabBase, BookmarkWithoutAMatchingPageIsKept) {
  FakeTab tab;
  tab.SetPages({"a", "b"});
  tab.Bookmark(0, "x");
  tab.Bookmark(1, "y");
  tab.SetPages({"b", "c"});
  EXPECT_EQ(tab.Shown(), (Texts {"0=y"}));
  EXPECT_EQ(tab.Saved(), (Texts {"b=y", "a=x"}));
  tab.SetPages({"a", "b"});
  EXPECT_EQ(tab.Shown(), (Texts {"0=x", "1=y"}));
}

TEST(TabBase, BookmarksSurviveAPlaceholderPage) {
  FakeTab tab;
  tab.SetPages({"a", "b"});
  tab.Bookmark(0, "x");
  tab.Bookmark(1, "y");
  const Texts saved {"a=x", "b=y"};
  // "[file deleted]"
  tab.SetPages({""});
  EXPECT_EQ(tab.Shown(), Texts {});
  EXPECT_EQ(tab.Saved(), saved);
  tab.SetPages({"a", "b"});
  EXPECT_EQ(tab.Shown(), (Texts {"0=x", "1=y"}));
  EXPECT_EQ(tab.Saved(), saved);
}

TEST(TabBase, BookmarksOfPagesHiddenByTheLayoutAreKept) {
  FakeTab tab;
  tab.SetPages({"a", "b", "c"});
  tab.Bookmark(2, "x");
  const auto page = tab.mPages.back();

  // Larger text: the file now fits on fewer pages
  tab.mPages.pop_back();
  tab.evContentChangedEvent.Emit();
  EXPECT_EQ(tab.Shown(), Texts {});
  EXPECT_EQ(tab.Saved(), (Texts {"c=x"}));

  tab.mPages.push_back(page);
  tab.evContentChangedEvent.Emit();
  EXPECT_EQ(tab.Shown(), (Texts {"2=x"}));
  EXPECT_EQ(tab.Saved(), (Texts {"c=x"}));
}

TEST(TabBase, SavedBookmarkWaitsForItsPage) {
  FakeTab tab;
  tab.SetPages({"a"});
  tab.SetPersistentBookmarks({{"c", "x"}});
  EXPECT_EQ(tab.Shown(), Texts {});
  EXPECT_EQ(tab.Saved(), (Texts {"c=x"}));
  tab.SetPages({"a", "b", "c"});
  EXPECT_EQ(tab.Shown(), (Texts {"2=x"}));
}

TEST(TabBase, TwoSavedBookmarksForOnePageLoadAsOne) {
  FakeTab tab;
  tab.SetPages({"a", "b"});
  tab.SetPersistentBookmarks({{"b", "x"}, {"b", "y"}});
  EXPECT_EQ(tab.Shown(), (Texts {"1=x"}));
}

TEST(TabBase, LosingThePagesIsNoReasonToSave) {
  // A profile being switched away from must not write itself
  FakeTab tab;
  tab.SetPersistentBookmarks({{"z", "waiting"}});
  tab.SetPages({"a", "b"});
  tab.Bookmark(0, "x");
  tab.Bookmark(1, "y");
  const auto saves = tab.mSaves;
  tab.SetPages({});
  tab.SetPages({"a", "b"});
  EXPECT_EQ(tab.mSaves, saves);
}

TEST(TabBase, LoadingSavedBookmarksDoesNotSave) {
  FakeTab tab;
  tab.SetPersistentBookmarks({{"b", "x"}, {"z", "waiting"}});
  tab.SetPages({"a", "b"});
  EXPECT_EQ(tab.mSaves, 0);
}

TEST(TabBase, FirstPageBookmarkComesBackAfterTheTextIsCleared) {
  FakeTab tab;
  tab.SetPages({"", ""});
  tab.Bookmark(0, "first");
  const auto saved = tab.Saved();

  // New mission: the placeholder, then the new text
  tab.SetPages({""});
  EXPECT_EQ(tab.Shown(), (Texts {"0=first"}));
  EXPECT_EQ(tab.Saved(), saved);
  tab.SetPages({"", "", ""});
  EXPECT_EQ(tab.Shown(), (Texts {"0=first"}));
  EXPECT_EQ(tab.Saved(), saved);
}

TEST(TabBase, BookmarkOfALostPageWithoutAPersistentIDIsNotSaved) {
  FakeTab tab;
  tab.SetPages({"", ""});
  tab.Bookmark(1, "x");
  tab.SetPages({"", ""});
  EXPECT_EQ(tab.Shown(), Texts {});
  EXPECT_EQ(tab.Saved(), Texts {});
}

TEST(TabBase, AnEditedPageIsSavedUnderItsNewID) {
  FakeTab tab;
  tab.SetPages({"a", "b"});
  tab.Bookmark(1, "x");
  const auto saves = tab.mSaves;
  tab.mPages[1].second = "b2";
  tab.evContentChangedEvent.Emit();
  EXPECT_GT(tab.mSaves, saves);
  EXPECT_EQ(tab.Saved(), (Texts {"b2=x"}));
}

TEST(TabBase, BookmarkFollowsItsPageNumberThroughARewrite) {
  FakeTab tab;
  tab.SetPages({"a", "b"});
  tab.Bookmark(1, "x");
  const auto page = tab.mPages.back().first;

  // Editors can empty a file before writing it
  tab.mPages.pop_back();
  tab.evContentChangedEvent.Emit();
  tab.mPages.emplace_back(page, "b2");
  tab.evContentChangedEvent.Emit();
  EXPECT_EQ(tab.Shown(), (Texts {"1=x"}));
  EXPECT_EQ(tab.Saved(), (Texts {"b2=x"}));
}

TEST(TabBase, BookmarkLostAndRestoredRepeatedlyStaysOne) {
  FakeTab tab;
  tab.SetPages({"a", "b"});
  tab.Bookmark(1, "old");
  for (int i = 0; i < 3; ++i) {
    tab.mPages.pop_back();
    tab.evContentChangedEvent.Emit();
    tab.mPages.emplace_back(PageID {}, "b");
    tab.evContentChangedEvent.Emit();
  }
  EXPECT_EQ(tab.Saved(), (Texts {"b=old"}));
}

TEST(TabBase, ChangingBookmarksDuringASilentReloadKeepsTheOthers) {
  FakeTab tab;
  tab.SetPages({"a", "b"});
  tab.Bookmark(1, "pdf");
  // A PDF in a folder reloads: its pages go without an event
  const auto page = tab.mPages.back();
  tab.mPages.pop_back();
  tab.Bookmark(0, "other");
  EXPECT_EQ(tab.Saved(), (Texts {"b=pdf", "a=other"}));
  tab.evContentChangedEvent.Emit();
  EXPECT_EQ(tab.Saved(), (Texts {"a=other", "b=pdf"}));
  tab.mPages.emplace_back(PageID {}, page.second);
  tab.evContentChangedEvent.Emit();
  EXPECT_EQ(tab.Shown(), (Texts {"0=other", "1=pdf"}));
}

TEST(TabBase, ARemovedBookmarkDoesNotComeBack) {
  FakeTab tab;
  tab.SetPages({"a", "b"});
  tab.Bookmark(1, "x");
  const auto page = tab.mPages.back();
  tab.SetBookmarks({});
  tab.mPages.pop_back();
  tab.evContentChangedEvent.Emit();
  tab.mPages.push_back(page);
  tab.evContentChangedEvent.Emit();
  EXPECT_EQ(tab.Shown(), Texts {});
  EXPECT_EQ(tab.Saved(), Texts {});
}

TEST(TabBase, OneDamagedBookmarkDoesNotLoseTheOthers) {
  const auto bookmarks = ParseSavedBookmarks(nlohmann::json::parse(R"([
    {"PersistentID": "a", "Title": 5},
    {"PersistentID": "b", "Title": "good"},
    {"PersistentID": null, "Title": "x"},
    {"Title": "x"},
    "text",
    7
  ])"));
  ASSERT_EQ(bookmarks.size(), 1);
  EXPECT_EQ(bookmarks.front().mPersistentID, "b");
  EXPECT_EQ(bookmarks.front().mTitle, "good");
  EXPECT_TRUE(ParseSavedBookmarks("text").empty());
}

TEST(TabBase, BookmarksOfADocumentWithoutPagesYetAreKept) {
  FakeTab tab;
  // A folder with two PDFs: neither has pages yet
  tab.SetPersistentBookmarks({{"one:1", "x"}, {"two:2", "y"}});
  const Texts saved {"one:1=x", "two:2=y"};
  tab.SetPages({"one:1", "one:2"});
  EXPECT_EQ(tab.Shown(), (Texts {"0=x"}));
  EXPECT_EQ(tab.Saved(), saved);

  // The second one finishes, then reloads while the first one does, too
  tab.SetPages({"one:1", "one:2", "two:1", "two:2"});
  EXPECT_EQ(tab.Shown(), (Texts {"0=x", "3=y"}));
  tab.SetPages({"one:1", "one:2"});
  tab.SetPages({"one:1", "one:2"});
  EXPECT_EQ(tab.Shown(), (Texts {"0=x"}));
  EXPECT_EQ(tab.Saved(), saved);
  tab.SetPages({"one:1", "one:2", "two:1", "two:2"});
  EXPECT_EQ(tab.Shown(), (Texts {"0=x", "3=y"}));
  EXPECT_EQ(tab.Saved(), saved);
}
