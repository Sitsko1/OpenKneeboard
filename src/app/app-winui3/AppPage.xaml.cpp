// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "AppPage.xaml.h"
#include "AppPage.g.cpp"
// clang-format on

#include "AssignAppsPage.xaml.h"
#include "Globals.h"
#include "InstallPlugin.h"
#include "KneeboardControls.h"
#include "PluginActions.h"
#include "TabPage.xaml.h"
#include "TabUIData.h"

#include <OpenKneeboard/IHasDebugInformation.hpp>
#include <OpenKneeboard/IHasTextSize.hpp>
#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/KneeboardText.hpp>
#include <OpenKneeboard/KneeboardView.hpp>
#include <OpenKneeboard/PluginInstallText.hpp>
#include <OpenKneeboard/PluginRuntime.hpp>
#include <OpenKneeboard/PluginSettings.hpp>
#include <OpenKneeboard/PluginStore.hpp>
#include <OpenKneeboard/PluginTab.hpp>
#include <OpenKneeboard/TabsList.hpp>

#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.UI.Xaml.Interop.h>

#include <algorithm>
#include <format>
#include <ranges>
#include <utility>

using namespace OpenKneeboard;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;

namespace winrt::OpenKneeboardApp::implementation {

AppPage::AppPage() {
  InitializeComponent();
  mKneeboard = gKneeboard.lock();
}

AppPage::~AppPage() { this->RemoveAllEventListeners(); }

void AppPage::OnNavigatedTo(const Navigation::NavigationEventArgs& args) {
  mAppID = ITab::RuntimeID::FromTemporaryValue(
    unbox_value<uint64_t>(args.Parameter()));
  const auto tabs = mKneeboard->GetTabsList()->GetTabs();
  const auto it = std::ranges::find(tabs, mAppID, &ITab::GetRuntimeID);
  if (it == tabs.end()) {
    return;
  }
  const auto tab = *it;
  mTab = tab;

  mKneeboard->GetAppWindowView()->SetCurrentTabByRuntimeID(mAppID);
  mKneeboard->NotifyAppPageOpened(mAppID);
  Preview().Navigate(xaml_typename<OpenKneeboardApp::TabPage>());
  get_self<TabPage>(this->GetPreview())->HideApprovalBar();

  AppSettings().Content(CreateTabUIData(tab));
  AppSettings().ContentTemplateSelector(AppSettingsTemplateSelector());

  const auto refresh = [](auto self) { self->Refresh(); }
    | bind_refs_front(this) | bind_winrt_context(mUIThread);
  AddEventListener(mKneeboard->GetTabsList()->evTabsChangedEvent, refresh);
  // Kneeboards, names, bookmarks and plugin approvals
  AddEventListener(mKneeboard->evSettingsChangedEvent, refresh);
  AddEventListener(mKneeboard->GetPluginStore()->evTabTypesChanged, refresh);
  AddEventListener(mKneeboard->GetPluginRuntime()->evStatusChanged, refresh);
  // Page numbers, and files that are back
  AddEventListener(tab->evContentChangedEvent, refresh);
  if (const auto debug = std::dynamic_pointer_cast<IHasDebugInformation>(tab)) {
    AddEventListener(debug->evDebugInformationHasChanged, refresh);
  }
  this->Refresh();
}

void AppPage::OnNavigatedFrom(const Navigation::NavigationEventArgs&) {
  this->RemoveAllEventListeners();
  this->SaveEditedText();
  // The page can outlive this. The preview would keep following the window's
  // app, and the settings can crash if they outlive their app.
  Preview().Content(nullptr);
  AppSettings().Content(nullptr);
  AppSettings().ContentTemplateSelector(nullptr);
}

void AppPage::OnTextBoxGotFocus(
  const IInspectable& sender,
  const IInspectable&) {
  const auto box = sender.as<TextBox>();
  mEditedTextBox = box;

  // LostFocus is raised later, also after leaving the page. The generated
  // binding for it crashes if the template it's from is gone by then.
  const auto token = std::make_shared<event_token>();
  *token = box.LostFocus(
    [token, content = Media::VisualTreeHelper::GetChild(AppSettings(), 0)](
      const IInspectable& sender, auto&&) {
      const auto keepAlive = content;
      sender.as<TextBox>().LostFocus(*token);
    });
}

void AppPage::SaveEditedText() {
  this->SavePluginTexts();
  const auto box = std::exchange(mEditedTextBox, nullptr);
  const auto data =
    AppSettings().Content().try_as<OpenKneeboardApp::TabUIData>();
  if (!(box && data)) {
    return;
  }
  const auto text = box.Text();
  const auto name = unbox_value<hstring>(box.Tag());
  if (name == L"Title") {
    if (text != data.Title()) {
      data.Title(text);
    }
    return;
  }
  const auto window = data.as<OpenKneeboardApp::WindowCaptureTabUIData>();
  if (name == L"ExecutablePathPattern") {
    if (text != window.ExecutablePathPattern()) {
      window.ExecutablePathPattern(text);
    }
  } else if (name == L"WindowTitle") {
    if (text != window.WindowTitle()) {
      window.WindowTitle(text);
    }
  }
}

OpenKneeboardApp::TabPage AppPage::GetPreview() {
  return Preview().Content().try_as<OpenKneeboardApp::TabPage>();
}

void AppPage::OnSizeChanged(
  const IInspectable&,
  const SizeChangedEventArgs& args) {
  // Not an AdaptiveTrigger: that's the width of the window
  VisualStateManager::GoToState(
    *this, args.NewSize().Width < 900 ? L"Stacked" : L"Wide", false);
  VisualStateManager::GoToState(
    *this,
    args.NewSize().Width < 660 ? L"TwoRowsOfButtons" : L"OneRowOfButtons",
    false);
}

void AppPage::Refresh() {
  const auto tab = mTab.lock();
  const auto tabs = mKneeboard->GetTabsList()->GetTabs();
  if (!(tab && std::ranges::contains(tabs, tab))) {
    // The window is about to leave this page
    return;
  }

  TitleText().Text(to_hstring(tab->GetTitle()));
  const auto kneeboards = mKneeboard->GetKneeboards();
  const auto available = tabs | std::views::transform(&ITab::GetPersistentID)
    | std::ranges::to<Guids>();
  const auto id = tab->GetPersistentID();
  KneeboardsText().Text(to_hstring(
    std::format(
      _("{}. Changes save automatically."),
      DescribeKneeboards(kneeboards, id, available))));

  const auto [problem, fix] = DescribeAppProblem(mKneeboard.get(), tab);
  ProblemBar().Message(to_hstring(problem));
  FixButton().Content(box_value(to_hstring(fix)));
  // Approving is next to the permissions
  FixButton().Visibility(VisibleIf(
    !fix.empty()
    && GetAppProblem(mKneeboard.get(), tab) != AppProblem::NeedsApproval));
  ProblemBar().IsOpen(!problem.empty());

  this->RefreshShowOn();
  this->RefreshTextSize(tab);
  this->RefreshPluginSettings(tab);
  this->RefreshBookmarks(tab);
  this->RefreshPlugin(tab);

  const auto debug = std::dynamic_pointer_cast<IHasDebugInformation>(tab);
  const auto debugText = debug ? debug->GetDebugInformation() : std::string {};
  DebugText().Text(to_hstring(debugText));
  DebugSection().Visibility(VisibleIf(!debugText.empty()));
}

void AppPage::RefreshShowOn() {
  // What they show, not the saved lists: views can be swapped
  if (
    const auto views = mKneeboard->GetAllViewsInFixedOrder(); views != mViews) {
    for (const auto& event: mViewEvents) {
      this->RemoveEventListener(event);
    }
    mViewEvents.clear();
    mViews = views;
    for (const auto& view: mViews) {
      mViewEvents.push_back(AddEventListener(
        view->evTabsChangedEvent,
        [](auto self) { self->RefreshShowOn(); } | bind_refs_front(this)
          | bind_winrt_context(mUIThread)));
      mViewEvents.push_back(AddEventListener(
        view->evCurrentTabChangedEvent,
        [](auto self, const auto&) { self->RefreshShowOn(); }
          | bind_refs_front(this) | bind_winrt_context(mUIThread)));
    }
  }

  const auto settings = mKneeboard->GetKneeboards().mViews.mViews;
  std::vector<ShowOnTarget> targets;
  std::vector<std::string> showing;
  for (const auto& view: mViews) {
    const auto it = std::ranges::find(
      settings, view->GetPersistentGUID(), &ViewSettings::mGuid);
    if (
      it != settings.end()
      && std::ranges::contains(
        view->GetRootTabs(), mAppID, &ITab::GetRuntimeID)) {
      targets.push_back({it->mGuid, it->mName});
      const auto current = view->GetCurrentTab().lock();
      if (current && current->GetRuntimeID() == mAppID) {
        showing.push_back(it->mName);
      }
    }
  }
  ShowingText().Visibility(VisibleIf(!showing.empty()));
  ShowingText().Text(
    to_hstring(std::format(_("Showing now on {}."), JoinNames(showing))));
  ShowOnButton().Visibility(VisibleIf(!targets.empty()));
  if (targets == mShowOnTargets) {
    return;
  }
  mShowOnTargets = targets;

  const auto setLabel = [this](const hstring& label) {
    TextBlock text;
    text.Text(label);
    text.TextTrimming(TextTrimming::CharacterEllipsis);
    ShowOnButton().Content(text);
    // A long name doesn't fit
    Automation::AutomationProperties::SetName(ShowOnButton(), label);
    ToolTipService::SetToolTip(ShowOnButton(), box_value(label));
  };
  if (targets.size() == 1) {
    ShowOnButton().Flyout(nullptr);
    setLabel(to_hstring(std::format(_("Show on {}"), targets.front().mName)));
    return;
  }
  MenuFlyout menu;
  for (const auto& target: targets) {
    MenuFlyoutItem item;
    item.Text(to_hstring(target.mName));
    item.Click([weak = get_weak(), id = target.mKneeboard](auto&&, auto&&) {
      if (const auto self = weak.get()) {
        self->ShowOn(id);
      }
    });
    menu.Items().Append(item);
  }
  ShowOnButton().Flyout(menu);
  setLabel(hstring {_(L"Show on\u2026")});
}

void AppPage::ShowOn(const winrt::guid& kneeboard) {
  ShowOnKneeboard(mKneeboard.get(), kneeboard, mAppID);
  const auto it =
    std::ranges::find(mShowOnTargets, kneeboard, &ShowOnTarget::mKneeboard);
  if (it != mShowOnTargets.end()) {
    Announce(
      TitleText(),
      std::format(
        _("{} is showing on {}"), to_string(TitleText().Text()), it->mName));
  }
}

void AppPage::RefreshTextSize(const std::shared_ptr<ITab>& tab) {
  const auto text = std::dynamic_pointer_cast<IHasTextSize>(tab);
  const auto show = text && text->HasPlainText();
  TextSizeSection().Visibility(VisibleIf(show));
  if (!show) {
    return;
  }
  const auto own = text->GetTextSize();
  // Showing the size must not set it, even if the slider has to clamp it
  mRefreshingTextSize = true;
  TextSizeSlider().Value(own.value_or(mKneeboard->GetTextSettings().mFontSize));
  mRefreshingTextSize = false;
  DefaultTextSizeButton().IsEnabled(own.has_value());
}

void AppPage::OnTextSizeChanged(
  const IInspectable&,
  const Primitives::RangeBaseValueChangedEventArgs& args) {
  if (mRefreshingTextSize) {
    return;
  }
  // Also raised while the page is being built, when there's no app yet
  if (const auto text = std::dynamic_pointer_cast<IHasTextSize>(mTab.lock())) {
    text->SetTextSize(static_cast<float>(args.NewValue()));
    DefaultTextSizeButton().IsEnabled(true);
  }
}

void AppPage::OnDefaultTextSizeClick(const IInspectable&, const IInspectable&) {
  const auto tab = mTab.lock();
  if (const auto text = std::dynamic_pointer_cast<IHasTextSize>(tab)) {
    text->SetTextSize(std::nullopt);
    this->RefreshTextSize(tab);
    // The button that had the focus is now disabled
    TextSizeSlider().Focus(FocusState::Programmatic);
  }
}

void AppPage::RefreshPluginSettings(const std::shared_ptr<ITab>& tab) {
  const auto pluginTab = std::dynamic_pointer_cast<PluginTab>(tab);
  const auto settings = pluginTab ? pluginTab->GetDeclaredAppSettings()
                                  : std::vector<Plugin::TabType::Setting> {};
  // Otherwise, keeps the focus
  if (!std::ranges::equal(
        mPluginSettings, settings, {}, &PluginSettingRow::mSetting)) {
    this->SavePluginTexts();
    PluginSettingsList().Children().Clear();
    mPluginSettings.clear();
    for (const auto& setting: settings) {
      mPluginSettings.push_back(this->AddPluginSetting(setting));
    }
  }
  PluginSettingsSection().Visibility(VisibleIf(!settings.empty()));
  if (pluginTab) {
    this->ShowPluginSettings(pluginTab->GetAppSettings());
  }
}

AppPage::PluginSettingRow AppPage::AddPluginSetting(
  const Plugin::TabType::Setting& setting) {
  using Type = Plugin::TabType::Setting::Type;
  using Automation::AutomationProperties;

  const auto addText = [this](const StackPanel& to, const wchar_t* style) {
    TextBlock text;
    text.Style(
      Resources()
        .Lookup(box_value(style))
        .as<winrt::Microsoft::UI::Xaml::Style>());
    to.Children().Append(text);
    return text;
  };

  StackPanel panel;
  panel.Spacing(4);
  PluginSettingRow row {.mSetting = setting};
  const auto header = box_value(to_hstring(PluginDisplayText(setting.mName)));
  if (setting.mType == Type::Choice) {
    ComboBox box;
    box.Header(header);
    box.HorizontalAlignment(HorizontalAlignment::Stretch);
    for (const auto& choice: setting.mChoices) {
      // A choice without any text can't be seen or read out
      const auto& name = !choice.mName.empty() ? choice.mName
        : !choice.mValue.empty()               ? choice.mValue
                                               : std::string {_("(empty)")};
      // Not just the text: UI Automation can't tell equal texts apart, and
      // goes around in circles
      ComboBoxItem item;
      item.Content(box_value(to_hstring(PluginDisplayText(name))));
      box.Items().Append(item);
    }
    box.SelectionChanged(
      [weak = get_weak()](const IInspectable& sender, auto&&) {
        const auto self = weak.get();
        const auto box = sender.as<ComboBox>();
        const auto row = self ? self->FindPluginSetting(box) : nullptr;
        const auto index = box.SelectedIndex();
        if (!row || index < 0) {
          return;
        }
        const auto value = row->mSetting.mChoices.at(index).mValue;
        // Showing a value must not save it
        if (value != row->mValue) {
          self->SavePluginSetting(std::string {row->mSetting.mID}, value);
        }
      });
    panel.Children().Append(box);
    row.mControl = box;
  } else {
    TextBox box;
    box.Header(header);
    box.IsSpellCheckEnabled(false);
    const auto save = [weak = get_weak()](const IInspectable& sender) {
      if (const auto self = weak.get()) {
        self->SavePluginText(sender.as<Control>());
      }
    };
    box.LostFocus([save](const IInspectable& sender, auto&&) { save(sender); });
    box.KeyDown(
      [save](
        const IInspectable& sender, const Input::KeyRoutedEventArgs& args) {
        if (args.Key() == Windows::System::VirtualKey::Enter) {
          save(sender);
          args.Handled(true);
        }
      });
    panel.Children().Append(box);
    row.mControl = box;
  }

  if (!setting.mDescription.empty()) {
    const auto description = addText(panel, L"SecondaryTextStyle");
    description.Text(to_hstring(PluginDisplayText(setting.mDescription)));
    AutomationProperties::GetDescribedBy(row.mControl).Append(description);
    // Not every screen reader follows that
    AutomationProperties::SetFullDescription(row.mControl, description.Text());
  }
  if (setting.mType == Type::Text) {
    row.mProblem = addText(panel, L"ProblemTextStyle");
    row.mProblem.Visibility(Visibility::Collapsed);
    AutomationProperties::GetDescribedBy(row.mControl).Append(row.mProblem);
  }
  PluginSettingsList().Children().Append(panel);
  return row;
}

AppPage::PluginSettingRow* AppPage::FindPluginSetting(const Control& control) {
  const auto it =
    std::ranges::find(mPluginSettings, control, &PluginSettingRow::mControl);
  return it == mPluginSettings.end() ? nullptr : &*it;
}

void AppPage::ShowPluginSettings(const nlohmann::json& values) {
  for (auto& row: mPluginSettings) {
    const auto it = values.find(row.mSetting.mID);
    if (it == values.end()) {
      continue;
    }
    const auto value = it->get<std::string>();
    if (const auto box = row.mControl.try_as<ComboBox>()) {
      row.mValue = value;
      const auto index = std::ranges::find(
                           row.mSetting.mChoices,
                           value,
                           &Plugin::TabType::Setting::Choice::mValue)
        - row.mSetting.mChoices.begin();
      box.SelectedIndex(static_cast<int32_t>(index));
      continue;
    }
    const auto box = row.mControl.as<TextBox>();
    // Not over what's being typed
    if (box.Text() == row.mShownText) {
      if (value != row.mValue) {
        box.Text(to_hstring(value));
      }
      row.mValue = value;
      row.mShownText = box.Text();
    }
  }
}

void AppPage::SavePluginText(const Control& control) {
  const auto box = control.as<TextBox>();
  const auto row = this->FindPluginSetting(control);
  if (!row || box.Text() == row->mShownText) {
    return;
  }
  // From here on it's no longer unsaved, so that saving shows what's stored
  row->mShownText = box.Text();
  const auto value = to_string(row->mShownText);
  row->mValue = value;
  const auto valid = IsValidSettingValue(row->mSetting, value);
  this->SavePluginSetting(std::string {row->mSetting.mID}, value);

  // Saving refreshes the page, which can replace the rows
  if (const auto now = this->FindPluginSetting(control)) {
    const auto problem =
      valid ? "" : _("Not saved: this can have at most 2,048 characters.");
    now->mProblem.Text(to_hstring(problem));
    now->mProblem.Visibility(VisibleIf(!valid));
    if (!valid) {
      Announce(*this, problem);
    }
  }
}

void AppPage::SavePluginTexts() {
  // Saving can replace the rows
  const auto controls = mPluginSettings
    | std::views::transform(&PluginSettingRow::mControl)
    | std::ranges::to<std::vector>();
  for (const auto& control: controls) {
    if (control.try_as<TextBox>()) {
      this->SavePluginText(control);
    }
  }
}

void AppPage::SavePluginSetting(
  const std::string& id,
  const std::string& value) {
  const auto tab = std::dynamic_pointer_cast<PluginTab>(mTab.lock());
  if (!(tab
        && std::ranges::contains(
          mKneeboard->GetTabsList()->GetTabs(), mAppID, &ITab::GetRuntimeID))) {
    return;
  }
  tab->SetAppSetting(id, value);
  this->ShowPluginSettings(tab->GetAppSettings());
}

void AppPage::RefreshBookmarks(const std::shared_ptr<ITab>& tab) {
  const auto pages = tab->GetPageIDs();
  // Without pages, such as while its file is missing, it still has bookmarks;
  // they just aren't known yet
  BookmarksSection().Visibility(VisibleIf(
    mKneeboard->GetUISettings().mBookmarks.mEnabled && !pages.empty()));

  std::vector<BookmarkRow> rows;
  // Those without a title have a number, which counts the bookmarks of every
  // app
  size_t count = 0;
  for (const auto& it: mKneeboard->GetAppWindowView()->GetBookmarks()) {
    ++count;
    if (it.mTabID != mAppID) {
      continue;
    }
    const auto page = std::ranges::find(pages, it.mPageID);
    rows.push_back({
      it,
      it.mTitle.empty() ? std::format("#{}", count) : it.mTitle,
      page == pages.end()
        ? std::nullopt
        : std::optional {static_cast<size_t>(page - pages.begin() + 1)},
    });
  }
  NoBookmarksText().Visibility(VisibleIf(rows.empty()));
  // Keeps the focus
  if (rows == mBookmarks) {
    return;
  }
  mBookmarks = rows;

  const auto styles = Application::Current().Resources();
  const auto list = BookmarkList().Children();
  list.Clear();
  for (const auto& row: rows) {
    const auto page = row.mPageNumber
      ? std::format(_("Page {}"), *row.mPageNumber)
      : std::string {_("Its page is gone")};

    TextBlock title;
    title.Text(to_hstring(row.mTitle));
    title.TextTrimming(TextTrimming::CharacterEllipsis);
    TextBlock subtitle;
    subtitle.Text(to_hstring(page));
    subtitle.Style(styles.Lookup(box_value(L"CaptionTextBlockStyle"))
                     .as<winrt::Microsoft::UI::Xaml::Style>());
    StackPanel text;
    text.Children().Append(title);
    text.Children().Append(subtitle);

    Button go;
    go.Content(text);
    go.IsEnabled(row.mPageNumber.has_value());
    go.HorizontalAlignment(HorizontalAlignment::Stretch);
    go.HorizontalContentAlignment(HorizontalAlignment::Left);
    Automation::AutomationProperties::SetName(
      go, to_hstring(std::format(_("Go to {}, {}"), row.mTitle, page)));
    go.Click([weak = get_weak(), bookmark = row.mBookmark](auto&&, auto&&) {
      if (const auto self = weak.get()) {
        self->mKneeboard->GetAppWindowView()->GoToBookmark(bookmark);
      }
    });

    FontIcon icon;
    icon.Glyph(L"\uE8AC");
    icon.FontSize(16);
    Button rename;
    rename.Content(icon);
    rename.VerticalAlignment(VerticalAlignment::Stretch);
    ToolTipService::SetToolTip(rename, box_value(_(L"Rename bookmark")));
    Automation::AutomationProperties::SetName(
      rename, to_hstring(std::format(_("Rename {}"), row.mTitle)));
    rename.Click([weak = get_weak(), row](auto&&, auto&&) {
      if (const auto self = weak.get()) {
        self->RenameBookmark(row);
      }
    });
    Grid::SetColumn(rename, 1);

    Grid grid;
    ColumnDefinition wide;
    ColumnDefinition narrow;
    narrow.Width(GridLengthHelper::Auto());
    grid.ColumnDefinitions().Append(wide);
    grid.ColumnDefinitions().Append(narrow);
    grid.ColumnSpacing(4);
    grid.Children().Append(go);
    grid.Children().Append(rename);
    list.Append(grid);
  }
}

void AppPage::RefreshPlugin(const std::shared_ptr<ITab>& tab) {
  const auto plugin = FindPlugin(mKneeboard.get(), *tab);
  PluginSection().Visibility(VisibleIf(plugin.has_value()));
  PermissionsSection().Visibility(VisibleIf(plugin && plugin->HasComponent()));
  if (!plugin) {
    return;
  }

  const auto description = DescribePlugin(mKneeboard.get(), *plugin);
  const auto approved = description.mIsApproved;
  ApprovedText().Visibility(VisibleIf(approved));
  NotApprovedText().Visibility(VisibleIf(!approved));
  ApproveButton().Visibility(VisibleIf(!approved));
  RevokeButton().Visibility(VisibleIf(description.mHasApproval));
  PermissionsText().Text(to_hstring(description.mPermissions));

  // It's in the bar at the top if it needs approval
  const auto status = approved || !plugin->HasComponent()
    ? DescribePluginStatus(mKneeboard.get(), tab)
    : std::string {};
  PluginStatusText().Text(to_hstring(status));
  PluginStatusText().Visibility(VisibleIf(!status.empty()));
  PluginVersionText().Text(to_hstring(description.mVersion));
  UninstallButton().Visibility(VisibleIf(IsOwnInstall(*plugin)));
}

void AppPage::OnShowOnClick(const IInspectable&, const IInspectable&) {
  // Otherwise there's a menu
  if (mShowOnTargets.size() == 1) {
    this->ShowOn(mShowOnTargets.front().mKneeboard);
  }
}

void AppPage::OnFullSizeClick(const IInspectable&, const IInspectable&) {
  Frame().Navigate(
    xaml_typename<OpenKneeboardApp::TabPage>(),
    box_value(mAppID.GetTemporaryValue()));
}

void AppPage::OnCopyDebugInfoClick(const IInspectable&, const IInspectable&) {
  Windows::ApplicationModel::DataTransfer::DataPackage package;
  package.SetText(DebugText().Text());
  Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(package);
}

void AppPage::OnAssignClick(const IInspectable&, const IInspectable&) {
  if (const auto tab = mTab.lock()) {
    AssignAppsPage::Open(Frame(), {.mApp = tab->GetPersistentID()});
  }
}

OpenKneeboard::fire_and_forget AppPage::OnRemoveClick(
  IInspectable,
  IInspectable) {
  const auto self = get_strong();
  if (const auto tab = mTab.lock()) {
    co_await RemoveApp(this->XamlRoot(), mKneeboard, tab);
  }
}

OpenKneeboard::fire_and_forget AppPage::OnFixClick(IInspectable, IInspectable) {
  const auto self = get_strong();
  if (const auto tab = mTab.lock()) {
    co_await FixAppProblem(this->XamlRoot(), mKneeboard, tab);
    // It may have been fixed elsewhere, such as a file that's back
    this->Refresh();
  }
}

OpenKneeboard::fire_and_forget AppPage::OnApproveClick(
  IInspectable,
  IInspectable) {
  const auto self = get_strong();
  const auto tab = mTab.lock();
  if (
    const auto plugin =
      tab ? FindPlugin(mKneeboard.get(), *tab) : std::nullopt) {
    if (
      co_await ApprovePluginPermissions(
        this->XamlRoot(), mKneeboard.get(), *plugin)) {
      // It took the place of the button that had the focus; otherwise, that
      // goes to the one that uninstalls
      RevokeButton().Focus(FocusState::Programmatic);
    }
  }
}

OpenKneeboard::fire_and_forget AppPage::OnRevokeClick(
  IInspectable,
  IInspectable) {
  const auto self = get_strong();
  const auto tab = mTab.lock();
  if (
    const auto plugin =
      tab ? FindPlugin(mKneeboard.get(), *tab) : std::nullopt) {
    co_await RevokePluginApproval(mKneeboard.get(), *plugin);
    ApproveButton().Focus(FocusState::Programmatic);
  }
}

OpenKneeboard::fire_and_forget AppPage::OnUninstallClick(
  IInspectable,
  IInspectable) {
  const auto self = get_strong();
  const auto tab = mTab.lock();
  if (
    const auto plugin =
      tab ? FindPlugin(mKneeboard.get(), *tab) : std::nullopt) {
    co_await UninstallPlugin(this->XamlRoot(), mKneeboard, *plugin);
  }
}

OpenKneeboard::fire_and_forget AppPage::RenameBookmark(BookmarkRow row) {
  const auto self = get_strong();
  if (const auto tab = mTab.lock()) {
    co_await ::OpenKneeboard::RenameBookmark(
      this->XamlRoot(), mKneeboard, tab, row.mBookmark, row.mTitle);
  }
}

}// namespace winrt::OpenKneeboardApp::implementation
