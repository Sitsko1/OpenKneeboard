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

#include "FilePicker.h"
#include "Globals.h"
#include "InstallPlugin.h"

#include <OpenKneeboard/AppSettings.hpp>
#include <OpenKneeboard/Filesystem.hpp>
#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/PluginApproval.hpp>
#include <OpenKneeboard/PluginInstallText.hpp>
#include <OpenKneeboard/PluginRuntime.hpp>
#include <OpenKneeboard/PluginStore.hpp>
#include <OpenKneeboard/PluginTab.hpp>
#include <OpenKneeboard/TabsList.hpp>

#include <OpenKneeboard/utf8.hpp>

#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>

#include <filesystem>
#include <format>

using namespace OpenKneeboard;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;

namespace winrt::OpenKneeboardApp::implementation {

namespace {
// Only plugins in our own install folder can be deleted; registry-listed
// plugins belong to whatever installed them.
bool IsOwnInstall(const Plugin& plugin) {
  const auto root = Filesystem::GetInstalledPluginsDirectory();
  const auto dir = plugin.mJSONPath.parent_path();
  return !plugin.mJSONPath.empty() && dir.parent_path() == root;
}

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
  constexpr winrt::guid thisCall {
    0x6f2c1a4e,
    0x0d3b,
    0x4c8e,
    {0x9a, 0x51, 0x2e, 0x7f, 0x43, 0xb8, 0x16, 0xd2}};
  FilePicker picker(gMainWindow);
  picker.SettingsIdentifier(thisCall);
  picker.SuggestedStartLocation(FOLDERID_Downloads);
  picker.AppendFileType(_(L"OpenKneeboard plugin"), {L".OpenKneeboardPlugin"});
  const auto path = picker.PickSingleFile();
  if (!path) {
    co_return;
  }
  co_await InstallPluginFromPath(mKneeboard, this->XamlRoot(), *path);
}

OpenKneeboard::fire_and_forget PluginsSettingsPage::Approve(Plugin plugin) {
  co_await ApprovePluginPermissions(this->XamlRoot(), mKneeboard.get(), plugin);
}

OpenKneeboard::fire_and_forget PluginsSettingsPage::Revoke(Plugin plugin) {
  auto settings = mKneeboard->GetAppSettings();
  if (!settings.mPluginApprovals.erase(plugin.mID)) {
    co_return;
  }
  co_await mKneeboard->SetAppSettings(settings);
  // Saving settings doesn't reschedule plugins; this stops its back end.
  mKneeboard->GetPluginRuntime()->Reschedule();
}

OpenKneeboard::fire_and_forget PluginsSettingsPage::Uninstall(Plugin plugin) {
  const auto name = PluginDisplayText(plugin.mMetadata.mPluginName);
  ContentDialog dialog;
  dialog.XamlRoot(this->XamlRoot());
  dialog.Title(box_value(to_hstring(std::format(_("Uninstall {}?"), name))));
  dialog.Content(box_value(to_hstring(
    _("Its tabs stay in your profiles but stop working until you install it "
      "again. Data the plugin saved is kept."))));
  dialog.PrimaryButtonText(_(L"Uninstall"));
  dialog.CloseButtonText(_(L"Cancel"));
  dialog.DefaultButton(ContentDialogButton::Close);
  if (co_await dialog.ShowAsync() != ContentDialogResult::Primary) {
    co_return;
  }

  // Forget it first, so its back end stops before its files go.
  mKneeboard->GetPluginStore()->Remove(plugin.mID);
  auto settings = mKneeboard->GetAppSettings();
  if (settings.mPluginApprovals.erase(plugin.mID)) {
    co_await mKneeboard->SetAppSettings(settings);
  }
  mKneeboard->GetPluginRuntime()->Reschedule();

  // Its open tabs switch to "Plugin Not Installed".
  for (const auto& tab: mKneeboard->GetTabsList()->GetTabs()) {
    const auto pluginTab = std::dynamic_pointer_cast<PluginTab>(tab);
    if (
      pluginTab
      && std::ranges::contains(
        plugin.mTabTypes,
        pluginTab->GetPluginTabTypeID(),
        &Plugin::TabType::mID)) {
      co_await pluginTab->Reload();
    }
  }

  std::error_code ec;
  std::filesystem::remove_all(plugin.mJSONPath.parent_path(), ec);
  if (ec) {
    ContentDialog failed;
    failed.XamlRoot(this->XamlRoot());
    failed.Title(box_value(_(L"Some files were not removed")));
    failed.Content(box_value(to_hstring(std::format(
      _("OpenKneeboard no longer loads the plugin, but couldn't delete "
        "'{}': {}"),
      to_utf8(plugin.mJSONPath.parent_path().wstring()),
      ec.message()))));
    failed.CloseButtonText(_(L"OK"));
    co_await failed.ShowAsync();
  }
}

}// namespace winrt::OpenKneeboardApp::implementation
