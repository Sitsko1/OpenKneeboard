// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/TabBase.hpp>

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
  FakeTab() : TabBase({}, "Fake") {}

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
      ret.push_back(
        std::to_string(page - mPages.begin()) + "=" + it.mTitle);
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

TEST(TabBase, BookmarkOfADeletedPageIsDropped) {
  FakeTab tab;
  tab.SetPages({"a", "b"});
  tab.Bookmark(1, "x");
  tab.mPages.pop_back();
  tab.evContentChangedEvent.Emit();
  EXPECT_EQ(tab.Saved(), Texts {});
}
