// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
// clang-format off
#include "pch.h"
#include "MainWindow.xaml.h"
#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif
// clang-format on

#include "App.xaml.h"
#include "AppPage.xaml.h"
#include "AssignAppsPage.xaml.h"
#include "CheckDCSHooks.h"
#include "CheckForUpdates.h"
#include "Globals.h"
#include "InstallPlugin.h"
#include "KneeboardLayoutPage.xaml.h"
#include "KneeboardPage.xaml.h"
#include "TabPage.xaml.h"

#include <OpenKneeboard/APIEvent.hpp>
#include <OpenKneeboard/DXResources.hpp>
#include <OpenKneeboard/Elevation.hpp>
#include <OpenKneeboard/Filesystem.hpp>
#include <OpenKneeboard/GetMainHWND.hpp>
#include <OpenKneeboard/ITab.hpp>
#include <OpenKneeboard/InterprocessRenderer.hpp>
#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/KneeboardView.hpp>
#include <OpenKneeboard/LaunchURI.hpp>
#include <OpenKneeboard/SHM/ActiveConsumers.hpp>
#include <OpenKneeboard/TabView.hpp>
#include <OpenKneeboard/TabletInputAdapter.hpp>
#include <OpenKneeboard/TabsList.hpp>
#include <OpenKneeboard/TryEnqueue.hpp>
#include <OpenKneeboard/Win32.hpp>

#include <OpenKneeboard/config.hpp>
#include <OpenKneeboard/dprint.hpp>
#include <OpenKneeboard/json.hpp>
#include <OpenKneeboard/scope_exit.hpp>
#include <OpenKneeboard/task/resume_after.hpp>
#include <OpenKneeboard/task/resume_on_signal.hpp>
#include <OpenKneeboard/tracing.hpp>
#include <OpenKneeboard/version.hpp>

#include <shims/winrt/Microsoft.UI.Interop.h>

#include <Shellapi.h>

#include <winrt/Microsoft.UI.Windowing.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Microsoft.UI.Xaml.Media.Animation.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Windows.ApplicationModel.Core.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.Xaml.Interop.h>
#include <winrt/Windows.UI.Xaml.h>

#include <wil/resource.h>

#include <microsoft.ui.xaml.window.h>

#include <algorithm>
#include <fstream>
#include <mutex>

using namespace winrt;
using namespace winrt::Microsoft::UI::Xaml;
using namespace ::OpenKneeboard;

