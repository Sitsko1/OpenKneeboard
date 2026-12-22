// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

// clang-format off
#include "pch.h"
// clang-format on

#include "AppPage.g.h"

#include <OpenKneeboard/Bookmark.hpp>
#include <OpenKneeboard/Events.hpp>
#include <OpenKneeboard/ITab.hpp>
#include <OpenKneeboard/Plugin.hpp>

#include <OpenKneeboard/audited_ptr.hpp>
#include <OpenKneeboard/task.hpp>

#include <winrt/Microsoft.UI.Xaml.Navigation.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace OpenKneeboard {
class KneeboardState;
class KneeboardView;
}// namespace OpenKneeboard

namespace winrt::OpenKneeboardApp::implementation {

struct AppPage : AppPageT<AppPage>, OpenKneeboard::EventReceiver {
  using IInspectable = Windows::Foundation::IInspectable;

  AppPage();
  ~AppPage();

  void OnNavigatedTo(
    const Microsoft::UI::Xaml::Navigation::NavigationEventArgs&);
  void OnNavigatedFrom(
    const Microsoft::UI::Xaml::Navigation::NavigationEventArgs&);

  void OnSizeChanged(
    const IInspectable&,
    const Microsoft::UI::Xaml::SizeChangedEventArgs&);
  void OnShowOnClick(const IInspectable&, const IInspectable&);
  void OnAssignClick(const IInspectable&, const IInspectable&);
  void OnFullSizeClick(const IInspectable&, const IInspectable&);
  void OnTextBoxGotFocus(const IInspectable&, const IInspectable&);
  void OnCopyDebugInfoClick(const IInspectable&, const IInspectable&);
  void OnTextSizeChanged(
    const IInspectable&,
    const Microsoft::UI::Xaml::Controls::Primitives::
      RangeBaseValueChangedEventArgs&);
  void OnDefaultTextSizeClick(const IInspectable&, const IInspectable&);
  OpenKneeboard::fire_and_forget OnRemoveClick(IInspectable, IInspectable);
  OpenKneeboard::fire_and_forget OnFixClick(IInspectable, IInspectable);
  OpenKneeboard::fire_and_forget OnApproveClick(IInspectable, IInspectable);
  OpenKneeboard::fire_and_forget OnRevokeClick(IInspectable, IInspectable);
  OpenKneeboard::fire_and_forget OnUninstallClick(IInspectable, IInspectable);

  /// Also after the app is gone
  OpenKneeboard::ITab::RuntimeID GetAppID() const { return mAppID; }
  /// Only the window's own page is painted, so it needs to know this one, too.
  OpenKneeboardApp::TabPage GetPreview();

  /// Text boxes save when they lose the focus, which is too late when the page
  /// moves on to another app or the window closes.
  void SaveEditedText();

 private:
  struct ShowOnTarget {
    winrt::guid mKneeboard;
    std::string mName;
    bool operator==(const ShowOnTarget&) const noexcept = default;
  };
  struct BookmarkRow {
    OpenKneeboard::Bookmark mBookmark;
    std::string mTitle;
    /// Empty if the page no longer exists
    std::optional<size_t> mPageNumber;
    bool operator==(const BookmarkRow&) const noexcept = default;
  };

  struct PluginSettingRow {
    OpenKneeboard::Plugin::TabType::Setting mSetting;
    /// A TextBox or a ComboBox
    Microsoft::UI::Xaml::Controls::Control mControl {nullptr};
    /// The value it shows
    std::string mValue;
    /// Only for text: how the box shows it, which can be shortened, and a
    /// place to say that what was typed wasn't saved
    hstring mShownText;
    Microsoft::UI::Xaml::Controls::TextBlock mProblem {nullptr};
  };

  winrt::apartment_context mUIThread {};
  OpenKneeboard::audited_ptr<OpenKneeboard::KneeboardState> mKneeboard;
  OpenKneeboard::ITab::RuntimeID mAppID {nullptr};
  std::weak_ptr<OpenKneeboard::ITab> mTab;

  std::vector<std::shared_ptr<OpenKneeboard::KneeboardView>> mViews;
  std::vector<OpenKneeboard::EventHandlerToken> mViewEvents;
  std::vector<ShowOnTarget> mShowOnTargets;
  std::vector<BookmarkRow> mBookmarks;
  std::vector<PluginSettingRow> mPluginSettings;
  bool mRefreshingTextSize = false;
  Microsoft::UI::Xaml::Controls::TextBox mEditedTextBox {nullptr};

  void Refresh();
  void RefreshShowOn();
  void RefreshTextSize(const std::shared_ptr<OpenKneeboard::ITab>&);
  void RefreshPluginSettings(const std::shared_ptr<OpenKneeboard::ITab>&);
  PluginSettingRow AddPluginSetting(
    const OpenKneeboard::Plugin::TabType::Setting&);
  PluginSettingRow* FindPluginSetting(
    const Microsoft::UI::Xaml::Controls::Control&);
  void ShowPluginSettings(const nlohmann::json& values);
  void SavePluginText(const Microsoft::UI::Xaml::Controls::Control&);
  void SavePluginTexts();
  void SavePluginSetting(const std::string& id, const std::string& value);
  void RefreshBookmarks(const std::shared_ptr<OpenKneeboard::ITab>&);
  void RefreshPlugin(const std::shared_ptr<OpenKneeboard::ITab>&);
  void ShowOn(const winrt::guid& kneeboard);
  OpenKneeboard::fire_and_forget RenameBookmark(BookmarkRow);
};

}// namespace winrt::OpenKneeboardApp::implementation
namespace winrt::OpenKneeboardApp::factory_implementation {
struct AppPage : AppPageT<AppPage, implementation::AppPage> {};
}// namespace winrt::OpenKneeboardApp::factory_implementation
