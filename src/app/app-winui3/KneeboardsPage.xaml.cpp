// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "KneeboardsPage.xaml.h"
#include "KneeboardsPage.g.cpp"
// clang-format on

#include "AssignAppsPage.xaml.h"
#include "Globals.h"
#include "KneeboardControls.h"
#include "KneeboardLayoutPage.xaml.h"
#include "KneeboardThumbnail.h"
#include "PluginActions.h"

#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/KneeboardText.hpp>
#include <OpenKneeboard/TabsList.hpp>

#include <OpenKneeboard/config.hpp>
#include <OpenKneeboard/utf8.hpp>

#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Interop.h>

#include <algorithm>
#include <format>
#include <optional>

using namespace OpenKneeboard;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;

namespace winrt::OpenKneeboardApp::implementation {

namespace {

constexpr double MinCardWidth = 320;
constexpr std::size_t MaxAppsOnCard = 5;
constexpr winrt::Windows::Foundation::Size PictureSize {120, 79};
constexpr winrt::Windows::Foundation::Size EmptyPictureSize {320, 210};

// Not in the page: it's another one after leaving and coming back. Only used in
// the UI thread.
std::optional<KneeboardsPage::DeletedKneeboard> gDeleted;

}// namespace

void KneeboardsPage::OfferUndo(std::optional<DeletedKneeboard> deleted) {
  gDeleted = std::move(deleted);
}

KneeboardsPage::KneeboardsPage() {
  InitializeComponent();
  mKneeboard = gKneeboard.lock();

  const auto refresh = [](auto self) { self->Refresh(); }
    | bind_refs_front(this) | bind_winrt_context(mUIThread);
  AddEventListener(mKneeboard->evSettingsChangedEvent, refresh);
  AddEventListener(mKneeboard->GetTabsList()->evTabsChangedEvent, refresh);
  this->Refresh();
}

KneeboardsPage::~KneeboardsPage() { this->RemoveAllEventListeners(); }

void KneeboardsPage::OnNavigatedTo(
  const Navigation::NavigationEventArgs& args) {
  if (
    args.NavigationMode() != Navigation::NavigationMode::New
    || unbox_value_or<hstring>(args.Parameter(), {}) != ShowWhileFlying) {
    return;
  }
  WhileFlying().Loaded([](const IInspectable& sender, auto&&) {
    sender.as<UIElement>().StartBringIntoView();
  });
}

void KneeboardsPage::OnNavigatedFrom(const Navigation::NavigationEventArgs&) {
  this->RemoveAllEventListeners();
}

void KneeboardsPage::Refresh() {
  const auto views = mKneeboard->GetKneeboards().mViews.mViews;

  std::vector<Card> cards;
  for (const auto& view: views) {
    const auto settings = ResolveSettings(view, views);
    Card card {
      .mID = view.mGuid,
      .mName = view.mName,
      .mPosition =
        settings ? DescribePosition(settings->mPose) : _("No position in VR"),
      .mVR = settings,
    };
    for (const auto& tab: mKneeboard->GetTabsForKneeboard(view.mGuid)) {
      card.mApps.emplace_back(GetAppGlyph(tab), tab->GetTitle());
    }
    cards.push_back(std::move(card));
  }

  std::vector<std::string> empty;
  for (const auto& card: cards) {
    if (card.mApps.empty()) {
      empty.push_back(card.mName);
    }
  }
  SubtitleText().Text(
    empty.empty()
      ? hstring {_(L"Select a kneeboard to change its apps or settings.")}
      : to_hstring(
          empty.size() == 1
            ? std::format(_("{} has no apps yet."), empty.front())
            : std::format(_("{} have no apps yet."), JoinNames(empty))));
  SubtitleText().Visibility(VisibleIf(!cards.empty()));
  NoKneeboards().Visibility(VisibleIf(cards.empty()));
  if (cards.empty() && !EmptyPicture().Child()) {
    EmptyPicture().Child(CreateKneeboardThumbnail({}, {}, EmptyPictureSize));
  }
  WhileFlying().Visibility(VisibleIf(!cards.empty()));
  Buttons().Visibility(VisibleIf(!cards.empty()));
  const auto isFull = views.size() >= MaxViewCount;
  const auto reason = isFull
    ? to_hstring(
        std::format(_("{} kneeboards is the most you can have."), MaxViewCount))
    : hstring {};
  AddAnotherButton().IsEnabled(!isFull);
  Automation::AutomationProperties::SetHelpText(AddAnotherButton(), reason);
  ToolTipService::SetToolTip(
    AddAnotherFrame(), isFull ? box_value(reason) : nullptr);

  const auto offerUndo = gDeleted
    && gDeleted->mProfile == mKneeboard->GetProfileSettings().mActiveProfile
    && !std::ranges::contains(views, gDeleted->mID, &ViewSettings::mGuid);
  if (offerUndo) {
    const auto hasRoom =
      HasRoomToRestore(mKneeboard->GetKneeboards(), gDeleted->mBefore);
    UndoBar().Message(to_hstring(
      hasRoom ? std::format(_("{} was deleted."), gDeleted->mName)
              : std::format(
                  _("{} was deleted. There's no room to bring it back: {} "
                    "kneeboards is the most you can have."),
                  gDeleted->mName,
                  MaxViewCount)));
    UndoButton().IsEnabled(hasRoom);
    Automation::AutomationProperties::SetName(
      UndoButton(),
      to_hstring(std::format(_("Undo: bring back {}"), gDeleted->mName)));
  }
  UndoBar().IsOpen(offerUndo);

  if (cards != mCards) {
    // It moves live, and that shouldn't take the focus away
    const auto children = Cards().Children();
    for (uint32_t i = 0; i < children.Size(); ++i) {
      if (
        mCardToFocus == winrt::guid {}
        && children.GetAt(i).as<Button>().FocusState()
          != FocusState::Unfocused) {
        mCardToFocus = mCards.at(i).mID;
      }
    }
    mCards = cards;
    children.Clear();
    for (const auto& card: mCards) {
      children.Append(this->MakeCard(card, views));
    }
    ArrangeInColumns(Cards(), Cards().ActualWidth(), MinCardWidth);
  }

  const auto focus =
    std::ranges::find(mCards, mCardToFocus, &Card::mID) - mCards.begin();
  if (focus < std::ssize(mCards)) {
    mCardToFocus = {};
    Cards()
      .Children()
      .GetAt(static_cast<uint32_t>(focus))
      .as<Button>()
      .Focus(FocusState::Programmatic);
  }
}

Button KneeboardsPage::MakeCard(
  const Card& card,
  const std::vector<ViewSettings>& views) {
  const auto style = [this](const wchar_t* key) {
    return Resources()
      .Lookup(box_value(key))
      .as<winrt::Microsoft::UI::Xaml::Style>();
  };
  StackPanel content;
  content.Spacing(4);
  const auto addText = [&](const std::string& text, const wchar_t* key) {
    TextBlock block;
    block.Text(to_hstring(text));
    block.Style(style(key));
    content.Children().Append(block);
  };

  const auto count = card.mApps.size();
  const auto countText = CountApps(count);
  addText(card.mName, L"CardTitleStyle");
  addText(card.mPosition, L"CardCaptionStyle");
  addText(countText, L"CardCaptionStyle");

  std::vector<std::string> names;
  for (const auto& [glyph, name]: card.mApps) {
    names.push_back(name);
    if (names.size() > MaxAppsOnCard) {
      continue;
    }
    FontIcon icon;
    icon.Glyph(to_hstring(glyph));
    icon.FontSize(16);
    icon.Width(20);
    TextBlock text;
    text.Text(to_hstring(name));
    text.TextTrimming(TextTrimming::CharacterEllipsis);
    Grid::SetColumn(text, 1);
    Grid row;
    ColumnDefinition iconColumn;
    iconColumn.Width(GridLengthHelper::Auto());
    row.ColumnDefinitions().Append(iconColumn);
    row.ColumnDefinitions().Append(ColumnDefinition {});
    row.ColumnSpacing(8);
    row.Margin({0, 4, 0, 4});
    row.Children().Append(icon);
    row.Children().Append(text);
    content.Children().Append(row);
  }
  if (const auto more = CountMore(count, MaxAppsOnCard); !more.empty()) {
    addText(more, L"CardCaptionStyle");
  }

  const auto picture = CreateKneeboardThumbnail(
    {*std::ranges::find(views, card.mID, &ViewSettings::mGuid)},
    views,
    PictureSize);
  Border frame;
  frame.Style(style(L"PictureStyle"));
  frame.Child(picture);
  Grid::SetColumn(frame, 1);
  Grid columns;
  columns.ColumnSpacing(12);
  columns.ColumnDefinitions().Append(ColumnDefinition {});
  ColumnDefinition pictureColumn;
  pictureColumn.Width(GridLengthHelper::Auto());
  columns.ColumnDefinitions().Append(pictureColumn);
  columns.Children().Append(content);
  columns.Children().Append(frame);

  Button button;
  button.Content(columns);
  button.Padding({16, 12, 16, 12});
  button.HorizontalAlignment(HorizontalAlignment::Stretch);
  button.VerticalAlignment(VerticalAlignment::Stretch);
  button.HorizontalContentAlignment(HorizontalAlignment::Stretch);
  button.VerticalContentAlignment(VerticalAlignment::Top);
  auto label = std::format("{}, {}, {}", card.mName, card.mPosition, countText);
  if (!names.empty()) {
    label += ": " + JoinNames(names);
  }
  Automation::AutomationProperties::SetName(button, to_hstring(label));
  button.Click([weak = get_weak(), id = card.mID](auto&&, auto&&) {
    if (const auto self = weak.get()) {
      self->Frame().Navigate(
        xaml_typename<OpenKneeboardApp::KneeboardPage>(), box_value(id));
    }
  });
  return button;
}

void KneeboardsPage::OnCardsSizeChanged(
  const IInspectable&,
  const SizeChangedEventArgs& args) {
  if (args.NewSize().Width != args.PreviousSize().Width) {
    ArrangeInColumns(Cards(), args.NewSize().Width, MinCardWidth);
  }
}

void KneeboardsPage::OnEditLayoutClick(
  const IInspectable&,
  const IInspectable&) {
  Frame().Navigate(xaml_typename<OpenKneeboardApp::KneeboardLayoutPage>());
}

void KneeboardsPage::OnAssignAppsClick(
  const IInspectable&,
  const IInspectable&) {
  AssignAppsPage::Open(Frame());
}

OpenKneeboard::fire_and_forget KneeboardsPage::OnAddClick(
  IInspectable,
  IInspectable) {
  const auto self = get_strong();
  const auto profile = mKneeboard->GetProfileSettings().mActiveProfile;
  // The page can be gone by the time the dialog closes
  const auto xamlRoot = this->XamlRoot();
  const auto name = co_await AskKneeboardName(
    xamlRoot,
    GetNewKneeboardName(mKneeboard->GetKneeboards().mViews),
    /* isNew = */ true);
  if (name.empty()) {
    co_return;
  }
  if (mKneeboard->GetProfileSettings().mActiveProfile != profile) {
    co_await ShowSomethingChanged(xamlRoot, _("Nothing was added"));
    co_return;
  }
  mKneeboard->ChangeKneeboards(
    profile, [weak = get_weak(), name](Kneeboards& k) {
      const auto id = AddKneeboard(k, name);
      if (const auto self = weak.get(); self && id) {
        self->mCardToFocus = *id;
      }
    });
}

void KneeboardsPage::OnUndoClick(const IInspectable&, const IInspectable&) {
  if (!gDeleted) {
    return;
  }
  mKneeboard->ChangeKneeboards(
    gDeleted->mProfile,
    [weak = get_weak(), kneeboard = mKneeboard.get()](Kneeboards& k) {
      const auto available = kneeboard->GetTabsList()->GetTabs()
        | std::views::transform(&ITab::GetPersistentID)
        | std::ranges::to<Guids>();
      if (!(gDeleted
            && RestoreKneeboard(
              k, gDeleted->mBefore, gDeleted->mID, available))) {
        return;
      }
      if (const auto self = weak.get()) {
        self->mCardToFocus = gDeleted->mID;
      }
      gDeleted.reset();
    });
}

void KneeboardsPage::OnUndoBarClosed(const IInspectable&, const IInspectable&) {
  gDeleted.reset();
}

}// namespace winrt::OpenKneeboardApp::implementation
