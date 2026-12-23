// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "KneeboardControls.h"
// clang-format on

#include "RenameTabDialog.xaml.h"

#include <OpenKneeboard/KneeboardLayout.hpp>
#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/KneeboardText.hpp>
#include <OpenKneeboard/TabsList.hpp>

#include <OpenKneeboard/config.hpp>
#include <OpenKneeboard/scope_exit.hpp>
#include <OpenKneeboard/utf8.hpp>

#include <winrt/Microsoft.UI.Input.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Windows.Globalization.NumberFormatting.h>
#include <winrt/Windows.UI.Core.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <ranges>

using namespace OpenKneeboard;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;

namespace winrt::OpenKneeboardApp::implementation {

namespace {

struct NumberFormatter
  : winrt::implements<
      NumberFormatter,
      winrt::Windows::Globalization::NumberFormatting::INumberFormatter2,
      winrt::Windows::Globalization::NumberFormatting::INumberParser> {
  NumberFormatter(
    std::function<std::string(float)> format,
    std::function<std::optional<float>(std::string_view)> parse)
    : mFormat(std::move(format)),
      mParse(std::move(parse)) {}

  hstring FormatInt(int64_t value) {
    return this->FormatDouble(static_cast<double>(value));
  }
  hstring FormatUInt(uint64_t value) {
    return this->FormatDouble(static_cast<double>(value));
  }
  hstring FormatDouble(double value) {
    return to_hstring(mFormat(static_cast<float>(value)));
  }

  template <class T>
  Windows::Foundation::IReference<T> Parse(const hstring& text) {
    if (const auto value = mParse(to_string(text))) {
      return static_cast<T>(*value);
    }
    return nullptr;
  }
  auto ParseInt(const hstring& text) { return this->Parse<int64_t>(text); }
  auto ParseUInt(const hstring& text) { return this->Parse<uint64_t>(text); }
  auto ParseDouble(const hstring& text) { return this->Parse<double>(text); }

 private:
  std::function<std::string(float)> mFormat;
  std::function<std::optional<float>(std::string_view)> mParse;
};

TextBox FindTextBox(const DependencyObject& parent) {
  const auto count = Media::VisualTreeHelper::GetChildrenCount(parent);
  for (int32_t i = 0; i < count; ++i) {
    const auto child = Media::VisualTreeHelper::GetChild(parent, i);
    if (const auto box = child.try_as<TextBox>()) {
      return box;
    }
    if (const auto box = FindTextBox(child)) {
      return box;
    }
  }
  return nullptr;
}

/// Nothing unless the user is typing in it. `NumberBox::Text` only changes when
/// they're done. This doesn't check the focus: when leaving the page, that's
/// already elsewhere.
std::optional<std::string> GetUnsavedText(const NumberBox& numberBox) {
  const auto box = FindTextBox(numberBox);
  if (!box || box.Text() == numberBox.Text()) {
    return std::nullopt;
  }
  return to_string(box.Text());
}

}// namespace

Visibility VisibleIf(const bool value) {
  return value ? Visibility::Visible : Visibility::Collapsed;
}

ViewSettings* FindView(Kneeboards& k, const winrt::guid& id) {
  auto& views = k.mViews.mViews;
  const auto it = std::ranges::find(views, id, &ViewSettings::mGuid);
  return it == views.end() ? nullptr : &*it;
}

task<std::string> AskKneeboardName(
  const XamlRoot xamlRoot,
  const std::string name,
  const bool isNew) {
  OpenKneeboardApp::RenameTabDialog dialog;
  dialog.XamlRoot(xamlRoot);
  dialog.TabTitle(to_hstring(name));
  if (isNew) {
    dialog.Title(box_value(_(L"Add kneeboard")));
    dialog.Prompt(_(L"What would you like to call this kneeboard?"));
    dialog.PrimaryButtonText(_(L"Add"));
  } else {
    dialog.Prompt(_(L"What would you like to rename this kneeboard to?"));
  }
  if (co_await dialog.ShowAsync() != ContentDialogResult::Primary) {
    co_return {};
  }
  co_return to_string(dialog.TabTitle());
}

Guids GetAvailableApps(KneeboardState* const kneeboard) {
  return kneeboard->GetTabsList()->GetTabs()
    | std::views::transform(&ITab::GetPersistentID) | std::ranges::to<Guids>();
}

bool IsKeyDown(const winrt::Windows::System::VirtualKey key) {
  using winrt::Windows::UI::Core::CoreVirtualKeyStates;
  return (Microsoft::UI::Input::InputKeyboardSource::
            GetKeyStateForCurrentThread(key)
          & CoreVirtualKeyStates::Down)
    == CoreVirtualKeyStates::Down;
}

bool IsUndoKey(const Input::KeyRoutedEventArgs& args) {
  using winrt::Windows::System::VirtualKey;
  return args.Key() == VirtualKey::Z && IsKeyDown(VirtualKey::Control)
    && !IsKeyDown(VirtualKey::Shift) && !args.KeyStatus().IsMenuKeyDown;
}

void Announce(const FrameworkElement& source, const std::string& text) {
  using namespace winrt::Microsoft::UI::Xaml::Automation::Peers;
  if (
    const auto peer =
      FrameworkElementAutomationPeer::CreatePeerForElement(source)) {
    peer.RaiseNotificationEvent(
      AutomationNotificationKind::ActionCompleted,
      AutomationNotificationProcessing::ImportantMostRecent,
      to_hstring(text),
      L"Kneeboards");
  }
}

void AnnounceMove(
  const FrameworkElement& source,
  const std::string& title,
  const std::size_t index,
  const std::size_t count) {
  Announce(source, std::format(_("{}, {} of {}"), title, index + 1, count));
}

int32_t FindListRow(
  const ListView& list,
  const Windows::Foundation::IInspectable& element) {
  for (auto it = element.try_as<DependencyObject>(); it;
       it = Media::VisualTreeHelper::GetParent(it)) {
    if (const auto item = it.try_as<ListViewItem>()) {
      return list.IndexFromContainer(item);
    }
  }
  return -1;
}

void ArrangeInColumns(
  const Grid& grid,
  const double width,
  const double minColumnWidth) {
  const auto children = grid.Children();
  const auto count = static_cast<int32_t>(children.Size());
  const auto spacing = grid.ColumnSpacing();
  const auto columns = std::clamp<int32_t>(
    static_cast<int32_t>((width + spacing) / (minColumnWidth + spacing)),
    1,
    std::max<int32_t>(1, count));
  const auto rows = (count + columns - 1) / columns;

  grid.ColumnDefinitions().Clear();
  for (int32_t i = 0; i < columns; ++i) {
    grid.ColumnDefinitions().Append(ColumnDefinition {});
  }
  grid.RowDefinitions().Clear();
  for (int32_t i = 0; i < rows; ++i) {
    RowDefinition row;
    row.Height(GridLengthHelper::Auto());
    grid.RowDefinitions().Append(row);
  }
  for (int32_t i = 0; i < count; ++i) {
    const auto child = children.GetAt(i).as<FrameworkElement>();
    Grid::SetColumn(child, i % columns);
    Grid::SetRow(child, i / columns);
  }
}

void ShowChoices(
  const ComboBox& box,
  std::vector<KneeboardChoice>& shown,
  const std::vector<KneeboardChoice>& choices,
  const std::optional<winrt::guid>& selected) {
  // It's refreshed when it closes
  if (box.IsDropDownOpen()) {
    return;
  }
  if (choices != shown) {
    shown = choices;
    box.Items().Clear();
    for (const auto& choice: choices) {
      box.Items().Append(box_value(to_hstring(choice.mLabel)));
    }
  }
  const auto it = selected
    ? std::ranges::find(choices, *selected, &KneeboardChoice::mID)
    : choices.end();
  box.SelectedIndex(
    it == choices.end() ? -1 : static_cast<int32_t>(it - choices.begin()));
}

std::optional<winrt::guid> GetChoice(
  const ComboBox& box,
  const std::vector<KneeboardChoice>& shown) {
  const auto index = box.SelectedIndex();
  if (index < 0 || index >= std::ssize(shown)) {
    return std::nullopt;
  }
  return shown.at(index).mID;
}

KneeboardFields::KneeboardFields(
  std::function<void(Change)> save,
  std::function<void()> refresh)
  : mSave(std::move(save)),
    mRefresh(std::move(refresh)) {}

void KneeboardFields::Add(
  const NumberBox& box,
  const double step,
  Format format,
  Parse parse,
  Getter get,
  Setter set) {
  box.NumberFormatter(winrt::make<NumberFormatter>(format, parse));
  box.SmallChange(step);
  box.LargeChange(step * 5);
  box.ValueChanged(
    [isShowing = mIsShowing, save = mSave, refresh = mRefresh, set](
      auto&&, const auto& args) {
      if (*isShowing) {
        return;
      }
      if (std::isnan(args.NewValue())) {
        // The user cleared it; show what it still is
        refresh();
        return;
      }
      save([set, value = static_cast<float>(args.NewValue())](VRSettings& vr) {
        set(vr, value);
      });
    });
  // It isn't refreshed while the user types in it
  box.LostFocus([refresh = mRefresh](auto&&, auto&&) { refresh(); });
  mFields.push_back({box, format, parse, get, set});
}

void KneeboardFields::AddOffset(
  const NumberBox& box,
  const std::string_view negative,
  const std::string_view positive,
  Getter get,
  Setter set) {
  this->Add(
    box,
    0.01,
    [=](float it) { return FormatOffset(it, negative, positive); },
    [=](std::string_view it) { return ParseOffset(it, negative, positive); },
    std::move(get),
    std::move(set));
}

void KneeboardFields::AddNumber(
  const NumberBox& box,
  const double step,
  const std::string_view unit,
  const int decimals,
  Getter get,
  Setter set) {
  this->Add(
    box,
    step,
    [=](float it) { return FormatNumber(it, unit, decimals); },
    [=](std::string_view it) -> std::optional<float> {
      // The multiplication sign isn't on keyboards
      if (unit == "\u00d7" && (it.ends_with('x') || it.ends_with('X'))) {
        it.remove_suffix(1);
      }
      return ParseNumber(it, unit);
    },
    std::move(get),
    std::move(set));
}

void KneeboardFields::AddPosition(
  const NumberBox& side,
  const NumberBox& eyeLevel,
  const NumberBox& forward) {
  this->AddOffset(
    side,
    _("left"),
    _("right"),
    [](const VRSettings& it) { return it.mPose.mX; },
    [](VRSettings& it, float value) { it.mPose.mX = value; });
  this->AddOffset(
    eyeLevel,
    _("below"),
    _("above"),
    [](const VRSettings& it) { return it.mPose.mEyeY; },
    [](VRSettings& it, float value) { it.mPose.mEyeY = value; });
  // Forward is -Z in 3D
  this->AddOffset(
    forward,
    _("behind"),
    _("ahead"),
    [](const VRSettings& it) { return 0 - it.mPose.mZ; },
    [](VRSettings& it, float value) { it.mPose.mZ = 0 - value; });
}

void KneeboardFields::AddRotation(
  const NumberBox& box,
  float VRPose::* const member) {
  this->AddNumber(
    box,
    1,
    "\u00b0",
    1,
    [=](const VRSettings& it) { return RotationToDegrees(it.mPose.*member); },
    [=](VRSettings& it, float value) {
      it.mPose.*member = DegreesToRotation(value);
    });
}

void KneeboardFields::AddSize(const NumberBox& width, const NumberBox& height) {
  using Size = Geometry2D::Size<float>;
  for (const auto& [box, member]:
       {std::pair {width, &Size::mWidth}, {height, &Size::mHeight}}) {
    this->AddOffset(
      box,
      {},
      {},
      [member](const VRSettings& it) {
        return it.mMaximumPhysicalSize.*member;
      },
      [member](VRSettings& it, float value) {
        it.mMaximumPhysicalSize.*member =
          std::max(value, KneeboardLayout::MinSize);
      });
  }
}

void KneeboardFields::Show(
  const std::optional<VRSettings>& settings,
  const bool isEnabled) {
  *mIsShowing = true;
  const scope_exit done([this]() { *mIsShowing = false; });
  for (const auto& field: mFields) {
    field.mBox.IsEnabled(isEnabled);
    if (GetUnsavedText(field.mBox)) {
      continue;
    }
    double value = std::numeric_limits<double>::quiet_NaN();
    if (settings) {
      // Rounded, as it's read back when the user leaves the field without
      // changing it. Values that are too large to read back stay as they are.
      const auto stored = field.mGet(*settings);
      value = field.mParse(field.mFormat(stored)).value_or(stored);
    }
    if (value != field.mBox.Value()) {
      field.mBox.Value(value);
    }
  }
}

void KneeboardFields::SaveEditedText() {
  for (const auto& field: mFields) {
    const auto text = GetUnsavedText(field.mBox);
    const auto value = text ? field.mParse(*text) : std::nullopt;
    if (value) {
      mSave(
        [set = field.mSet, value = *value](VRSettings& vr) { set(vr, value); });
    }
  }
}

void KneeboardFields::DiscardEditedText() {
  for (const auto& field: mFields) {
    if (GetUnsavedText(field.mBox)) {
      FindTextBox(field.mBox).Text(field.mBox.Text());
    }
  }
}

}// namespace winrt::OpenKneeboardApp::implementation
