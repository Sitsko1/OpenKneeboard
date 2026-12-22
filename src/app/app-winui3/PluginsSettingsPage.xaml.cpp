// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "PluginsSettingsPage.xaml.h"
#include "PluginsSettingsPage.g.cpp"
// clang-format on

#include "Globals.h"
#include "InstallPlugin.h"
#include "PluginActions.h"

#include <OpenKneeboard/AppSettings.hpp>
#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/PluginApproval.hpp>
#include <OpenKneeboard/PluginInstallText.hpp>
#include <OpenKneeboard/PluginStore.hpp>

#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>

#include <format>

using namespace OpenKneeboard;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;

namespace winrt::OpenKneeboardApp::implementation {

namespace {
TextBlock MakeText(std::string_view text, const wchar_t* style) {
  TextBlock block;
  block.Text(to_hstring(text));
  block.TextWrapping(TextWrapping::Wrap);
  block.Style(
    Application::Current().Resources().Lookup(box_value(style)).as<Style>());
  return block;
}
}// namespace

PluginsSettingsPage::PluginsSettingsPage() {
  InitializeComponent();
  mKneeboard = gKneeboard.lock();

  const auto refresh = [](auto self) { self->Refresh(); }
    | bind_refs_front(this) | bind_winrt_context(mUIThread);
  AddEventListener(mKneeboard->GetPluginStore()->evTabTypesChanged, refresh);
  AddEventListener(mKneeboard->evSettingsChangedEvent, refresh);
  Refresh();
}

PluginsSettingsPage::~PluginsSettingsPage() { this->RemoveAllEventListeners(); }

void PluginsSettingsPage::OnNavigatedTo(
  const winrt::Microsoft::UI::Xaml::Navigation::NavigationEventArgs& args) {
  const auto id = unbox_value_or<hstring>(args.Parameter(), {});
  if (!id.empty()) {
    mFocusPluginID = to_string(id);
    Refresh();
  }
}

OpenKneeboard::fire_and_forget PluginsSettingsPage::Refresh() {
  co_await mUIThread;
  auto list = PluginList().Children();
  list.Clear();

  const auto plugins = mKneeboard->GetPluginStore()->GetPlugins();
  const auto& approvals = mKneeboard->GetAppSettings().mPluginApprovals;
  EmptyText().Visibility(
    plugins.empty() ? Visibility::Visible : Visibility::Collapsed);

  for (const auto& plugin: plugins) {
    StackPanel card;
    card.Style(
      Resources().Lookup(box_value(L"PluginCardStyle")).as<winrt::Microsoft::UI::Xaml::Style>());

    const auto name = PluginDisplayText(plugin.mMetadata.mPluginName);
    card.Children().Append(MakeText(name, L"BodyStrongTextBlockStyle"));
    auto details = std::format(
      _("Version {}"), PluginDisplayText(plugin.mMetadata.mPluginReadableVersion));
    if (!plugin.mMetadata.mAuthor.empty()) {
      details += std::format(
        _(" by {}"), PluginDisplayText(plugin.mMetadata.mAuthor));
    }
    auto detailsText = MakeText(details, L"CaptionTextBlockStyle");
    card.Children().Append(detailsText);

    const auto approval = approvals.find(plugin.mID);
    const bool approved = approval != approvals.end()
      && IsCoveredBy(plugin.mPermissions, approval->second);
    std::string permissions;
    if (!plugin.HasComponent()) {
      permissions = _("Adds tabs only; nothing to approve.");
    } else {
      auto status = MakeText(
        approved ? _("Approved") : _("Not approved"), L"BodyStrongTextBlockStyle");
      status.Style(Resources()
                     .Lookup(box_value(
                       approved ? L"ApprovedTextStyle" : L"NotApprovedTextStyle"))
                     .as<winrt::Microsoft::UI::Xaml::Style>());
      card.Children().Append(status);
      permissions = approved ? _("Allowed to:") : _("Asks to:");
      for (const auto& line: PermissionLines(plugin.mPermissions)) {
        permissions += "\n\u2022 " + line;
      }
    }
    card.Children().Append(MakeText(permissions, L"BodyTextBlockStyle"));

    StackPanel buttons;
    buttons.Orientation(Orientation::Horizontal);
    buttons.Spacing(8);
    if (plugin.HasComponent() && !approved) {
      Button approve;
      approve.Content(box_value(_(L"Approve\u2026")));
      approve.Style(Application::Current()
                      .Resources()
                      .Lookup(box_value(L"AccentButtonStyle"))
                      .as<winrt::Microsoft::UI::Xaml::Style>());
      approve.Click([weak = get_weak(), plugin](auto&&, auto&&) {
        if (auto self = weak.get()) {
          self->Approve(plugin);
        }
      });
      buttons.Children().Append(approve);
    }
    if (approval != approvals.end()) {
      Button revoke;
      revoke.Content(box_value(_(L"Revoke approval")));
      revoke.Click([weak = get_weak(), plugin](auto&&, auto&&) {
        if (auto self = weak.get()) {
          self->Revoke(plugin);
        }
      });
      buttons.Children().Append(revoke);
    }
    if (IsOwnInstall(plugin)) {
      Button uninstall;
      uninstall.Content(box_value(_(L"Uninstall")));
      Automation::AutomationProperties::SetName(
        uninstall, to_hstring(std::format(_("Uninstall {}"), name)));
      uninstall.Click([weak = get_weak(), plugin](auto&&, auto&&) {
        if (auto self = weak.get()) {
          self->Uninstall(plugin);
        }
      });
      buttons.Children().Append(uninstall);
    }
    if (buttons.Children().Size() > 0) {
      card.Children().Append(buttons);
    }
    list.Append(card);
    if (plugin.mID == mFocusPluginID) {
      mFocusPluginID.clear();
      card.Loaded([](auto&& sender, auto&&) {
        sender.template as<UIElement>().StartBringIntoView();
      });
    }
  }
}

OpenKneeboard::fire_and_forget PluginsSettingsPage::OnInstallClick(
  Windows::Foundation::IInspectable,
  Windows::Foundation::IInspectable) {
  co_await PickAndInstallPlugin(mKneeboard, this->XamlRoot());
}

OpenKneeboard::fire_and_forget PluginsSettingsPage::Approve(Plugin plugin) {
  co_await ApprovePluginPermissions(this->XamlRoot(), mKneeboard.get(), plugin);
}

OpenKneeboard::fire_and_forget PluginsSettingsPage::Revoke(Plugin plugin) {
  co_await RevokePluginApproval(mKneeboard.get(), plugin);
}

OpenKneeboard::fire_and_forget PluginsSettingsPage::Uninstall(Plugin plugin) {
  co_await UninstallPlugin(this->XamlRoot(), mKneeboard, plugin);
}

}// namespace winrt::OpenKneeboardApp::implementation