namespace winrt::OpenKneeboardApp::implementation {

namespace {
/// Not `GetCurrentTab()`: that's the sub-tab while the app's contents are open
std::shared_ptr<ITab> GetCurrentApp(const KneeboardView& view) {
  const auto tabView = view.GetCurrentTabView();
  return tabView ? tabView->GetRootTab().lock() : nullptr;
}

template <class... Pages>
bool IsAnyOf(const winrt::Windows::UI::Xaml::Interop::TypeName& page) {
  return ((page.Name == xaml_typename<Pages>().Name) || ...);
}
}// namespace

MainWindow::MainWindow() : mDXR(gDXResources) {
  InitializeComponent();

  {
    auto ref = get_strong();
    winrt::check_hresult(ref.as<IWindowNative>()->get_WindowHandle(&mHwnd));
    gMainWindow = mHwnd;
  }

  Title(L"OpenKneeboard");
  ExtendsContentIntoTitleBar(true);
  SetTitleBar(AppTitleBar());
  Closed([this](const auto&, const auto&) { this->TriggerApplicationExit(); });

  auto bigIcon = LoadImageW(
    GetModuleHandleW(nullptr),
    L"appIcon",
    IMAGE_ICON,
    GetSystemMetrics(SM_CXICON),
    GetSystemMetrics(SM_CYICON),
    0);
  SendMessage(mHwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(bigIcon));
  auto smallIcon = LoadImageW(
    GetModuleHandleW(nullptr),
    L"appIcon",
    IMAGE_ICON,
    GetSystemMetrics(SM_CXSMICON),
    GetSystemMetrics(SM_CYSMICON),
    0);
  SendMessage(
    mHwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
}

task<void> MainWindow::Init() {
  mKneeboard = co_await KneeboardState::Create(mHwnd, mDXR);
  gKneeboard = mKneeboard;

  Frame().Navigate(xaml_typename<HomePage>());

  const auto updateAppPage = [](auto self) { self->UpdateAppPage(); }
    | bind_refs_front(this) | bind_winrt_context(mUIThread);
  AddEventListener(
    mKneeboard->GetAppWindowView()->evCurrentTabChangedEvent, updateAppPage);
  AddEventListener(
    mKneeboard->GetTabsList()->evTabsChangedEvent, updateAppPage);
  if (!IsElevated()) {
    AddEventListener(mKneeboard->evGameChangedEvent, [this](DWORD pid, auto) {
      if (pid) {
        // While OpenXR will create an elevated consumer, for injection-based
        // approaches, injection will fail, so we need to catch them here
        this->ShowWarningIfElevated(pid);
      }
    });
  }

  AddEventListener(
    mKneeboard->evAPIEvent, std::bind_front(&MainWindow::OnAPIEvent, this));

  RootGrid().Loaded([this](const auto&, const auto&) { this->OnLoaded(); });

  auto settings = mKneeboard->GetAppSettings();
  if (settings.mWindowRect) {
    auto rect = *settings.mWindowRect;
    if (
      MonitorFromPoint({rect.left, rect.top}, MONITOR_DEFAULTTONULL)
      && MonitorFromPoint({rect.right, rect.bottom}, MONITOR_DEFAULTTONULL)) {
      SetWindowPos(
        mHwnd,
        NULL,
        rect.left,
        rect.top,
        rect.right - rect.left,
        rect.bottom - rect.top,
        0);
    }
  }

  const auto hwndMappingName =
    std::format("Local\\{}.hwnd", ProjectReverseDomainA);
  // Initially leak for the duration of the app
  auto hwndFile = Win32::UTF8::CreateFileMapping(
    INVALID_HANDLE_VALUE,
    nullptr,
    PAGE_READWRITE,
    /* high bits of size = */ 0,
    sizeof(MainWindowInfo),
    hwndMappingName);
  if (hwndFile.has_value()) {
    mHwndFile = std::move(hwndFile).value();
  } else {
    OPENKNEEBOARD_BREAK;
    dprint.Error(
      "Failed to open hwnd file: {} {:#010x}",
      hwndMappingName,
      static_cast<uint32_t>(hwndFile.error()));
    co_return;
  }
  void* mapping = MapViewOfFile(
    mHwndFile.get(), FILE_MAP_WRITE, 0, 0, sizeof(MainWindowInfo));
  *reinterpret_cast<MainWindowInfo*>(mapping) = {
    .mHwnd = mHwnd,
    .mVersion =
      {Version::Major, Version::Minor, Version::Patch, Version::Build},
  };
  UnmapViewOfFile(mapping);

  UpdateTitleBarMargins(nullptr, nullptr);

  RegisterURIHandler(SpecialURIs::Scheme, [this](auto uri) {
    this->LaunchOpenKneeboardURI(uri);
  });

  mProfileSwitcher = this->ProfileSwitcher();
  this->UpdateProfileSwitcherVisibility();
  AddEventListener(
    mKneeboard->evProfileSettingsChangedEvent,
    std::bind_front(&MainWindow::UpdateProfileSwitcherVisibility, this));
  const auto updateKneeboardPage =
    [](auto self) { self->UpdateKneeboardPage(); } | bind_refs_front(this)
    | bind_winrt_context(mUIThread);
  AddEventListener(mKneeboard->evSettingsChangedEvent, updateKneeboardPage);
  AddEventListener(
    mKneeboard->evCurrentProfileChangedEvent, updateKneeboardPage);
}

task<void> MainWindow::FrameLoop() {
  // If something goes wrong, crash immediately, instead of when closing the
  // app
  co_await this_task::fatal_on_uncaught_exception();

  const auto stop = mFrameLoopStopSource.get_token();
  constexpr auto NanosPerFrame =
    std::chrono::nanoseconds(static_cast<int64_t>(1e9) / FramesPerSecond);
  using HighResolutionTimerTick =
    std::chrono::duration<int64_t, std::ratio<1, 1'0'000'000>>;

  const wil::unique_event timer {CreateWaitableTimerExW(
    nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)};

  while (!stop.stop_requested()) {
    const auto start = std::chrono::steady_clock::now();
    const auto nextGoal = start + NanosPerFrame;

    co_await this->FrameTick(nextGoal);

    const auto wait = nextGoal - std::chrono::steady_clock::now();
    if (wait <= decltype(wait)::zero()) {
      TraceLoggingWrite(
        gTraceProvider, "MainWindow::FrameLoop()/FrameDurationExceeded");
      continue;
    }
    const LARGE_INTEGER waitTime {
      .QuadPart =
        -std::chrono::duration_cast<HighResolutionTimerTick>(wait).count()};
    if (!SetWaitableTimer(timer.get(), &waitTime, 0, nullptr, nullptr, 0)) {
      dprint.Error(
        "Failed to set frame timer: {}",
        winrt::hresult(HRESULT_FROM_WIN32(GetLastError())));
      co_return;
    }
    TraceLoggingWrite(
      gTraceProvider,
      "MainWindow::FrameLoop()/WaitStart",
      TraceLoggingValue(waitTime.QuadPart, "interval"));
    if (!co_await OpenKneeboard::resume_on_signal(timer.get(), stop)) {
      co_return;
    }
    TraceLoggingWrite(gTraceProvider, "MainWindow::FrameLoop()/WaitComplete");
  }
  co_return;
}

void MainWindow::CheckForElevatedConsumer() {
  if (IsElevated()) {
    return;
  }

  const auto pid = SHM::ActiveConsumers::Get().mElevatedConsumerProcessID;
  if (!pid) {
    return;
  }

  ShowWarningIfElevated(pid);
}

OpenKneeboard::fire_and_forget MainWindow::ShowWarningIfElevated(DWORD pid) {
  if (pid == mElevatedConsumerProcessID) {
    co_return;
  }

  co_await winrt::resume_background();

  std::filesystem::path path;
  {
    winrt::handle handle {
      OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, false, pid)};
    if (!handle) {
      co_return;
    }
    if (!IsElevated(handle.get())) {
      co_return;
    }

    wchar_t buf[MAX_PATH];
    auto size = static_cast<DWORD>(std::size(buf));
    if (!QueryFullProcessImageNameW(handle.get(), 0, buf, &size)) {
      co_return;
    }
    path = std::wstring_view {buf, size};
  }

  mElevatedConsumerProcessID = pid;

  co_await mUIThread;

  const auto message = std::format(
    _(L"'{}' (process {}) is running elevated; this WILL cause "
      L"problems.\n\nIt "
      L"is STRONGLY recommended that you do not run games elevated.\n\n"
      L"Running games as administrator is unsupported;\n"
      L"DO NOT ASK FOR HELP AND DO NOT REPORT ANY BUGS."),
    path.filename().wstring(),
    pid);

  ContentDialog dialog;
  dialog.XamlRoot(Navigation().XamlRoot());

  dialog.Title(box_value(to_hstring(_(L"Game is running as administrator"))));
  dialog.Content(box_value(message));
  dialog.PrimaryButtonText(_(L"OK"));
  dialog.DefaultButton(ContentDialogButton::Primary);

  dprint.Warning(
    "Showing game elevation warning dialog for PID {} ({})",
    pid,
    path.filename().string());
  co_await dialog.ShowAsync();
  dprint("Game elevation warning dialog closed.");
}

task<void> MainWindow::FrameTick(
  std::chrono::steady_clock::time_point nextFrameAt) {
  TraceLoggingActivity<gTraceProvider> activity;
  // Including the build number just to make sure it's in every trace
  TraceLoggingWriteStart(
    activity, "FrameTick", TraceLoggingValue(Version::Build, "BuildNumber"));
  // Runs before the re-entrancy and kneeboard-lock early returns so a busy or
  // re-entered tick still stamps the heartbeat; moving it below them would make
  // a busy app look dead to the layer's watchdog.
  if (auto ipc = mKneeboard->GetInterprocessRenderer()) {
    ipc->Heartbeat();
  }
  // Some Microsoft components have a habit of re-entering the Windows message
  // loop from unreasonable places, e.g.:
  // - Webp Image Extensions re-enters the loop from
  //   IWICImagingFactory::CreateDecoder() and friends
  // - Windows.Data.Pdf.PdfDocument re-enters the loop from its' destructor
  const std::unique_lock recursiveFrameLock(mFrameInProgress, std::try_to_lock);
  if (!recursiveFrameLock) {
    co_return;
  }

  std::shared_lock kbLock(*mKneeboard, std::try_to_lock);
  if (!kbLock.owns_lock()) {
    TraceLoggingWriteStop(
      activity,
      "FrameTick",
      TraceLoggingValue("could not acquire kneeboard lock", "Result"));
    co_return;
  }
  TraceLoggingWriteTagged(activity, "Acquired shared kneeboard locked");

  this->CheckForElevatedConsumer();
  OPENKNEEBOARD_TraceLoggingScope("evFrameTimerPreEvent.emit()");
  mKneeboard->evFrameTimerPreEvent.Emit();
  TraceLoggingWriteTagged(activity, "Prepared to render");
  bool repainted = false;
  if (mKneeboard->IsRepaintNeeded()) {
    const std::unique_lock dxLock(*mDXR);
    TraceLoggingWriteTagged(activity, "DX locked");
    OPENKNEEBOARD_TraceLoggingCoro("Paint");
    if (auto ipc = mKneeboard->GetInterprocessRenderer()) {
      co_await ipc->RenderNow();
    }
    auto page = Frame().Content();
    if (const auto appPage = page.try_as<OpenKneeboardApp::AppPage>()) {
      page = get_self<AppPage>(appPage)->GetPreview();
    }
    if (auto tab = page.try_as<OpenKneeboardApp::TabPage>()) {
      co_await get_self<TabPage>(tab)->PaintNow();
    }
    mKneeboard->Repainted();
    repainted = true;
  }

  TraceLoggingWriteStop(
    activity, "FrameTick", TraceLoggingValue(repainted, "Repainted"));
  {
    OPENKNEEBOARD_TraceLoggingScope("evFrameTimerPostEvent.emit()");
    mKneeboard->evFrameTimerPostEvent.Emit(
      repainted ? FramePostEventKind::WithRepaint
                : FramePostEventKind::WithoutRepaint);
  }
  kbLock.unlock();

  // Finish any pending UI stuff
  co_await wil::resume_foreground(this->DispatcherQueue());
  if (mFrameLoopStopSource.stop_requested()) {
    co_return;
  }
  co_await mKneeboard->FlushOrderedEventQueue(nextFrameAt);
}

OpenKneeboard::fire_and_forget MainWindow::OnLoaded() {
  // WinUI3 gives us the spinning circle for a long time...
  SetCursor(LoadCursorW(NULL, IDC_ARROW));

  this->Show();
  // Not active yet if it starts minimized, or behind another window
  Activated([this](const auto&, const WindowActivatedEventArgs& args) {
    if (args.WindowActivationState() != WindowActivationState::Deactivated) {
      this->FocusContent();
    }
  });
  this->FocusContent();
  SetWindowSubclass(
    mHwnd, &MainWindow::SubclassProc, 0, reinterpret_cast<DWORD_PTR>(this));

  mWinEventHook.reset(SetWinEventHook(
    EVENT_SYSTEM_FOREGROUND,
    EVENT_SYSTEM_FOREGROUND,
    NULL,
    &MainWindow::WinEventProc,
    0,
    0,
    WINEVENT_OUTOFCONTEXT));
  mKneeboard->NotifyAppWindowIsForeground(GetForegroundWindow() == mHwnd);

  co_await this->WriteInstanceData();

  auto xamlRoot = this->Content().XamlRoot();
  mFrameLoop = this->FrameLoop();

  const auto updateResult =
    co_await CheckForUpdates(UpdateCheckType::Automatic, xamlRoot);
  if (updateResult == UpdateResult::InstallingUpdate) {
    co_return;
  }
  if (mKneeboard) {
    co_await InstallPlugin(mKneeboard, xamlRoot, GetCommandLineW());
  }

  co_await CheckAllDCSHooks(xamlRoot);
}

void MainWindow::WinEventProc(
  HWINEVENTHOOK,
  DWORD event,
  HWND hwnd,
  LONG /*idObject*/,
  LONG /*idChild*/,
  DWORD /*idEventThread*/,
  DWORD /*dwmsEventTime*/) {
  if (event != EVENT_SYSTEM_FOREGROUND) {
    return;
  }

  auto kneeboard = gKneeboard.lock();
  if (!kneeboard) {
    return;
  }
  kneeboard->NotifyAppWindowIsForeground(hwnd == gMainWindow);
}

task<void> MainWindow::WriteInstanceData() {
  const auto path = MainWindow::GetInstanceDataPath();
  const bool uncleanShutdown = std::filesystem::exists(path);

  auto f = std::ofstream(path, std::ios::binary | std::ios::trunc);
  f << std::format(
    "PID\t{}\n"
    "HWND\t{}\n"
    "Mailslot\t{}\n"
    "StartTime\t{}\n"
    "Elevated\t{}\n",
    GetCurrentProcessId(),
    reinterpret_cast<uint64_t>(mHwnd),
    to_utf8(APIEvent::GetMailslotPath()),
    std::chrono::system_clock::now(),
    IsElevated())
    << std::endl;

  if (!uncleanShutdown) {
    co_return;
  }

  if (IsElevated()) {
    dprint("Ignoring unclean shutdown because running as administrator");
    co_return;
  }

  if (IsDebuggerPresent()) {
    dprint("Ignoring unclean shutdown because a debugger is attached");
    co_return;
  }

  DWORD ignoreUncleanShutdowns = 0;
  DWORD dataSize = sizeof(ignoreUncleanShutdowns);
  RegGetValueW(
    HKEY_CURRENT_USER,
    RegistrySubKey,
    L"IgnoreUncleanShutdowns",
    RRF_RT_DWORD,
    nullptr,
    &ignoreUncleanShutdowns,
    &dataSize);

  if (ignoreUncleanShutdowns) {
    co_return;
  }

  ContentDialog dialog;
  dialog.XamlRoot(Navigation().XamlRoot());
  dialog.Title(box_value(to_hstring(_(L"OpenKneeboard did not exit cleanly"))));
  dialog.Content(
    box_value(to_hstring(_(L"Would you like to report a crash or freeze?"))));
  dialog.PrimaryButtonText(_(L"Yes"));
  dialog.SecondaryButtonText(_(L"Never ask me again"));
  dialog.CloseButtonText(_(L"No"));
  dialog.DefaultButton(ContentDialogButton::Primary);

  const auto result = co_await dialog.ShowAsync();

  if (result == ContentDialogResult::Primary) {
    co_await LaunchURI("https://go.openkneeboard.com/unclean-exit");
    co_return;
  }

  if (result != ContentDialogResult::Secondary) {
    co_return;
  }

  ignoreUncleanShutdowns = 1;
  RegSetKeyValueW(
    HKEY_CURRENT_USER,
    RegistrySubKey,
    L"IgnoreUncleanShutdowns",
    REG_DWORD,
    &ignoreUncleanShutdowns,
    sizeof(ignoreUncleanShutdowns));
}

MainWindow::~MainWindow() {
  dprint("{}", __FUNCTION__);
  gMainWindow = {};
}

OpenKneeboard::fire_and_forget MainWindow::UpdateProfileSwitcherVisibility() {
  co_await mUIThread;
  // As of Windows App SDK v1.1.4, changing the visibility and signalling the
  // bound property changed doesn't correctly update the navigation view, even
  // if UpdateLayout() is also called, so we need to manually add/remove the
  // item

  std::wstring title(L"OpenKneeboard");

  const scope_exit setTitle([&title, this]() {
    if (IsElevated()) {
      title += L" [Administrator]";
    }

    if (!Version::IsStableRelease) {
      if (Version::IsTaggedVersion) {
        title += std::format(L" - PRERELEASE {}", to_hstring(Version::TagName));
      } else if (Version::IsGithubActionsBuild) {
        title += std::format(L" - UNRELEASED VERSION #GHA{}", Version::Build);
      } else {
        title += L" - LOCAL DEVELOPMENT BUILD";
      }
    }

    Title(title);
    AppTitle().Text(title);
  });

  const auto settings = mKneeboard->GetProfileSettings();
  if (!settings.mEnabled) {
    Navigation().PaneCustomContent({nullptr});
    co_return;
  }
  Navigation().PaneCustomContent(mProfileSwitcher);

  auto uiProfiles = ProfileSwitcherFlyout().Items();
  uiProfiles.Clear();
  for (const auto& profile: settings.GetSortedProfiles()) {
    ToggleMenuFlyoutItem item;
    auto wname = to_hstring(profile.mName);
    item.Text(wname);
    uiProfiles.Append(item);

    auto weakItem = make_weak(item);
    item.Click(
      [](auto self, auto item, auto profile) -> OpenKneeboard::fire_and_forget {
        auto settings = self->mKneeboard->GetProfileSettings();
        if (settings.mActiveProfile == profile.mGuid) {
          item.IsChecked(true);
          co_return;
        }


        settings.mActiveProfile = profile.mGuid;
        co_await self->mKneeboard->SetProfileSettings(settings);
      } | bind_refs_front(this, item)
        | bind_front(profile) | drop_winrt_event_args());

    if (profile.mGuid == settings.mActiveProfile) {
      item.IsChecked(true);
      ProfileSwitcherLabel().Text(wname);

      const auto description =
        std::format(_(L"Switch profiles - current is '{}'"), wname);
      Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(
        ProfileSwitcher(), description);
      ToolTip tooltip;
      tooltip.Content(box_value(description));
      ToolTipService::SetToolTip(ProfileSwitcher(), tooltip);
      title += std::format(L" - {}", wname);
    }
  }

  uiProfiles.Append(MenuFlyoutSeparator {});
  MenuFlyoutItem settingsItem;
  settingsItem.Text(_(L"Edit profiles..."));
  settingsItem.Click([this](const auto&, const auto&) {
    this->OpenPage(xaml_typename<ProfilesPage>());
  });
  uiProfiles.Append(settingsItem);
}

void MainWindow::UpdateTitleBarMargins(
  const IInspectable&,
  const IInspectable&) noexcept {
  auto titleBarMargin = AppTitleBar().Margin();
  auto titleMargin = AppTitle().Margin();

  const auto displayMode = Navigation().DisplayMode();
  const auto buttonWidth = Navigation().CompactPaneLength();

  titleBarMargin.Left = buttonWidth;
  titleMargin.Left = 4;

  if (displayMode == NavigationViewDisplayMode::Minimal) {
    titleBarMargin.Left = buttonWidth * 2;
  } else if (
    displayMode == NavigationViewDisplayMode::Expanded
    && !Navigation().IsPaneOpen()) {
    titleMargin.Left = 24;
  }

  AppTitleBar().Margin(titleBarMargin);
  AppTitle().Margin(titleMargin);
}

void MainWindow::SaveWindowPosition() {
  const bool isMinimized = IsIconic(mHwnd);
  if (isMinimized) {
    return;
  }

  WINDOWPLACEMENT placement {.length = sizeof(WINDOWPLACEMENT)};
  GetWindowPlacement(mHwnd, &placement);
  if (placement.showCmd == SW_SHOWMAXIMIZED) {
    return;
  }

  // Don't use rect from `placement` as that's workspace coords,
  // but we want screen coords
  RECT windowRect {};
  if (!GetWindowRect(mHwnd, &windowRect)) {
    return;
  }

  mWindowPosition = windowRect;
}

OpenKneeboard::task<void> MainWindow::DisposeAsync() noexcept {
  auto self = get_strong();
  OPENKNEEBOARD_TraceLoggingScope("MainWindow::DisposeAsync()");

  const auto disposing = co_await mDisposal.StartOnce();
  if (!disposing) {
    co_return;
  }

  self->RemoveAllEventListeners();
  if (
    const auto kneeboardPage =
      Frame().Content().try_as<OpenKneeboardApp::KneeboardPage>()) {
    get_self<KneeboardPage>(kneeboardPage)->SaveEditedText();
  } else if (
    const auto layoutPage =
      Frame().Content().try_as<OpenKneeboardApp::KneeboardLayoutPage>()) {
    get_self<KneeboardLayoutPage>(layoutPage)->SaveEditedText();
  } else if (
    const auto appPage =
      Frame().Content().try_as<OpenKneeboardApp::AppPage>()) {
    get_self<AppPage>(appPage)->SaveEditedText();
  }
  mWinEventHook.reset();
  // TODO: a lot of this should be moved to the Application class.
  dprint("Removing instance data...");
  try {
    std::filesystem::remove(MainWindow::GetInstanceDataPath());
  } catch (const std::filesystem::filesystem_error&) {}
  gShuttingDown = true;

  dprint("Stopping frame loop...");
  self->mFrameLoopStopSource.request_stop();
  if (self->mFrameLoop) {
    co_await std::move(self->mFrameLoop).value();
  }

  // It holds the lock until it's done, and needs this thread and the input
  // devices. `try_lock()` would succeed: that's recursive.
  dprint("Waiting for any profile that's loading...");
  while (!std::shared_lock {*mKneeboard, std::try_to_lock}.owns_lock()) {
    co_await resume_after(std::chrono::milliseconds(10));
  }

  // Everything else in the event queue is dropped: it could show a dialog, or
  // load another profile
  dprint("Saving kneeboard changes...");
  co_await mKneeboard->FinishKneeboardChanges();

  if (mWindowPosition) {
    dprint("Saving window position");
    auto settings = mKneeboard->GetAppSettings();
    settings.mWindowRect = *mWindowPosition;
    co_await mKneeboard->SetAppSettings(settings);
  }

  dprint("Releasing kneeboard resources tied to hwnd");
  co_await self->mKneeboard->ReleaseHwndResources();

  dprint("Removing window subclass");
  RemoveWindowSubclass(self->mHwnd, &MainWindow::SubclassProc, 0);

  dprint("Stopping event system...");
  {
    auto event = Win32::CreateEvent(nullptr, TRUE, FALSE, nullptr);
    if (!event) {
      fatal_with_hresult(event.error());
    }
    EventBase::Shutdown(event->get());
    co_await winrt::resume_on_signal(event->get());
  }
  dprint("Waiting for UI thread");

  co_await self->mUIThread;

  dprint("Cleaning up kneeboard");

  co_await mKneeboard->DisposeAsync();

  self->mKneeboard = {};
  self->mDXR = nullptr;
}

void MainWindow::TriggerApplicationExit() {
  TryEnqueue(this->DispatcherQueue(), []() -> task<void> {
    auto app = winrt::Microsoft::UI::Xaml::Application::Current().as<App>();
    co_await app.as<App>()->CleanupAndExitAsync();
  });
}

void MainWindow::UpdateAppPage() {
  const auto content = Frame().Content();
  const auto page = content.try_as<OpenKneeboardApp::AppPage>();
  const auto fullSize = content.try_as<OpenKneeboardApp::TabPage>();
  if (!(page || fullSize)) {
    this->ForgetMissingPages();
    return;
  }
  const auto shown = page ? get_self<AppPage>(page)->GetAppID()
                          : get_self<TabPage>(fullSize)->GetAppID();
  if (!std::ranges::contains(
        mKneeboard->GetTabsList()->GetTabs(), shown, &ITab::GetRuntimeID)) {
    this->LeavePage(xaml_typename<AppsPage>());
    return;
  }
  // Also after going to the next app, which may be the one to go back to
  const scope_exit forget([this]() { this->ForgetMissingPages(); });

  const auto current = GetCurrentApp(*mKneeboard->GetAppWindowView());
  if (!current || current->GetRuntimeID() == shown) {
    return;
  }
  // The next app, not a page to go back from
  Frame().Navigate(
    Frame().CurrentSourcePageType(),
    box_value(current->GetRuntimeID().GetTemporaryValue()),
    Microsoft::UI::Xaml::Media::Animation::SuppressNavigationTransitionInfo {});
  Frame().BackStack().RemoveAtEnd();
}

void MainWindow::UpdateKneeboardPage() {
  const auto content = Frame().Content();
  const auto page = content.try_as<OpenKneeboardApp::KneeboardPage>();
  const auto layout = content.try_as<OpenKneeboardApp::KneeboardLayoutPage>();
  const auto assign = content.try_as<OpenKneeboardApp::AssignAppsPage>();
  if (
    (page && get_self<KneeboardPage>(page)->IsGone())
    || (layout && get_self<KneeboardLayoutPage>(layout)->IsGone())) {
    this->LeavePage(xaml_typename<OpenKneeboardApp::KneeboardsPage>());
    return;
  }
  if (assign && get_self<AssignAppsPage>(assign)->IsGone()) {
    this->LeavePage(xaml_typename<AppsPage>());
    return;
  }
  this->ForgetMissingPages();
}

void MainWindow::LeavePage(
  const winrt::Windows::UI::Xaml::Interop::TypeName& list) {
  Frame().Navigate(list);
  Frame().BackStack().RemoveAtEnd();
  this->ForgetMissingPages();
}

void MainWindow::ForgetMissingPages() {
  const auto tabs = mKneeboard->GetTabsList()->GetTabs();
  const auto views = mKneeboard->GetViewsSettings().mViews;
  const auto isMissing = [&](const PageStackEntry& entry) {
    if (
      IsAnyOf<OpenKneeboardApp::AppPage, OpenKneeboardApp::TabPage>(
        entry.SourcePageType())) {
      return !std::ranges::contains(
        tabs,
        ITab::RuntimeID::FromTemporaryValue(
          unbox_value<uint64_t>(entry.Parameter())),
        &ITab::GetRuntimeID);
    }
    if (
      entry.SourcePageType().Name
      == xaml_typename<OpenKneeboardApp::AssignAppsPage>().Name) {
      const auto target = AssignAppsTarget::Parse(
        to_string(unbox_value_or<hstring>(entry.Parameter(), {})));
      return (target.mApp
              && !std::ranges::contains(
                tabs, *target.mApp, &ITab::GetPersistentID))
        || (target.mKneeboard
            && !std::ranges::contains(
              views, *target.mKneeboard, &ViewSettings::mGuid));
    }
    // It only selects the kneeboard
    if (
      entry.SourcePageType().Name
      == xaml_typename<OpenKneeboardApp::KneeboardLayoutPage>().Name) {
      return false;
    }
    // Every page that is for a kneeboard takes its ID
    const auto kneeboard = unbox_value_or<winrt::guid>(entry.Parameter(), {});
    return kneeboard != winrt::guid {}
    && !std::ranges::contains(views, kneeboard, &ViewSettings::mGuid);
  };
  const auto isSame = [](const IInspectable& a, const IInspectable& b) {
    const auto isEqual = [&]<class T>(const T& none) {
      return unbox_value_or<T>(a, none) == unbox_value_or<T>(b, none);
    };
    return isEqual(uint64_t {}) && isEqual(winrt::guid {})
      && isEqual(hstring {});
  };
  const auto backStack = Frame().BackStack();
  auto nextPage = hstring {Frame().CurrentSourcePageType().Name};
  auto nextParameter = mPageParameter;
  for (auto i = backStack.Size(); i-- > 0;) {
    const auto entry = backStack.GetAt(i);
    const auto page = entry.SourcePageType().Name;
    const auto parameter = entry.Parameter();
    if (
      isMissing(entry)
      || (page == nextPage && isSame(parameter, nextParameter))) {
      backStack.RemoveAt(i);
      continue;
    }
    nextPage = page;
    nextParameter = parameter;
  }
}

OpenKneeboard::fire_and_forget MainWindow::OnAPIEvent(APIEvent ev) {
  if (ev.name != APIEvent::EVT_OKB_EXECUTABLE_LAUNCHED) {
    co_return;
  }
  co_await mUIThread;

  {
    FLASHWINFO flash {
      .cbSize = sizeof(FLASHWINFO),
      .hwnd = mHwnd,
      .dwFlags = FLASHW_ALL,
      .uCount = 1,
    };
    // The result isn't success or failure, but whether the window was active
    FlashWindowEx(&flash);
  }

  const std::wstring commandLine {winrt::to_hstring(ev.value)};
  co_await InstallPlugin(
    mKneeboard, Navigation().XamlRoot(), commandLine.c_str());
}

void MainWindow::OnNavigationItemInvoked(
  const IInspectable&,
  const NavigationViewItemInvokedEventArgs& args) noexcept {
  const auto item = args.InvokedItemContainer();
  const auto page = args.IsSettingsInvoked() ? xaml_typename<SettingsPage>()
    : item == AppsNavItem()                  ? xaml_typename<AppsPage>()
    : item == KneeboardsNavItem()
    ? xaml_typename<OpenKneeboardApp::KneeboardsPage>()
    : item == HelpNavItem() ? xaml_typename<HelpPage>()
                            : xaml_typename<HomePage>();
  this->OpenPage(page);
}

void MainWindow::OpenPage(
  const winrt::Windows::UI::Xaml::Interop::TypeName& page) {
  if (Frame().CurrentSourcePageType().Name != page.Name) {
    Frame().Navigate(page);
  }
}

void MainWindow::MakeRoomFor(
  const winrt::Windows::UI::Xaml::Interop::TypeName& page) {
  constexpr double WideEnough = 1500;
  const auto navigation = Navigation();
  const auto isExpanded =
    navigation.DisplayMode() == NavigationViewDisplayMode::Expanded;
  if (page.Name == xaml_typename<OpenKneeboardApp::AssignAppsPage>().Name) {
    if (
      isExpanded && navigation.IsPaneOpen()
      && navigation.ActualWidth() < WideEnough) {
      navigation.IsPaneOpen(false);
      mReopenPane = true;
    }
  } else if (std::exchange(mReopenPane, false) && isExpanded) {
    navigation.IsPaneOpen(true);
  }
}

void MainWindow::OnNavigated(
  const IInspectable&,
  const NavigationEventArgs& args) noexcept {
  const auto page = args.SourcePageType();
  mPageParameter = args.Parameter();
  const auto navigation = Navigation();
  this->MakeRoomFor(page);
  const auto isAssigning = IsAnyOf<OpenKneeboardApp::AssignAppsPage>(page);
  // It can be opened for an app, or from Kneeboards
  const auto isAssigningApp = isAssigning
    && AssignAppsTarget::Parse(
         to_string(unbox_value_or<hstring>(args.Parameter(), {})))
         .mApp;
  if (IsAnyOf<HomePage>(page)) {
    navigation.SelectedItem(HomeNavItem());
  } else if (
    isAssigningApp
    || IsAnyOf<
      AppsPage,
      OpenKneeboardApp::AppPage,
      OpenKneeboardApp::TabPage>(page)) {
    navigation.SelectedItem(AppsNavItem());
  } else if (
    isAssigning
    || IsAnyOf<
      OpenKneeboardApp::KneeboardLayoutPage,
      OpenKneeboardApp::KneeboardPage,
      OpenKneeboardApp::KneeboardsPage>(page)) {
    navigation.SelectedItem(KneeboardsNavItem());
  } else if (IsAnyOf<HelpPage>(page)) {
    navigation.SelectedItem(HelpNavItem());
  } else if (IsAnyOf<ProfilesPage>(page)) {
    // It's opened from the profile menu
    navigation.SelectedItem(nullptr);
  } else {
    navigation.SelectedItem(navigation.SettingsItem());
  }
}

void MainWindow::OnBackRequested(
  const IInspectable&,
  const NavigationViewBackRequestedEventArgs&) noexcept {
  Frame().GoBack();
}

OpenKneeboard::fire_and_forget MainWindow::LaunchOpenKneeboardURI(
  std::string_view uriStr) {
  auto uri = winrt::Windows::Foundation::Uri(winrt::to_hstring(uriStr));
  auto path = winrt::to_string(uri.Path());

  if (path.starts_with('/')) {
    path = {path.begin() + 1, path.end()};
  }

  co_await mUIThread;

  using namespace SpecialURIs::Paths;

  if (path == SettingsInput) {
    this->OpenPage(xaml_typename<InputSettingsPage>());
    co_return;
  }
  if (path == SettingsTabs) {
    this->OpenPage(xaml_typename<AppsPage>());
    co_return;
  }

  if (path.starts_with(AssignApps)) {
    AssignAppsPage::Open(
      Frame(), AssignAppsTarget::Parse(path.substr(AssignApps.size())));
    co_return;
  }

  if (path == "TeachingTips/ProfileSwitcher") {
    ProfileSwitcherTeachingTip().Target(mProfileSwitcher);
    ProfileSwitcherTeachingTip().IsOpen(true);
    co_return;
  }
}

void MainWindow::Show() {
  int argc {};
  const wil::unique_hlocal_ptr<PWSTR[]> argv {
    CommandLineToArgvW(GetCommandLineW(), &argc)};

  bool minimized = false;

  const constexpr std::wstring_view minimizedFlag(L"--minimized");

  for (int i = 0; i < argc; ++i) {
    if (argv[i] == minimizedFlag) {
      minimized = true;
    }
  }

  // WinUI3: 'should' call `this->Activate()`;
  // ... but that doesn't let us do anything other than restore
  // normally
  //
  // Always use `ShowWindow()` instead of `->Activate()` so that it's obvious
  // if
  // `->Activate()` starts to be required.
  ShowWindow(mHwnd, minimized ? SW_SHOWMINNOACTIVE : SW_SHOWNORMAL);
}

void MainWindow::FocusContent() {
  // `ShowWindow()` doesn't give the content the keyboard focus, as `Activate()`
  // does, so keys did nothing until something was clicked
  if (const auto focus = GetFocus(); focus && focus != mHwnd) {
    return;
  }
  const auto root = Navigation().XamlRoot();
  if (
    const auto element =
      Input::FocusManager::GetFocusedElement(root).try_as<UIElement>()) {
    // Such as the default button of a dialog that opened meanwhile
    element.Focus(FocusState::Programmatic);
    return;
  }
  if (Media::VisualTreeHelper::GetOpenPopupsForXamlRoot(root).Size() == 0) {
    HomeNavItem().Focus(FocusState::Programmatic);
  }
}

std::filesystem::path MainWindow::GetInstanceDataPath() {
  return Filesystem::GetLocalAppDataDirectory() / "instance.txt";
}

LRESULT MainWindow::SubclassProc(
  HWND hWnd,
  UINT uMsg,
  WPARAM wParam,
  LPARAM lParam,
  UINT_PTR /*uIdSubclass*/,
  DWORD_PTR dwRefData) {
  auto self = reinterpret_cast<MainWindow*>(dwRefData);
  switch (uMsg) {
    case WM_SIZE:
    case WM_MOVE:
      self->SaveWindowPosition();
      break;
    case WM_ENDSESSION:
      dprint("Processing WM_QUERYENDSESSION");
      // This won't complete as the window message loop is never re-entered,
      // but we want to do as much as we can, especially clearing the 'unsafe
      // shutdown' marker
      self->TriggerApplicationExit();
      break;
    default:
      // Just the default behavior
      break;
  }
  return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

}// namespace winrt::OpenKneeboardApp::implementation
