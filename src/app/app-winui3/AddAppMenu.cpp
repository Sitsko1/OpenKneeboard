// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "AddAppMenu.h"
// clang-format on

#include "FilePicker.h"
#include "Globals.h"
#include "InstallPlugin.h"
#include "PluginActions.h"

#include <OpenKneeboard/FilePageSource.hpp>
#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/PluginInstallText.hpp>
#include <OpenKneeboard/PluginStore.hpp>
#include <OpenKneeboard/PluginTab.hpp>
#include <OpenKneeboard/TabTypes.hpp>
#include <OpenKneeboard/TabsList.hpp>

#include <OpenKneeboard/dprint.hpp>
#include <OpenKneeboard/utf8.hpp>

#include <regex>
#include <unordered_set>
#include <utility>

using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;

namespace OpenKneeboard {

namespace {

/// Copied into each coroutine: the menu can be gone before it finishes.
struct AddAppContext {
  std::function<XamlRoot()> mGetXamlRoot;
  audited_ptr<KneeboardState> mKneeboard;
  std::function<task<void>(std::vector<std::shared_ptr<ITab>>)> mAddTabs;
  /// The one the menu was opened in
  winrt::guid mProfile {};
};

/// A bound button can switch profile while the menu, a file picker or a dialog
/// is open. Returns false if it did, and the apps weren't added.
task<bool> AddTabs(AddAppContext ctx, std::vector<std::shared_ptr<ITab>> tabs) {
  if (ctx.mKneeboard->GetProfileSettings().mActiveProfile == ctx.mProfile) {
    co_await ctx.mAddTabs(tabs);
    co_return true;
  }
  for (const auto& tab: tabs) {
    co_await DiscardApp(tab);
  }
  co_await ShowSomethingChanged(ctx.mGetXamlRoot(), _("Nothing was added"));
  co_return false;
}

MenuFlyoutItem MakeItem(
  std::string_view text,
  std::string_view glyph,
  std::function<void()> onClick) {
  MenuFlyoutItem item;
  item.Text(winrt::to_hstring(text));
  if (!glyph.empty()) {
    FontIcon icon;
    icon.Glyph(winrt::to_hstring(glyph));
    // Default styles don't reach into the menu
    icon.FontFamily(Application::Current()
                      .Resources()
                      .Lookup(winrt::box_value(L"AppSymbolFontFamily"))
                      .as<Media::FontFamily>());
    item.Icon(icon);
  }
  item.Click([onClick = std::move(onClick)](auto&&, auto&&) { onClick(); });
  return item;
}

FilePicker MakePicker(KneeboardState* kneeboard) {
  FilePicker picker(gMainWindow);
  picker.SettingsIdentifier(
    kneeboard->GetProfileSettings().GetActiveProfile().mGuid);
  picker.SuggestedStartLocation(FOLDERID_Documents);
  return picker;
}

FilePicker MakeSupportedFilesPicker(KneeboardState* kneeboard) {
  auto picker = MakePicker(kneeboard);
  std::vector<std::wstring> extensions;
  for (const auto& utf8:
       FilePageSource::GetSupportedExtensions(kneeboard->GetDXResources())) {
    extensions.push_back(std::wstring {winrt::to_hstring(utf8)});
  }
  picker.AppendFileType(L"Supported files", extensions);
  for (const auto& extension: extensions) {
    picker.AppendFileType(std::format(L"{} files", extension), {extension});
  }
  return picker;
}

fire_and_forget CreatePluginTab(AddAppContext ctx, Plugin::TabType type) {
  const auto tab = co_await PluginTab::Create(
    ctx.mKneeboard->GetDXResources(),
    ctx.mKneeboard.get(),
    random_guid(),
    type.mName,
    PluginTab::Settings {.mPluginTabTypeID = type.mID});
  if (co_await AddTabs(ctx, {tab})) {
    co_await OfferToAssignPluginApps(ctx.mKneeboard, {tab->GetPersistentID()});
  }
}

template <class T>
fire_and_forget CreateFileTab(
  AddAppContext ctx,
  std::string pickerDialogTitle = {}) {
  auto picker = MakeSupportedFilesPicker(ctx.mKneeboard.get());
  if (!pickerDialogTitle.empty()) {
    picker.SetTitle(std::wstring {winrt::to_hstring(pickerDialogTitle)});
  }

  const auto files = picker.PickMultipleFiles();
  if (files.empty()) {
    co_return;
  }

  std::vector<std::shared_ptr<ITab>> newTabs;
  for (const auto& path: files) {
    // TODO (after v1.4): figure out MSVC compile errors if I move
    // `detail::make_shared()` in TabTypes.h out of the `detail`
    // sub-namespace
    newTabs.push_back(
      co_await detail::make_shared<T>(
        ctx.mKneeboard->GetDXResources(), ctx.mKneeboard.get(), path));
  }
  co_await AddTabs(ctx, newTabs);
}

fire_and_forget CreateFolderTab(AddAppContext ctx) {
  const auto folder = MakePicker(ctx.mKneeboard.get()).PickSingleFolder();
  if (!folder) {
    co_return;
  }
  co_await AddTabs(
    ctx,
    {co_await FolderTab::Create(
      ctx.mKneeboard->GetDXResources(), ctx.mKneeboard.get(), *folder)});
}

/// With a scheme, and nullopt if a web dashboard can't show it.
std::optional<std::string> GetDashboardURI(std::string address) {
  if (address.empty()) {
    return std::nullopt;
  }
  if (address.find("://") == std::string::npos) {
    address = "https://" + address;
  }
  try {
    const winrt::Windows::Foundation::Uri uri {winrt::to_hstring(address)};
    const auto scheme = fold_utf8(winrt::to_string(uri.SchemeName()));
    if (
      scheme == "https" || scheme == "http" || scheme == "file"
      || scheme == "chrome") {
      return address;
    }
  } catch (...) {}
  return std::nullopt;
}

fire_and_forget CreateBrowserTab(AddAppContext ctx) {
  TextBlock text;
  text.Text(
    _(L"A web dashboard app shows a single screen: it isn't a general-purpose "
      L"web browser. For a less limited browser, use your normal browser with "
      L"a Window Capture app."));
  text.TextWrapping(TextWrapping::Wrap);
  TextBox address;
  address.Header(winrt::box_value(_(L"Dashboard address:")));
  address.PlaceholderText(L"https://example.com");
  StackPanel layout;
  layout.Spacing(20);
  layout.Children().Append(text);
  layout.Children().Append(address);

  ContentDialog dialog;
  dialog.XamlRoot(ctx.mGetXamlRoot());
  dialog.Title(winrt::box_value(_(L"Add web dashboard")));
  dialog.Content(layout);
  dialog.PrimaryButtonText(_(L"Add dashboard"));
  dialog.CloseButtonText(_(L"Cancel"));
  dialog.DefaultButton(ContentDialogButton::Primary);
  dialog.IsPrimaryButtonEnabled(false);
  address.TextChanged(
    [weak = winrt::make_weak(dialog)](const auto& sender, auto&&) {
      if (const auto strong = weak.get()) {
        const auto value = sender.template as<TextBox>().Text();
        strong.IsPrimaryButtonEnabled(
          GetDashboardURI(winrt::to_string(value)).has_value());
      }
    });

  if (co_await dialog.ShowAsync() != ContentDialogResult::Primary) {
    co_return;
  }
  const auto uri = GetDashboardURI(winrt::to_string(address.Text()));
  if (!uri) {
    co_return;
  }

  BrowserTab::Settings settings;
  settings.mURI = *uri;
  co_await AddTabs(
    ctx,
    {co_await BrowserTab::Create(
      ctx.mKneeboard->GetDXResources(),
      ctx.mKneeboard.get(),
      random_guid(),
      {},
      settings)});
}

fire_and_forget CreateWindowCaptureTab(AddAppContext ctx) {
  winrt::OpenKneeboardApp::WindowPickerDialog picker;
  picker.XamlRoot(ctx.mGetXamlRoot());

  if (co_await picker.ShowAsync() != ContentDialogResult::Primary) {
    co_return;
  }

  const auto hwnd = reinterpret_cast<HWND>(picker.Hwnd());
  if (!hwnd) {
    co_return;
  }

  const auto windowSpec = WindowCaptureTab::GetWindowSpecification(hwnd);
  if (!windowSpec) {
    co_return;
  }

  WindowCaptureTab::MatchSpecification matchSpec {*windowSpec};

  // WPF and WindowsForms apps do not use window classes correctly
  if (
    windowSpec->mWindowClass.starts_with("HwndWrapper[")
    || windowSpec->mWindowClass.starts_with("WindowsForms")) {
    matchSpec.mMatchWindowClass = false;
    matchSpec.mMatchTitle =
      WindowCaptureTab::MatchSpecification::TitleMatchKind::Exact;
  }

  const std::unordered_set<std::string_view> alwaysMatchWindowTitle {
    // These are all `Chrome_WidgetWin_1` window classes - but matching title
    // isn't correct for *all* electron apps, e.g. title should not be matched
    // for Discord
    "RacelabApps.exe",
    // All "MainWindow"
    "iOverlay.exe",
  };

  // These are all `Chrome_WidgetWin_1` window classes - but matching title
  // isn't correct for *all* electron apps, e.g. title should not be matched
  // for Discord
  if (
    alwaysMatchWindowTitle.contains(
      windowSpec->mExecutableLastSeenPath.filename().string())) {
    matchSpec.mMatchTitle =
      WindowCaptureTab::MatchSpecification::TitleMatchKind::Exact;
  }
  // Electron apps tend to have versioned installation directories; detect,
  // and use a wildcard for the version
  if (windowSpec->mWindowClass == "Chrome_WidgetWin_1") {
    // \\\\sigh.
    matchSpec.mExecutablePathPattern = std::regex_replace(
      matchSpec.mExecutablePathPattern,
      std::regex {"\\\\app-\\d+\\.\\d+\\.\\d+\\\\([^/]+\\.exe)$"},
      "\\\\app-*\\\\\\1",
      std::regex_constants::format_sed);
  }

  co_await AddTabs(
    ctx,
    {WindowCaptureTab::Create(
      ctx.mKneeboard->GetDXResources(), ctx.mKneeboard.get(), matchSpec)});
}

// If inline, MSVC errors that the constraints are not met, even though it's
// in an `if constexpr(constraints)` block.
//
// MSVC is generally smarter, seems to be confused by coroutines.
template <class T>
task<std::shared_ptr<T>> make_tab_without_making_msvc_sad(
  const audited_ptr<DXResources>& dxr,
  KneeboardState* kbs) {
  static_assert(
    detail::
      shared_constructible_from<T, audited_ptr<DXResources>, KneeboardState*>);
  return detail::make_shared<T>(dxr, kbs);
}

fire_and_forget CreateTab(AddAppContext ctx, TabType tabType) {
  switch (tabType) {
#define IT(_label, prefix) \
  case TabType::prefix: \
    dprint("Adding " #prefix " tab"); \
    break;
    OPENKNEEBOARD_TAB_TYPES
#undef IT
    default:
      dprint("Adding tab with kind {}", std::to_underlying(tabType));
  }

  switch (tabType) {
    case TabType::Folder:
      CreateFolderTab(ctx);
      co_return;
    case TabType::SingleFile:
      CreateFileTab<SingleFileTab>(ctx);
      co_return;
    case TabType::EndlessNotebook:
      CreateFileTab<EndlessNotebookTab>(ctx, _("Open Template"));
      co_return;
    case TabType::WindowCapture:
      CreateWindowCaptureTab(ctx);
      co_return;
    case TabType::Browser:
      CreateBrowserTab(ctx);
      co_return;
  }
#define IT(_, type) \
  if (tabType == TabType::type) { \
    if constexpr ( \
      detail::shared_constructible_from< \
        type##Tab, \
        audited_ptr<DXResources>, \
        KneeboardState*>) { \
      auto tab = co_await make_tab_without_making_msvc_sad<type##Tab>( \
        ctx.mKneeboard->GetDXResources(), ctx.mKneeboard.get()); \
      co_await AddTabs(ctx, {std::static_pointer_cast<ITab>(tab)}); \
      co_return; \
    } else { \
      throw std::logic_error( \
        std::format("Don't know how to construct {}Tab", #type)); \
    } \
  }
  OPENKNEEBOARD_TAB_TYPES
#undef IT
  throw std::logic_error(
    std::format("Unhandled tab type: {}", static_cast<uint8_t>(tabType)));
}

constexpr auto PluginGlyph = "\uea86";// puzzle

MenuFlyoutItem MakePluginTabItem(
  const AddAppContext& ctx,
  const Plugin::TabType& type,
  std::string_view label) {
  return MakeItem(
    label, PluginGlyph, [ctx, type]() { CreatePluginTab(ctx, type); });
}

fire_and_forget RunInstallPlugin(AddAppContext ctx) {
  co_await PickAndInstallPlugin(ctx.mKneeboard, ctx.mGetXamlRoot());
}

fire_and_forget RunUninstallPlugin(AddAppContext ctx, Plugin plugin) {
  co_await UninstallPlugin(ctx.mGetXamlRoot(), ctx.mKneeboard, plugin);
}

fire_and_forget RunShowPluginPermissions(AddAppContext ctx, Plugin plugin) {
  co_await ShowPluginPermissions(ctx.mGetXamlRoot(), ctx.mKneeboard, plugin);
}

fire_and_forget RunRestoreApp(AddAppContext ctx, winrt::guid app) {
  co_await RestoreApps(ctx.mGetXamlRoot(), ctx.mKneeboard, {app}, ctx.mProfile);
}

fire_and_forget RunDeleteRemovedApp(AddAppContext ctx, winrt::guid app) {
  co_await DeleteRemovedApp(
    ctx.mGetXamlRoot(), ctx.mKneeboard, app, ctx.mProfile);
}

MenuFlyoutSubItem MakeInstalledPluginsMenu(
  const AddAppContext& ctx,
  const std::vector<Plugin>& plugins) {
  MenuFlyoutSubItem ret;
  ret.Text(_(L"Installed plugins"));
  for (const auto& plugin: plugins) {
    MenuFlyoutSubItem item;
    item.Text(
      winrt::to_hstring(PluginDisplayText(plugin.mMetadata.mPluginName)));
    for (const auto& type: plugin.mTabTypes) {
      item.Items().Append(
        MakePluginTabItem(ctx, type, std::format(_("Add {}"), type.mName)));
    }
    item.Items().Append(MenuFlyoutSeparator {});
    item.Items().Append(
      MakeItem(_("Permissions\u2026"), "\ue8d7", [ctx, plugin]() {
        RunShowPluginPermissions(ctx, plugin);
      }));
    if (IsOwnInstall(plugin)) {
      item.Items().Append(
        MakeItem(_("Uninstall\u2026"), "\ue74d", [ctx, plugin]() {
          RunUninstallPlugin(ctx, plugin);
        }));
    }
    ret.Items().Append(item);
  }
  return ret;
}

MenuFlyoutSubItem MakeRemovedAppsMenu(
  const AddAppContext& ctx,
  const std::vector<nlohmann::json>& apps) {
  MenuFlyoutSubItem ret;
  ret.Text(_(L"Removed apps"));
  for (const auto& app: apps) {
    const auto id = GetSavedAppID(app);
    if (id == winrt::guid {}) {
      continue;
    }
    MenuFlyoutSubItem item;
    item.Text(winrt::to_hstring(GetSavedAppTitle(app)));
    item.Items().Append(MakeItem(
      _("Restore"), "\ue7a7", [ctx, id]() { RunRestoreApp(ctx, id); }));
    item.Items().Append(
      MakeItem(_("Delete settings\u2026"), "\ue74d", [ctx, id]() {
        RunDeleteRemovedApp(ctx, id);
      }));
    ret.Items().Append(item);
  }
  return ret;
}

void FillItems(
  const winrt::Windows::Foundation::Collections::IVector<MenuFlyoutItemBase>&
    items,
  AddAppContext ctx) {
  ctx.mProfile = ctx.mKneeboard->GetProfileSettings().mActiveProfile;
  // The page can be gone by the time there's something to say
  ctx.mGetXamlRoot = [root = ctx.mGetXamlRoot()]() { return root; };
  items.Clear();
#define IT(label, name) \
  items.Append(MakeItem(label, name##Tab::GetStaticGlyph(), [ctx]() { \
    CreateTab(ctx, TabType::name); \
  }));
  OPENKNEEBOARD_TAB_TYPES
#undef IT
  items.Append(MenuFlyoutSeparator {});

  const auto plugins = ctx.mKneeboard->GetPluginStore()->GetPlugins();
  for (const auto& plugin: plugins) {
    for (const auto& type: plugin.mTabTypes) {
      items.Append(MakePluginTabItem(ctx, type, type.mName));
    }
  }
  items.Append(MakeItem(
    _("Install a plugin\u2026"), "\ue710", [ctx]() { RunInstallPlugin(ctx); }));
  if (!plugins.empty()) {
    items.Append(MakeInstalledPluginsMenu(ctx, plugins));
  }
  if (
    const auto menu = MakeRemovedAppsMenu(
      ctx, ctx.mKneeboard->GetKneeboards().mApps.mRemovedApps);
    menu.Items().Size() > 0) {
    items.Append(menu);
  }
}

}// namespace

void FillAddAppMenu(
  MenuFlyout flyout,
  std::function<XamlRoot()> getXamlRoot,
  audited_ptr<KneeboardState> kneeboard,
  std::function<task<void>(std::vector<std::shared_ptr<ITab>>)> addTabs) {
  const AddAppContext ctx {
    std::move(getXamlRoot), std::move(kneeboard), std::move(addTabs)};
  // Not empty: a flyout without items doesn't open
  FillItems(flyout.Items(), ctx);
  flyout.Opening([ctx](const auto& sender, auto&&) {
    FillItems(sender.template as<MenuFlyout>().Items(), ctx);
  });
}

task<bool> ChooseAnotherFile(
  audited_ptr<KneeboardState> kneeboard,
  std::shared_ptr<ITab> tab) {
  // A bound button can switch profile while the picker is open
  const auto isInProfile = [&]() {
    return std::ranges::contains(kneeboard->GetTabsList()->GetTabs(), tab);
  };
  if (const auto folder = std::dynamic_pointer_cast<FolderTab>(tab)) {
    const auto path = MakePicker(kneeboard.get()).PickSingleFolder();
    if (!path) {
      co_return true;
    }
    if (!isInProfile()) {
      co_return false;
    }
    co_await folder->SetPath(*path);
  } else {
    const auto file = std::dynamic_pointer_cast<SingleFileTab>(tab);
    const auto notebook = std::dynamic_pointer_cast<EndlessNotebookTab>(tab);
    if (!(file || notebook)) {
      co_return true;
    }
    const auto path =
      MakeSupportedFilesPicker(kneeboard.get()).PickSingleFile();
    if (!path) {
      co_return true;
    }
    if (!isInProfile()) {
      co_return false;
    }
    if (file) {
      co_await file->SetPath(*path);
    } else {
      co_await notebook->SetPath(*path);
    }
  }
  // Changing the path doesn't save it
  tab->evSettingsChangedEvent.Emit();
  co_return true;
}

}// namespace OpenKneeboard
