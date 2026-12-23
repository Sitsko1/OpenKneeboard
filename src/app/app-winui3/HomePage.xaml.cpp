// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "HomePage.xaml.h"
#include "HomePage.g.cpp"
// clang-format on

#include "AssignAppsPage.xaml.h"
#include "Globals.h"
#include "CockpitDrawing.h"
#include "KneeboardControls.h"
#include "KneeboardThumbnail.h"
#include "PluginActions.h"
#include "WhileFlyingControl.xaml.h"

#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/KneeboardText.hpp>
#include <OpenKneeboard/TabsList.hpp>

#include <OpenKneeboard/config.hpp>
#include <OpenKneeboard/utf8.hpp>

#include <winrt/Microsoft.UI.Text.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Interop.h>

#include <algorithm>
#include <format>
#include <iterator>
#include <string_view>
#include <utility>

using namespace OpenKneeboard;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;

namespace winrt::OpenKneeboardApp::implementation {

namespace {

constexpr double MinTileWidth = 380;
constexpr std::size_t MaxApps = 9;
constexpr std::size_t MaxKneeboards = 4;
constexpr winrt::Windows::Foundation::Size PictureSize {480, 316};

}// namespace

HomePage::HomePage() {
  InitializeComponent();
  mKneeboard = gKneeboard.lock();

  const auto refresh = [](auto self) { self->Refresh(); }
    | bind_refs_front(this) | bind_winrt_context(mUIThread);
  AddEventListener(mKneeboard->evSettingsChangedEvent, refresh);
  AddEventListener(mKneeboard->evProfileSettingsChangedEvent, refresh);
  AddEventListener(mKneeboard->evInputDevicesChangedEvent, refresh);
  AddEventListener(mKneeboard->GetTabsList()->evTabsChangedEvent, refresh);
  this->Refresh();
}

HomePage::~HomePage() { this->RemoveAllEventListeners(); }

void HomePage::OnNavigatedFrom(const Navigation::NavigationEventArgs&) {
  this->RemoveAllEventListeners();
}

void HomePage::Refresh() {
  const auto profiles = mKneeboard->GetProfileSettings();
  std::string subtitle;
  if (profiles.mEnabled) {
    subtitle =
      std::format(_("For the {} profile"), profiles.GetActiveProfile().mName);
  }
  SubtitleText().Text(to_hstring(subtitle));
  SubtitleText().Visibility(VisibleIf(!subtitle.empty()));

  this->RefreshSteps();
  this->RefreshApps();
  this->RefreshKneeboards();
}

void HomePage::RefreshSteps() {
  const auto k = mKneeboard->GetKneeboards();
  const auto available = GetAvailableApps(mKneeboard.get());
  const std::pair<std::string_view, bool> steps[] {
    {_("Place a kneeboard"), !k.mViews.mViews.empty()},
    {_("Add apps"), !available.empty()},
    {_("Assign the apps to your kneeboard"),
     !GetAppsOnKneeboards(k, available).empty()},
  };
  const auto next = std::ranges::find(steps, false, [](const auto& it) {
    return it.second;
  }) - std::begin(steps);
  mNextStep = next;
  const auto isDone = next == std::ssize(steps);
  StartCard().Visibility(VisibleIf(!isDone));
  if (isDone) {
    return;
  }

  Steps().Children().Clear();
  for (int i = 0; i < std::ssize(steps); ++i) {
    const auto& [name, done] = steps[i];
    TextBlock text;
    text.Text(to_hstring(
      done ? std::format("\u2713  {}", name)
           : std::format("{}.  {}", i + 1, name)));
    text.TextWrapping(TextWrapping::Wrap);
    if (done) {
      text.Opacity(0.7);
      Automation::AutomationProperties::SetName(
        text, to_hstring(std::format(_("{}, done"), name)));
    } else if (i == next) {
      text.FontWeight(Microsoft::UI::Text::FontWeights::SemiBold());
    }
    Steps().Children().Append(text);
  }
  StartButton().Content(box_value(
    next == 0       ? _(L"Place a kneeboard")
      : next == 1   ? _(L"Add apps")
                    : _(L"Assign apps")));
}

void HomePage::RefreshApps() {
  const auto kneeboards = mKneeboard->GetKneeboards();
  const auto available = GetAvailableApps(mKneeboard.get());
  const auto tabs = mKneeboard->GetTabsList()->GetTabs();

  AppIcons().Children().Clear();
  std::vector<std::string> notOnKneeboard;
  auto label = std::string {_("Apps")};
  for (std::size_t i = 0; i < tabs.size(); ++i) {
    const auto& tab = tabs.at(i);
    const auto name = tab->GetTitle();
    if (
      GetKneeboardNames(kneeboards, {tab->GetPersistentID()}, available)
        .empty()) {
      notOnKneeboard.push_back(name);
    }
    if (i >= MaxApps) {
      continue;
    }
    FontIcon icon;
    icon.Glyph(to_hstring(GetAppGlyph(tab)));
    icon.Style(GetAppStyle(L"AppIconStyle"));
    Border tile;
    tile.Style(GetAppStyle(L"AppIconTileStyle"));
    tile.HorizontalAlignment(HorizontalAlignment::Center);
    tile.Child(icon);
    TextBlock text;
    text.Text(to_hstring(name));
    text.HorizontalAlignment(HorizontalAlignment::Center);
    text.TextTrimming(TextTrimming::CharacterEllipsis);
    StackPanel cell;
    cell.Spacing(8);
    cell.Children().Append(tile);
    cell.Children().Append(text);
    Grid::SetColumn(cell, static_cast<int32_t>(i % 3));
    Grid::SetRow(cell, static_cast<int32_t>(i / 3));
    AppIcons().Children().Append(cell);
    label += ", " + name;
  }

  const auto text = DescribeApps(
    tabs.size(), notOnKneeboard, !kneeboards.mViews.mViews.empty());
  AppsText().Text(to_hstring(text));
  Automation::AutomationProperties::SetName(
    AppsTile(), to_hstring(std::format("{}. {}", label, text)));
}

void HomePage::RefreshKneeboards() {
  const auto views = mKneeboard->GetKneeboards().mViews.mViews;
  Picture().Child(CreateKneeboardThumbnail(views, views, PictureSize));

  KneeboardList().Children().Clear();
  auto label = std::string {_("Kneeboards")};
  const auto addText = [](const Panel& parent, const std::string& text) {
    TextBlock block;
    block.Text(to_hstring(text));
    block.TextTrimming(TextTrimming::CharacterEllipsis);
    parent.Children().Append(block);
    return block;
  };
  for (const auto& view: views | std::views::take(MaxKneeboards)) {
    const auto count =
      CountApps(mKneeboard->GetTabsForKneeboard(view.mGuid).size());
    Grid row;
    row.ColumnSpacing(16);
    for (const auto width: {2, 3}) {
      ColumnDefinition column;
      column.Width(
        GridLengthHelper::FromValueAndType(width, GridUnitType::Star));
      row.ColumnDefinitions().Append(column);
    }
    addText(row, view.mName)
      .FontWeight(Microsoft::UI::Text::FontWeights::SemiBold());
    Grid::SetColumn(addText(row, count), 1);
    KneeboardList().Children().Append(row);
    label += std::format(", {}: {}", view.mName, count);
  }
  if (const auto more = CountMore(views.size(), MaxKneeboards); !more.empty()) {
    addText(KneeboardList(), more);
    label += ", " + more;
  }

  const auto bindings =
    DescribeBindings(mKneeboard.get(), UserAction::NEXT_TAB);
  const auto nextApp = views.empty() ? std::string {_("No kneeboards yet.")}
    : bindings.empty()
    ? std::string {_("Next app: not set")}
    : std::format(_("Next app: {}"), bindings);
  NextAppText().Text(to_hstring(nextApp));
  Automation::AutomationProperties::SetName(
    KneeboardsTile(), to_hstring(std::format("{}. {}", label, nextApp)));
}

void HomePage::OnTilesSizeChanged(
  const IInspectable&,
  const SizeChangedEventArgs& args) {
  if (args.NewSize().Width != args.PreviousSize().Width) {
    ArrangeInColumns(Tiles(), args.NewSize().Width, MinTileWidth);
  }
}

void HomePage::OnStartClick(
  const IInspectable& sender,
  const IInspectable& args) {
  switch (mNextStep) {
    case 0:
      this->OnKneeboardsClick(sender, args);
      return;
    case 1:
      this->OnAppsClick(sender, args);
      return;
    default:
      AssignAppsPage::Open(Frame());
  }
}

void HomePage::OnAppsClick(const IInspectable&, const IInspectable&) {
  Frame().Navigate(xaml_typename<OpenKneeboardApp::AppsPage>());
}

void HomePage::OnKneeboardsClick(const IInspectable&, const IInspectable&) {
  Frame().Navigate(xaml_typename<OpenKneeboardApp::KneeboardsPage>());
}

}// namespace winrt::OpenKneeboardApp::implementation
