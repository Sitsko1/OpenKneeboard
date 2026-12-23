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

#include <OpenKneeboard/KneeboardApps.hpp>

#include <OpenKneeboard/task.hpp>

#include <winrt/Windows.System.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace OpenKneeboard {
class KneeboardState;
}// namespace OpenKneeboard

/// What the pages for kneeboards share
namespace winrt::OpenKneeboardApp::implementation {

Microsoft::UI::Xaml::Visibility VisibleIf(bool);

/// nullptr if it's gone
OpenKneeboard::ViewSettings* FindView(
  OpenKneeboard::Kneeboards&,
  const winrt::guid&);

/// Asks for the name of a new kneeboard, or a new name for one. Empty if it was
/// canceled. The page can be gone afterward.
OpenKneeboard::task<std::string>
AskKneeboardName(Microsoft::UI::Xaml::XamlRoot, std::string name, bool isNew);

/// The apps of the active profile, in order
OpenKneeboard::Guids GetAvailableApps(OpenKneeboard::KneeboardState*);

bool IsKeyDown(Windows::System::VirtualKey);
/// Ctrl+Z. Not a keyboard accelerator: in a field, this undoes typing.
bool IsUndoKey(const Microsoft::UI::Xaml::Input::KeyRoutedEventArgs&);

/// To screen readers. `source` is something that's always on the page.
void Announce(
  const Microsoft::UI::Xaml::FrameworkElement& source,
  const std::string& text);

/// After a move by keyboard, to screen readers. `index` starts at 0.
void AnnounceMove(
  const Microsoft::UI::Xaml::FrameworkElement& source,
  const std::string& title,
  std::size_t index,
  std::size_t count);

/// The row that an element is or is in, or -1. The row with the focus isn't
/// always the selected one: Tab doesn't select.
int32_t FindListRow(
  const Microsoft::UI::Xaml::Controls::ListView&,
  const Windows::Foundation::IInspectable& element);

/// Puts what's in the grid in as many equal columns as fit in the width
void ArrangeInColumns(
  const Microsoft::UI::Xaml::Controls::Grid&,
  double width,
  double minColumnWidth);

struct KneeboardChoice {
  winrt::guid mID;
  std::string mLabel;
  bool operator==(const KneeboardChoice&) const noexcept = default;
};
/// Leaves the box alone if it already shows this, or while it's open
void ShowChoices(
  const Microsoft::UI::Xaml::Controls::ComboBox&,
  std::vector<KneeboardChoice>& shown,
  const std::vector<KneeboardChoice>& choices,
  const std::optional<winrt::guid>& selected);
std::optional<winrt::guid> GetChoice(
  const Microsoft::UI::Xaml::Controls::ComboBox&,
  const std::vector<KneeboardChoice>& shown);

/// Number boxes for the VR settings of a kneeboard
class KneeboardFields final {
 public:
  using NumberBox = Microsoft::UI::Xaml::Controls::NumberBox;
  using VRSettings = OpenKneeboard::IndependentViewVRSettings;
  using Change = std::function<void(VRSettings&)>;
  using Getter = std::function<float(const VRSettings&)>;
  using Setter = std::function<void(VRSettings&, float)>;

  KneeboardFields() = default;
  /// `refresh` is called when a box may not show the saved value. It should
  /// call `Show`, but not immediately.
  KneeboardFields(
    std::function<void(Change)> save,
    std::function<void()> refresh);

  void AddNumber(
    const NumberBox&,
    double step,
    std::string_view unit,
    int decimals,
    Getter,
    Setter);
  void AddPosition(
    const NumberBox& side,
    const NumberBox& eyeLevel,
    const NumberBox& forward);
  void AddRotation(const NumberBox&, float OpenKneeboard::VRPose::* member);
  void AddSize(const NumberBox& width, const NumberBox& height);

  /// Leaves boxes that the user is typing in alone
  void Show(const std::optional<VRSettings>&, bool isEnabled);

  /// Fields save when they lose the focus, which is too late when the page or
  /// the window closes, or when they're about to show another kneeboard.
  void SaveEditedText();
  void DiscardEditedText();

 private:
  using Format = std::function<std::string(float)>;
  using Parse = std::function<std::optional<float>(std::string_view)>;
  struct Field {
    NumberBox mBox;
    Format mFormat;
    Parse mParse;
    Getter mGet;
    Setter mSet;
  };

  std::function<void(Change)> mSave;
  std::function<void()> mRefresh;
  std::vector<Field> mFields;
  /// They are being filled in, not changed by the user. Shared, as event
  /// handlers can outlive this.
  std::shared_ptr<bool> mIsShowing {std::make_shared<bool>(false)};

  void Add(const NumberBox&, double step, Format, Parse, Getter, Setter);
  void AddOffset(
    const NumberBox&,
    std::string_view negative,
    std::string_view positive,
    Getter,
    Setter);
};

}// namespace winrt::OpenKneeboardApp::implementation
