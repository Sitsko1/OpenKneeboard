// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include "MainWindow.g.h"

#include <OpenKneeboard/APIEvent.hpp>
#include <OpenKneeboard/Events.hpp>
#include <OpenKneeboard/IHasDisposeAsync.hpp>

#include <OpenKneeboard/audited_ptr.hpp>
#include <OpenKneeboard/single_threaded_lockable.hpp>

#include <memory>
#include <thread>

using namespace winrt::Microsoft::UI::Dispatching;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::UI::Xaml::Navigation;
using namespace OpenKneeboard;

namespace winrt::OpenKneeboardApp::implementation {
struct MainWindow : MainWindowT<MainWindow>,
                    EventReceiver,
                    IHasDisposeAsync {
  MainWindow();
  ~MainWindow();

  [[nodiscard]]
  task<void> Init();

  void OnNavigationItemInvoked(
    const IInspectable& sender,
    const NavigationViewItemInvokedEventArgs& args) noexcept;

  /// Selects the menu item that the page belongs to
  void OnNavigated(
    const IInspectable& sender,
    const NavigationEventArgs& args) noexcept;

  void OnBackRequested(
    const IInspectable& sender,
    const NavigationViewBackRequestedEventArgs&) noexcept;

  void UpdateTitleBarMargins(
    const IInspectable& sender,
    const IInspectable& args) noexcept;

  task<void> DisposeAsync() noexcept override;

 private:
  DisposalState mDisposal;

  winrt::apartment_context mUIThread;
  HWND mHwnd;
  winrt::handle mHwndFile;
  wil::unique_hwineventhook mWinEventHook;

  FrameworkElement mProfileSwitcher {nullptr};

  std::stop_source mFrameLoopStopSource;
  std::optional<task<void>> mFrameLoop;

  // Used to track whether or not we've shown an elevation warning
  DWORD mElevatedConsumerProcessID {};

  void Show();
  void FocusContent();
  /// Does nothing if it's already shown
  void OpenPage(const winrt::Windows::UI::Xaml::Interop::TypeName&);

  // Used instead of a timer so there is always a positive amount
  // of time between iterations; this keeps the UI responsive, and
  // avoids building up a massive backlog of overdue scheduled
  // events.
  task<void> FrameLoop();
  task<void> FrameTick(std::chrono::steady_clock::time_point nextFrameAt);
  single_threaded_lockable mFrameInProgress;

  OpenKneeboard::fire_and_forget LaunchOpenKneeboardURI(std::string_view);
  /// While the window shows an app: go where the window's app went
  void UpdateAppPage();
  /// While the window shows a kneeboard's page: leave it if that's gone
  void UpdateKneeboardPage();
  /// The page the window shows is for something that's gone. `list` is the page
  /// it usually was opened from.
  void LeavePage(const winrt::Windows::UI::Xaml::Interop::TypeName& list);
  /// Going back to the page of an app or kneeboard that's gone would show
  /// nothing. Without them, the same page can be there twice in a row.
  void ForgetMissingPages();
  /// Assigning apps needs the width, so the side menu shrinks to icons there
  void MakeRoomFor(const winrt::Windows::UI::Xaml::Interop::TypeName& page);
  bool mReopenPane = false;
  /// What the shown page was opened with
  IInspectable mPageParameter {nullptr};
  OpenKneeboard::fire_and_forget OnAPIEvent(APIEvent);
  OpenKneeboard::fire_and_forget OnLoaded();
  OpenKneeboard::fire_and_forget UpdateProfileSwitcherVisibility();
  void TriggerApplicationExit();

  void CheckForElevatedConsumer();
  OpenKneeboard::fire_and_forget ShowWarningIfElevated(DWORD pid);

  void SaveWindowPosition();
  std::optional<RECT> mWindowPosition;

  static std::filesystem::path GetInstanceDataPath();
  task<void> WriteInstanceData();

  static LRESULT SubclassProc(
    HWND hWnd,
    UINT uMsg,
    WPARAM wParam,
    LPARAM lParam,
    UINT_PTR uIdSubclass,
    DWORD_PTR dwRefData);

  static void WinEventProc(
    HWINEVENTHOOK,
    DWORD event,
    HWND hwnd,
    LONG idObject,
    LONG idChild,
    DWORD idEventThread,
    DWORD dwmsEventTime);

  audited_ptr<DXResources> mDXR;
  audited_ptr<KneeboardState> mKneeboard;
};
}// namespace winrt::OpenKneeboardApp::implementation

namespace winrt::OpenKneeboardApp::factory_implementation {
struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow> {};
}// namespace winrt::OpenKneeboardApp::factory_implementation
