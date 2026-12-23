// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/APIEventServer.hpp>
#include <OpenKneeboard/CursorEvent.hpp>
#include <OpenKneeboard/DXResources.hpp>
#include <OpenKneeboard/DirectInputAdapter.hpp>
#include <OpenKneeboard/ITab.hpp>
#include <OpenKneeboard/InterprocessRenderer.hpp>
#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/KneeboardView.hpp>
#include <OpenKneeboard/OpenXRMode.hpp>
#include <OpenKneeboard/PluginRuntime.hpp>
#include <OpenKneeboard/PluginStore.hpp>
#include <OpenKneeboard/SHM/ActiveConsumers.hpp>
#include <OpenKneeboard/SteamVRKneeboard.hpp>
#include <OpenKneeboard/TabView.hpp>
#include <OpenKneeboard/TabletInputAdapter.hpp>
#include <OpenKneeboard/TabsList.hpp>
#include <OpenKneeboard/TroubleshootingStore.hpp>
#include <OpenKneeboard/UserAction.hpp>
#include <OpenKneeboard/Win32.hpp>

#include <OpenKneeboard/config.hpp>
#include <OpenKneeboard/dprint.hpp>
#include <OpenKneeboard/final_release_deleter.hpp>
#include <OpenKneeboard/scope_exit.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <string>

namespace OpenKneeboard {

task<audited_ptr<KneeboardState>> KneeboardState::Create(
  HWND hwnd,
  audited_ptr<DXResources> dxr) {
  audited_ptr<KneeboardState> ret {new KneeboardState(hwnd, dxr)};
  co_await ret->Init();
  co_return std::move(ret);
}

task<void> KneeboardState::ReleaseHwndResources() {
  mDirectInput = {};
  co_await this->StopTabletInput();
  co_return;
}

std::shared_ptr<PluginStore> KneeboardState::GetPluginStore() const {
  return mPluginStore;
}

std::shared_ptr<PluginRuntime> KneeboardState::GetPluginRuntime() const {
  return mPluginRuntime;
}

KneeboardState::KneeboardState(HWND hwnd, const audited_ptr<DXResources>& dxr)
  : mHwnd(hwnd),
    mDXResources(dxr) {
  mQueueFlushedEvent = Win32::or_throw::CreateEventW(
    nullptr,
    /* bManualReset = */ TRUE,
    /* bInitialState = */ FALSE,
    nullptr);
}

task<void> KneeboardState::Init() {
  OPENKNEEBOARD_TraceLoggingCoro("KneeboardState::Init()");

  const scope_success saveMigratedSettings([this]() { this->SaveSettings(); });

  AddEventListener(
    this->evFrameTimerPreEvent,
    std::bind_front(&KneeboardState::BeforeFrame, this));
  AddEventListener(
    this->evFrameTimerPostEvent,
    std::bind_front(&KneeboardState::AfterFrame, this));

  mPluginStore = std::make_shared<PluginStore>();
  // Before the tabs: plugin tabs read their back end's state as they load.
  mPluginRuntime = PluginRuntime::Create(this);
  mTabsList = co_await TabsList::Create(mDXResources, this, mSettings.mTabs);
  AddEventListener(
    mTabsList->evSettingsChangedEvent,
    std::bind_front(&KneeboardState::SaveSettings, this));
  // This must not lock: whatever changes the tabs may hold a shared lock
  AddEventListener(mTabsList->evTabsChangedEvent, [this]() {
    this->ApplyAppsToViews();
    mPluginRuntime->Reschedule();
  });
  mPluginRuntime->Reschedule();

  mDirectInput = DirectInputAdapter::Create(mHwnd, mSettings.mDirectInput);
  AddEventListener(mDirectInput->evUserActionEvent, [this](auto action) {
    this->EnqueueOrderedEvent(
      std::bind_front(&KneeboardState::PostUserAction, this, action));
  });
  AddEventListener(
    mDirectInput->evSettingsChangedEvent,
    std::bind_front(&KneeboardState::SaveSettings, this));
  AddEventListener(
    mDirectInput->evAttachedControllersChangedEvent,
    this->evInputDevicesChangedEvent);

  AddEventListener(
    this->evSettingsChangedEvent,
    std::bind_front(&KneeboardState::SetRepaintNeeded, this));

  InitializeViews();
  AcquireExclusiveResources();
}

KneeboardState::~KneeboardState() noexcept {
  OPENKNEEBOARD_TraceLoggingScope("KneeboardState::~KneeboardState()");
  dprint("~KneeboardState()");
}

std::vector<std::shared_ptr<KneeboardView>>
KneeboardState::GetAllViewsInFixedOrder() const {
  return {mViews.begin(), mViews.end()};
}

std::vector<ViewRenderInfo> KneeboardState::GetViewRenderInfo() const {
  OPENKNEEBOARD_TraceLoggingScopedActivity(
    activity, "KneeboardState::GetViewRenderInfo()");
  std::vector<ViewRenderInfo> ret;

  const auto count =
    std::min<std::size_t>(mSettings.mViews.mViews.size(), MaxViewCount);
  if (count > mViews.size()) [[unlikely]] {
    fatal("View count mismatch");
  }
  for (size_t i = 0; i < count; ++i) {
    const auto& viewConfig = mSettings.mViews.mViews.at(i);
    if (!viewConfig.mVR.mEnabled) {
      continue;
    }
    const auto view = mViews.at(i);
    const auto contentSize = view->GetPreferredSize();

    const auto layout = view->GetIPCRenderLayout();
    const auto layoutSize =
      (layout.mSize == PixelSize {}) ? ErrorPixelSize : layout.mSize;
    const auto contentLocation = (layout.mSize == PixelSize {})
      ? PixelRect {{0, 0}, ErrorPixelSize}
      : layout.mContent;
    const PixelRect fullLocation {
      {0, 0},
      layoutSize,
    };

    ret.push_back(
      ViewRenderInfo {
        .mView = view,
        .mVR = viewConfig.mVR.Resolve(
          contentSize, fullLocation, contentLocation, mSettings.mViews.mViews),
        .mFullSize = layoutSize,
        .mIsActiveForInput = (i == mGlobalInputViewIndex),
      });

    TraceLoggingWriteTagged(
      activity,
      "KneeboardState::GetViewRenderInfo()/View",
      TraceLoggingHexUInt64(
        view->GetRuntimeID().GetTemporaryValue(), "RuntimeID"),
      TraceLoggingGuid(view->GetPersistentGUID(), "PersistentID"),
      OPENKNEEBOARD_TraceLoggingSize2D(
        contentSize.mPixelSize, "PreferredPixelSize"),
      OPENKNEEBOARD_TraceLoggingRect(
        (ret.back().mVR ? ret.back().mVR->mLocationOnTexture : PixelRect {}),
        "VRLocationOnTexture"));
  }

  return ret;
}

std::shared_ptr<KneeboardView> KneeboardState::GetViewForGlobalInput() const {
  if (mAppWindowIsForeground) {
    return GetAppWindowView();
  }
  return GetInGameViewForGlobalInput();
}

std::shared_ptr<KneeboardView> KneeboardState::GetVRViewForGlobalInput() const {
  // Never a view that is hidden in VR, so none if every view is hidden
  const auto view = GetInGameViewForGlobalInput();
  if (view && !IsVisibleInVR(*view)) {
    return nullptr;
  }
  return view;
}

std::shared_ptr<KneeboardView> KneeboardState::GetInGameViewForGlobalInput()
  const {
  const auto index = ClampActiveKneeboard(mGlobalInputViewIndex, mViews.size());
  return index ? mViews.at(*index) : nullptr;
}

bool KneeboardState::IsVisibleInVR(const KneeboardView& view) const {
  const auto& views = mSettings.mViews.mViews;
  const auto it =
    std::ranges::find(views, view.GetPersistentGUID(), &ViewSettings::mGuid);
  return it != views.end() && it->mVR.mEnabled;
}

bool KneeboardState::EnsureActiveInGameViewIsVisible() {
  const auto count = mViews.size();
  if (count == 0 || mGlobalInputViewIndex >= count) {
    return false;
  }
  if (IsVisibleInVR(*mViews.at(mGlobalInputViewIndex))) {
    return false;
  }
  for (size_t offset = 1; offset < count; ++offset) {
    const auto i = (mGlobalInputViewIndex + offset) % count;
    if (!IsVisibleInVR(*mViews.at(i))) {
      continue;
    }
    mViews.at(mGlobalInputViewIndex)->PostCursorEvent({});
    dprint(
      "Active view is hidden in VR, giving input focus to view {} at index {}",
      mViews.at(i)->GetPersistentGUID(),
      i);
    mGlobalInputViewIndex = felly::numeric_cast<uint8_t>(i);
    return true;
  }
  // Every view is hidden; keep `mInputViewIndex` for the app window
  mViews.at(mGlobalInputViewIndex)->PostCursorEvent({});
  return true;
}

void KneeboardState::SetInGameViewForGlobalInput(KneeboardViewID runtimeID) {
  OPENKNEEBOARD_TraceLoggingScope(
    "KneeboardState::SetActiveInGameView()",
    TraceLoggingValue(runtimeID.GetTemporaryValue(), "RuntimeID"));
  for (int i = 0; i < mViews.size(); ++i) {
    if (mViews.at(i)->GetRuntimeID() != runtimeID) {
      continue;
    }
    if (mGlobalInputViewIndex == i) {
      return;
    }
    // Not logged: `AfterFrame()` retries every frame while VR reports it
    if (!IsVisibleInVR(*mViews.at(i))) {
      return;
    }
    mViews.at(mGlobalInputViewIndex)->PostCursorEvent({});
    TraceLoggingWrite(
      gTraceProvider,
      "KneeboardState::SetActiveInGameView()/SettingView",
      TraceLoggingGuid(mViews.at(i)->GetPersistentGUID(), "GUID"));
    dprint(
      "Giving input focus to view {} at index {}",
      mViews.at(i)->GetPersistentGUID(),
      i);
    mGlobalInputViewIndex = felly::numeric_cast<uint8_t>(i);
    this->SetRepaintNeeded();
    evActiveViewChangedEvent.Emit();
    return;
  }
  if (mViews.empty()) {
    // Not logged: VR can keep reporting a deleted view
    return;
  }
  dprint(
    "Asked to give input focus to view {:#016x}, but couldn't find it",
    runtimeID.GetTemporaryValue());
}

std::shared_ptr<KneeboardView> KneeboardState::GetAppWindowView() const {
  return mAppWindowView;
}

void KneeboardState::NotifyAppWindowIsForeground(bool isForeground) {
  OPENKNEEBOARD_TraceLoggingScope(
    "KneeboardState::NotifyAppWindowIsForeground()",
    TraceLoggingValue(isForeground, "isForeground"));
  if (mAppWindowIsForeground == isForeground) {
    return;
  }
  // Otherwise its cursor would stay on screen
  if (
    const auto view = GetViewForGlobalInput();
    view && view->GetCursorCanvasPoint()) {
    view->PostCursorEvent({});
  }
  mAppWindowIsForeground = isForeground;
}

task<void> KneeboardState::DisposeAsync() noexcept {
  const auto disposing = co_await mDisposal.StartOnce();
  if (!disposing) {
    co_return;
  }

  const auto keepAlive = shared_from_this();

  co_await mPluginRuntime->DisposeAsync();

  auto children = mTabsList->GetTabs() | std::views::transform([](auto it) {
                    return std::dynamic_pointer_cast<IHasDisposeAsync>(it);
                  })
    | std::views::filter([](auto it) { return static_cast<bool>(it); })
    | std::views::transform([](auto it) { return it->DisposeAsync(); })
    | std::ranges::to<std::vector>();
  for (auto& child: children) {
    co_await std::move(child);
  }

  // We don't particularly care about things that are still in the queue, but if
  // something has been started, we need to wait for it to finish
  if (mFlushingQueue) {
    co_await winrt::resume_on_signal(mQueueFlushedEvent.get());
  }

  RemoveAllEventListeners();
  co_await ReleaseExclusiveResources();
}

task<void> KneeboardState::PostUserAction(UserAction action) {
  if (winrt::apartment_context() != mUIThread) {
    dprint("User action in wrong thread!");
    OPENKNEEBOARD_BREAK;
    co_return;
  }
  OPENKNEEBOARD_TraceLoggingCoro(
    "KneeboardState::PostUserAction()",
    TraceLoggingValue(to_string(action).c_str(), "Action"));

  if (action == UserAction::RECENTER_VR) {
    mHaveRecentered = true;
  }
  evUserActionEvent.Emit(action);

  switch (action) {
    case UserAction::TOGGLE_VISIBILITY:
    case UserAction::SHOW:
      // If every view was hidden individually, this would still show nothing
      if (co_await this->ShowAllViewsIfAllHidden()) {
        mInterprocessRenderer->PostUserAction(UserAction::SHOW);
        co_return;
      }
      mInterprocessRenderer->PostUserAction(action);
      co_return;
    case UserAction::HIDE:
      mInterprocessRenderer->PostUserAction(action);
      co_return;
    case UserAction::TOGGLE_FORCE_ZOOM: {
      auto& forceZoom = this->mSettings.mVR.mForceZoom;
      forceZoom = !forceZoom;
      this->SaveSettings();
      this->SetRepaintNeeded();
      co_return;
    }
    case UserAction::RECENTER_VR:
      dprint("Recentering");
      this->mSettings.mVR.mRecenterCount++;
      this->SetRepaintNeeded();
      co_return;
    case UserAction::SWAP_FIRST_TWO_VIEWS:
      if (mViews.size() >= 2) {
        mViews.at(0)->SwapState(*mViews.at(1));
        // Swapping again puts them back
        if (mSwappedViews) {
          mSwappedViews.reset();
        } else {
          mSwappedViews = std::array {mViews.at(0), mViews.at(1)};
        }
      } else {
        dprint(
          "Switching the first two views requires 2 views, but there are {} "
          "views",
          mViews.size());
      }
      co_return;
    case UserAction::PREVIOUS_TAB:
    case UserAction::NEXT_TAB:
    case UserAction::PREVIOUS_PAGE:
    case UserAction::NEXT_PAGE:
    case UserAction::PREVIOUS_BOOKMARK:
    case UserAction::NEXT_BOOKMARK:
    case UserAction::TOGGLE_BOOKMARK:
      if (const auto view = GetViewForGlobalInput()) {
        co_await view->PostUserAction(action);
      }
      co_return;
    case UserAction::PREVIOUS_PROFILE:
      co_await this->SwitchProfile(Direction::Previous);
      co_return;
    case UserAction::NEXT_PROFILE:
      co_await this->SwitchProfile(Direction::Next);
      co_return;
    case UserAction::ENABLE_TINT:
      this->mSettings.mUI.mTint.mEnabled = true;
      this->SaveSettings();
      co_return;
    case UserAction::DISABLE_TINT:
      this->mSettings.mUI.mTint.mEnabled = false;
      this->SaveSettings();
      co_return;
    case UserAction::TOGGLE_TINT:
      this->mSettings.mUI.mTint.mEnabled = !this->mSettings.mUI.mTint.mEnabled;
      this->SaveSettings();
      co_return;
    case UserAction::CYCLE_ACTIVE_VIEW:
      if (this->mViews.size() < 2) {
        co_return;
      }
      // Skip hidden views; the active view must be visible
      for (size_t offset = 1; offset < mViews.size(); ++offset) {
        const auto i = (mGlobalInputViewIndex + offset) % mViews.size();
        if (IsVisibleInVR(*mViews.at(i))) {
          this->SetInGameViewForGlobalInput(mViews.at(i)->GetRuntimeID());
          break;
        }
      }
      co_return;
    case UserAction::INCREASE_BRIGHTNESS: {
      auto& tint = this->mSettings.mUI.mTint;
      tint.mEnabled = true;
      tint.mBrightness =
        std::clamp(tint.mBrightness + tint.mBrightnessStep, 0.0f, 1.0f);
      this->SaveSettings();
      co_return;
    }
    case UserAction::DECREASE_BRIGHTNESS: {
      auto& tint = this->mSettings.mUI.mTint;
      tint.mEnabled = true;
      tint.mBrightness =
        std::clamp(tint.mBrightness - tint.mBrightnessStep, 0.0f, 1.0f);
      this->SaveSettings();
      co_return;
    }
    case UserAction::REPAINT_NOW:
      this->SetRepaintNeeded();
      co_return;
  }
  // Use `return` instead of `break` above
  OPENKNEEBOARD_BREAK;
}

void KneeboardState::OnGameChangedEvent(
  DWORD processID,
  const std::filesystem::path& game) {
  SHM::ActiveConsumers::Clear();
  if (processID) {
    mCurrentGame = {
      processID,
      game,
      std::chrono::steady_clock::now(),
    };
    mMostRecentGame = mCurrentGame;
  } else {
    mCurrentGame = {};
  }
  this->evGameChangedEvent.Emit(processID, game);
}

void KneeboardState::OnAPIEvent(APIEvent ev) noexcept {
  if (winrt::apartment_context() != mUIThread) {
    dprint("API event in wrong thread!");
    OPENKNEEBOARD_BREAK;
  }
  TroubleshootingStore::Get()->OnAPIEvent(ev);

  mOrderedEventQueue.push(
    std::bind_front(&KneeboardState::ProcessAPIEvent, this, ev));
}

void KneeboardState::EnqueueOrderedEvent(std::function<task<void>()> event) {
  mOrderedEventQueue.push(event);
}

task<void> KneeboardState::FlushOrderedEventQueue(
  std::chrono::time_point<std::chrono::steady_clock> stopAt) {
  if (mFlushingQueue) {
    OPENKNEEBOARD_TraceLoggingWrite(
      "KneeboardState::FlushOrderedEventQueue()/AlreadyFlushing");
    co_await winrt::resume_on_signal(mQueueFlushedEvent.get());
    co_return;
  }
  if (mOrderedEventQueue.empty()) {
    OPENKNEEBOARD_TraceLoggingWrite(
      "KneeboardState::FlushOrderedEventQueue()/Empty");
    co_return;
  }
  OPENKNEEBOARD_TraceLoggingCoro(
    "KneeboardState::FlushOrderedEventQueue()/Flush");

  mFlushingQueue = true;

  ResetEvent(mQueueFlushedEvent.get());
  scope_exit signalCompletion([this]() {
    SetEvent(mQueueFlushedEvent.get());
    mFlushingQueue = false;
  });

  size_t processed = 0;
  while (std::chrono::steady_clock::now() < stopAt
         && !mOrderedEventQueue.empty()) {
    auto it = std::move(mOrderedEventQueue.front());
    mOrderedEventQueue.pop();
    co_await it();
    ++processed;
  }

  OPENKNEEBOARD_TraceLoggingWrite(
    "KneeboardState::FlushOrderedEventQueue()/Stats",
    TraceLoggingValue(processed, "Processed"),
    TraceLoggingValue(mOrderedEventQueue.size(), "Remaining"));
}

task<void> KneeboardState::ProcessAPIEvent(APIEvent ev) noexcept {
  if (ev.name == APIEvent::EVT_REMOTE_USER_ACTION) {
#define IT(ACTION) \
  if (ev.value == #ACTION) { \
    co_await PostUserAction(UserAction::ACTION); \
    co_return; \
  }
    OPENKNEEBOARD_USER_ACTIONS
#undef IT
  }

  if (ev.name == APIEvent::EVT_PLUGIN_TAB_CUSTOM_ACTION) {
    const auto parsed = ev.ParsedValue<PluginTabCustomActionEvent>();
    const auto receiver = this->GetViewForGlobalInput();
    if (receiver) {
      receiver->PostCustomAction(parsed.mActionID, parsed.mExtraData);
    }
    co_return;
  }

  if (ev.name == APIEvent::EVT_SET_TAB_BY_ID) {
    const auto parsed = ev.ParsedValue<SetTabByIDEvent>();
    winrt::guid guid;
    try {
      guid = winrt::guid {parsed.mID};
    } catch (const std::invalid_argument&) {
      dprint("Failed to set tab by ID: '{}' is not a valid GUID", parsed.mID);
      co_return;
    }
    const auto view = this->GetTargetView(parsed);
    if (!view) {
      co_return;
    }
    const auto tabs = view->GetRootTabs();
    const auto tab = std::ranges::find(tabs, guid, &ITab::GetPersistentID);
    if (tab == tabs.end()) {
      dprint(
        "Asked to switch to tab with ID '{}', but it isn't on that kneeboard",
        parsed.mID);
      co_return;
    }
    this->SetCurrentTab(view, *tab, parsed);
    co_return;
  }

  if (ev.name == APIEvent::EVT_SET_TAB_BY_NAME) {
    const auto parsed = ev.ParsedValue<SetTabByNameEvent>();
    const auto view = this->GetTargetView(parsed);
    if (!view) {
      co_return;
    }
    const auto tabs = view->GetRootTabs();
    const auto tab = std::ranges::find(tabs, parsed.mName, &ITab::GetTitle);
    if (tab == tabs.end()) {
      dprint(
        "Asked to switch to tab with name '{}', but it isn't on that kneeboard",
        parsed.mName);
      co_return;
    }
    this->SetCurrentTab(view, *tab, parsed);
    co_return;
  }

  if (ev.name == APIEvent::EVT_SET_TAB_BY_INDEX) {
    const auto parsed = ev.ParsedValue<SetTabByIndexEvent>();
    const auto view = this->GetTargetView(parsed);
    if (!view) {
      co_return;
    }
    const auto tabs = view->GetRootTabs();
    if (parsed.mIndex >= tabs.size()) {
      dprint(
        "Asked to switch to tab index {}, but that kneeboard has {} tabs",
        parsed.mIndex,
        tabs.size());
      co_return;
    }
    this->SetCurrentTab(view, tabs.at(parsed.mIndex), parsed);
    co_return;
  }

  using Profile = ProfileSettings::Profile;
  if (ev.name == APIEvent::EVT_SET_PROFILE_BY_GUID) {
    const auto parsed = ev.ParsedValue<SetProfileByGUIDEvent>();
    if (!mProfiles.mEnabled) {
      dprint("Asked to switch profiles, but profiles are disabled");
    }
    const winrt::guid guid {parsed.mGUID};
    auto it = std::ranges::find(mProfiles.mProfiles, guid, &Profile::mGuid);
    if (it == mProfiles.mProfiles.end()) {
      dprint(
        "Asked to switch to profile with GUID {}, but it doesn't exist", guid);
      co_return;
    }
    ProfileSettings newSettings(mProfiles);
    newSettings.mActiveProfile = guid;
    co_await this->SetProfileSettings(newSettings);
    co_return;
  }

  if (ev.name == APIEvent::EVT_SET_PROFILE_BY_NAME) {
    const auto parsed = ev.ParsedValue<SetProfileByNameEvent>();
    if (!mProfiles.mEnabled) {
      dprint("Asked to switch profiles, but profiles are disabled");
    }
    auto it =
      std::ranges::find(mProfiles.mProfiles, parsed.mName, &Profile::mName);
    if (it == mProfiles.mProfiles.end()) {
      dprint(
        "Asked to switch to profile with ID '{}', but it doesn't exist",
        parsed.mName);
      co_return;
    }
    ProfileSettings newSettings(mProfiles);
    newSettings.mActiveProfile = it->mGuid;
    co_await this->SetProfileSettings(newSettings);
    co_return;
  }

  if (ev.name == APIEvent::EVT_SET_BRIGHTNESS) {
    const auto parsed = ev.TryParsedValue<SetBrightnessEvent>();
    if (!parsed) {
      dprint("Ignoring malformed SetBrightness event: {}", parsed.error().what);
      co_return;
    }
    auto& tint = this->mSettings.mUI.mTint;
    tint.mEnabled = true;
    switch (parsed->mMode) {
      case SetBrightnessEvent::Mode::Absolute:
        if (parsed->mBrightness < 0 || parsed->mBrightness > 1) {
          dprint(
            "Requested absolute brightness '{}' is outside of range 0 to 1",
            parsed->mBrightness);
          co_return;
        }
        tint.mBrightness = parsed->mBrightness;
        break;
      case SetBrightnessEvent::Mode::Relative:
        if (parsed->mBrightness < -1 || parsed->mBrightness > 1) {
          dprint(
            "Requested relative brightness '{}' is outside of range -1 to 1",
            parsed->mBrightness);
          co_return;
        }
        tint.mBrightness =
          std::clamp(tint.mBrightness + parsed->mBrightness, 0.0f, 1.0f);
        break;
    }
    this->SaveSettings();
    co_return;
  }

  if (ev.name == APIEvent::EVT_NUDGE_VR_VIEW) {
    const auto parsed = ev.TryParsedValue<NudgeVRViewEvent>();
    if (!parsed) {
      dprint("Ignoring malformed NudgeVRView event: {}", parsed.error().what);
      co_return;
    }
    co_await this->NudgeVRView(*parsed);
    co_return;
  }

  if (ev.name == APIEvent::EVT_SHOW_VR_VIEW) {
    const auto parsed = ev.TryParsedValue<ShowVRViewEvent>();
    if (!parsed) {
      dprint("Ignoring malformed ShowVRView event: {}", parsed.error().what);
      co_return;
    }
    co_await this->ChangeVRViewVisibility(parsed->mKneeboard, UserAction::SHOW);
    co_return;
  }

  if (ev.name == APIEvent::EVT_HIDE_VR_VIEW) {
    const auto parsed = ev.TryParsedValue<HideVRViewEvent>();
    if (!parsed) {
      dprint("Ignoring malformed HideVRView event: {}", parsed.error().what);
      co_return;
    }
    co_await this->ChangeVRViewVisibility(parsed->mKneeboard, UserAction::HIDE);
    co_return;
  }

  if (ev.name == APIEvent::EVT_TOGGLE_VR_VIEW_VISIBILITY) {
    const auto parsed = ev.TryParsedValue<ToggleVRViewVisibilityEvent>();
    if (!parsed) {
      dprint(
        "Ignoring malformed ToggleVRViewVisibility event: {}",
        parsed.error().what);
      co_return;
    }
    co_await this->ChangeVRViewVisibility(
      parsed->mKneeboard, UserAction::TOGGLE_VISIBILITY);
    co_return;
  }

  if (ev.name == APIEvent::EVT_SET_VR_VIEW_OPACITY) {
    const auto parsed = ev.TryParsedValue<SetVRViewOpacityEvent>();
    if (!parsed) {
      dprint(
        "Ignoring malformed SetVRViewOpacity event: {}", parsed.error().what);
      co_return;
    }
    co_await this->SetVRViewOpacity(*parsed);
    co_return;
  }

  this->evAPIEvent.Emit(ev);
}

std::shared_ptr<KneeboardView> KneeboardState::GetTargetView(
  const BaseSetTabEvent& extra) const {
  std::shared_ptr<KneeboardView> view;
  if (extra.mKneeboard == 0) {
    view = GetViewForGlobalInput();
  } else if (extra.mKneeboard <= mViews.size()) {
    view = mViews.at(extra.mKneeboard - 1);
  } else {
    dprint(
      "Requested kneeboard index {} does not exist, using active "
      "kneeboard",
      extra.mKneeboard);
    view = GetViewForGlobalInput();
  }
  if (!view) {
    dprint("No active kneeboard, so can not set tab");
  }
  return view;
}

void KneeboardState::SetCurrentTab(
  const std::shared_ptr<KneeboardView>& view,
  const std::shared_ptr<ITab>& tab,
  const BaseSetTabEvent& extra) {
  const EventDelay delay;// lock must be released first
  const std::unique_lock lock(*this);

  view->SetCurrentTabByRuntimeID(tab->GetRuntimeID());
  const auto pageIDs = tab->GetPageIDs();
  const auto pageCount = pageIDs.size();
  if (extra.mPageNumber != 0 && pageCount > 1) {
    const auto pageIndex = extra.mPageNumber - 1;
    if (pageIndex < pageCount) {
      view->GetCurrentTabView()->SetPageID(pageIDs.at(pageIndex));
    } else {
      dprint("Requested page index {} >= count {}", pageIndex, pageCount);
    }
  }
}

void KneeboardState::ShowOnKneeboard(
  const winrt::guid& kneeboard,
  const ITab::RuntimeID app) {
  const EventDelay delay;// lock must be released first
  const std::unique_lock lock(*this);

  const auto it =
    std::ranges::find(mViews, kneeboard, &KneeboardView::GetPersistentGUID);
  if (
    it == mViews.end()
    || !std::ranges::contains((*it)->GetRootTabs(), app, &ITab::GetRuntimeID)) {
    return;
  }

  // Page IDs belong to the app, so they're the same in every view of it
  const auto window = mAppPagesOpened.contains(app)
    ? mAppWindowView->GetTabViewByID(app)
    : nullptr;
  if (window && window->GetTabMode() == TabMode::Normal) {
    (*it)->GoToBookmark({app, window->GetPageID()});
    return;
  }
  (*it)->SetCurrentTabByRuntimeID(app);
}

void KneeboardState::NotifyAppPageOpened(const ITab::RuntimeID app) {
  mAppPagesOpened.insert(app);
}

std::vector<std::shared_ptr<UserInputDevice>> KneeboardState::GetInputDevices()
  const {
  std::vector<std::shared_ptr<UserInputDevice>> devices;
  // Both are gone once the app is closing
  if (mTabletInput) {
    devices.append_range(mTabletInput->GetDevices());
  }
  if (mDirectInput) {
    devices.append_range(mDirectInput->GetDevices());
  }
  return devices;
}

Kneeboards KneeboardState::GetKneeboards() const {
  return {mSettings.mViews, mSettings.mKneeboardApps};
}

task<void> KneeboardState::SetKneeboards(const Kneeboards& value) {
  const EventDelay delay;// lock must be released first
  const std::unique_lock lock(*this);

  mSettings.mViews = value.mViews;
  mSettings.mKneeboardApps = value.mApps;
  this->InitializeViews();
  mPluginRuntime->Reschedule();

  this->SaveSettings();
  this->SetRepaintNeeded();
  co_return;
}

void KneeboardState::ChangeKneeboards(
  const winrt::guid& profile,
  std::function<void(Kneeboards&)> change,
  std::function<void()> done) {
  mKneeboardChanges.push({profile, std::move(change), std::move(done)});
  this->EnqueueOrderedEvent(
    std::bind_front(&KneeboardState::ApplyNextKneeboardChange, this));
}

task<void> KneeboardState::ApplyNextKneeboardChange() {
  // `FinishKneeboardChanges()` may have been faster
  if (mKneeboardChanges.empty()) {
    co_return;
  }
  const auto it = std::move(mKneeboardChanges.front());
  mKneeboardChanges.pop();
  if (mProfiles.mActiveProfile == it.mProfile) {
    const auto before = this->GetKneeboards();
    auto after = before;
    it.mChange(after);
    if (after.mViews != before.mViews || after.mApps != before.mApps) {
      co_await this->SetKneeboards(after);
    }
  }
  if (it.mDone) {
    it.mDone();
  }
}

task<void> KneeboardState::FinishKneeboardChanges() {
  while (!mKneeboardChanges.empty()) {
    co_await this->ApplyNextKneeboardChange();
  }
}

task<void> KneeboardState::SetViewsSettings(const ViewsSettings& value) {
  const Kneeboards kneeboards {value, mSettings.mKneeboardApps};
  co_await this->SetKneeboards(kneeboards);
}

task<void> KneeboardState::SetKneeboardAppsSettings(
  const KneeboardAppsSettings& value) {
  const Kneeboards kneeboards {mSettings.mViews, value};
  co_await this->SetKneeboards(kneeboards);
}

std::vector<std::shared_ptr<ITab>> KneeboardState::GetTabsForKneeboard(
  const winrt::guid& kneeboard) const {
  const auto tabs = mTabsList->GetTabs();
  const auto ids = ResolveKneeboardApps(
    GetAppList(mSettings.mKneeboardApps, kneeboard),
    tabs | std::views::transform(&ITab::GetPersistentID)
      | std::ranges::to<Guids>());
  return ids | std::views::transform([&](const auto& id) {
           return *std::ranges::find(tabs, id, &ITab::GetPersistentID);
         })
    | std::ranges::to<std::vector>();
}

task<void> KneeboardState::SetUISettings(const UISettings& value) {
  const EventDelay delay;// lock must be released first
  const std::unique_lock lock(*this);
  mSettings.mUI = value;
  this->SaveSettings();

  this->SetRepaintNeeded();

  co_return;
}

task<void> KneeboardState::SetVRSettings(const VRSettings& value) {
  const EventDelay delay;// lock must be released first
  const std::unique_lock lock(*this);

  if (value.mEnableSteamVR != mSettings.mVR.mEnableSteamVR) {
    if (!value.mEnableSteamVR) {
      mOpenVRThread = {};
    } else {
      this->StartOpenVRThread();
    }
  }

  if (value.mEnableGazeInputFocus != mSettings.mVR.mEnableGazeInputFocus) {
    if (const auto view = GetInGameViewForGlobalInput()) {
      view->PostCursorEvent({});
    }
    mGlobalInputViewIndex = 0;
    std::ignore = this->EnsureActiveInGameViewIsVisible();
    this->evActiveViewChangedEvent.Emit();
  }

  mSettings.mVR = value;
  this->SaveSettings();
  this->SetRepaintNeeded();

  co_return;
}

task<void> KneeboardState::SetAppSettings(const AppSettings& value) {
  const EventDelay delay;// lock must be released first
  bool unitsChanged = false;
  {
    const std::unique_lock lock(*this);
    unitsChanged = value.mUnits != mSettings.mApp.mUnits;
    mSettings.mApp = value;
    this->SaveSettings();
  }
  if (unitsChanged) {
    this->evUnitsChangedEvent.Emit();
  }
  co_return;
}

TabsList* KneeboardState::GetTabsList() const { return mTabsList.get(); }

InterprocessRenderer* KneeboardState::GetInterprocessRenderer() const {
  return mInterprocessRenderer.get();
}

std::shared_ptr<TabletInputAdapter> KneeboardState::GetTabletInputAdapter()
  const {
  return mTabletInput;
}

std::optional<GameProcess> KneeboardState::GetCurrentGame() const {
  return mCurrentGame;
}

std::optional<GameProcess> KneeboardState::GetMostRecentGame() const {
  return mMostRecentGame;
}

ProfileSettings KneeboardState::GetProfileSettings() const { return mProfiles; }

task<void> KneeboardState::SetProfileSettings(
  ProfileSettings profiles,
  std::source_location caller) {
  if (profiles.mActiveProfile != mProfiles.mActiveProfile) {
    dprint(
      "Switching to profile: '{}' - caller: {}",
      profiles.mActiveProfile,
      caller);
  }
  // We want the evSettingsChanged event in particular to be emitted
  // first, so that we don't save
  mSaveSettingsEnabled = false;
  const scope_exit storeFutureChanges(
    [this]() { mSaveSettingsEnabled = true; });

  const EventDelay delay;// lock must be released first
  std::unique_lock lock(*this);

  this->evCurrentProfileChangedEvent.Emit();
  this->evProfileSettingsChangedEvent.Emit();

  const auto oldID = mProfiles.mActiveProfile;
  mProfiles = profiles;
  if (!mProfiles.mEnabled) {
    mProfiles.mActiveProfile = profiles.mDefaultProfile;
  }
  mProfiles.Save();

  const auto newID = mProfiles.mActiveProfile;
  if (oldID == newID) {
    co_return;
  }

  const auto newSettings =
    Settings::Load(mProfiles.mDefaultProfile, mProfiles.mActiveProfile);
  const auto oldKneeboards = this->GetKneeboards();
  mSettings = newSettings;
  // Loading the apps takes a while, and frames are drawn and events are handled
  // meanwhile. Until it's done, `mViews` still matches the old kneeboards.
  mSettings.mViews = oldKneeboards.mViews;
  mSettings.mKneeboardApps = oldKneeboards.mApps;

  // Avoid partially overwriting the new profile with
  // the old profile

  co_await mTabsList->LoadSettings(newSettings.mTabs);
  const Kneeboards newKneeboards {
    newSettings.mViews, newSettings.mKneeboardApps};
  co_await this->SetKneeboards(newKneeboards);

  co_await this->SetAppSettings(newSettings.mApp);
  co_await this->SetDoodlesSettings(newSettings.mDoodles);
  mDirectInput->LoadSettings(newSettings.mDirectInput);
  mTabletInput->LoadSettings(newSettings.mTabletInput);
  co_await this->SetVRSettings(newSettings.mVR);

  this->evSettingsChangedEvent.Emit();
  this->SetRepaintNeeded();
}

void KneeboardState::SaveSettings() {
  if (!mSaveSettingsEnabled) {
    return;
  }

  if (mTabsList) {
    mSettings.mTabs = mTabsList->GetSettings();
  }
  if (mTabletInput) {
    mSettings.mTabletInput = mTabletInput->GetSettings();
  }
  if (mDirectInput) {
    mSettings.mDirectInput = mDirectInput->GetSettings();
  }

  mSettings.Save(mProfiles.mDefaultProfile, mProfiles.mActiveProfile);
  evSettingsChangedEvent.Emit();
}

task<void> KneeboardState::SetDoodlesSettings(const DoodleSettings& value) {
  const EventDelay delay;// lock must be released first
  const std::unique_lock lock(*this);
  mSettings.mDoodles = value;
  this->SaveSettings();
  co_return;
}

task<void> KneeboardState::SetTextSettings(const TextSettings& value) {
  const EventDelay delay;// lock must be released first
  const std::unique_lock lock(*this);
  mSettings.mText = value;
  this->SaveSettings();
  co_return;
}

void KneeboardState::StartOpenVRThread() {
  mOpenVRThread = {
    "OKB OpenVR Client",
    [](std::stop_token stopToken) -> task<void> {
      TraceLoggingWrite(gTraceProvider, "OpenVRThread/Start");
      {
        try {
          SteamVRKneeboard steamVR;
          co_await steamVR.Run(stopToken);
        } catch (const D3D11Resources::UnusableError& e) {
          MessageBoxA(
            nullptr,
            std::format(
              "Failed to start OpenVR overlay:\n\n{}\n\nSee "
              "https://go.openkneeboard.com/d3d11-unusable",
              e.what())
              .c_str(),
            "Direct3D11 is unusable",
            MB_OK | MB_ICONERROR);
        }
      }
      TraceLoggingWrite(gTraceProvider, "OpenVRThread/Stop");
    },
  };
}

void KneeboardState::StartTabletInput() {
  mTabletInput = TabletInputAdapter::Create(this, mSettings.mTabletInput);
  AddEventListener(
    mTabletInput->evDeviceConnectedEvent, this->evInputDevicesChangedEvent);
  AddEventListener(mTabletInput->evUserActionEvent, [this](auto action) {
    this->EnqueueOrderedEvent(
      std::bind_front(&KneeboardState::PostUserAction, this, action));
  });
  AddEventListener(
    mTabletInput->evSettingsChangedEvent,
    std::bind_front(&KneeboardState::SaveSettings, this));
}

task<void> KneeboardState::SetDirectInputSettings(
  const DirectInputSettings& settings) {
  const EventDelay delay;// lock must be released first
  const std::unique_lock lock(*this);

  mDirectInput->LoadSettings(settings);
  co_return;
}

task<void> KneeboardState::SetTabletInputSettings(
  const TabletSettings& settings) {
  const EventDelay delay;// lock must be released first
  const std::unique_lock lock(*this);
  mTabletInput->LoadSettings(settings);
  co_return;
}

task<void> KneeboardState::SetTabsSettings(const nlohmann::json& j) {
  const EventDelay delay;// lock must be released first
  const std::unique_lock lock(*this);
  co_await mTabsList->LoadSettings(j);
}

task<void> KneeboardState::ReleaseExclusiveResources() {
  OPENKNEEBOARD_TraceLoggingCoro("ReleaseExclusiveResources");
  mOpenVRThread = {};
  mInterprocessRenderer = {};
  mAPIEventServer = {};

  co_await this->StopTabletInput();
  co_return;
}

task<void> KneeboardState::StopTabletInput() {
  OPENKNEEBOARD_TraceLoggingCoro("KneeboardState::StopTabletInput()");
  if (mTabletInput) {
    co_await mTabletInput->DisposeAsync();
    mTabletInput = {};
  }
}

void KneeboardState::AcquireExclusiveResources() {
  mInterprocessRenderer = InterprocessRenderer::Create(mDXResources, this);
  if (mSettings.mVR.mEnableSteamVR) {
    StartOpenVRThread();
  }

  StartTabletInput();

  mAPIEventServer = APIEventServer::Create();
  AddEventListener(
    mAPIEventServer->evAPIEvent,
    std::bind_front(&KneeboardState::OnAPIEvent, this));
}

task<void> KneeboardState::NudgeVRView(const NudgeVRViewEvent& event) {
  std::shared_ptr<KneeboardView> kneeboard;
  if (event.mKneeboard == 0) {
    kneeboard = GetVRViewForGlobalInput();
  } else if (event.mKneeboard <= mViews.size()) {
    kneeboard = mViews.at(event.mKneeboard - 1);
  }
  if (!kneeboard) {
    dprint("NudgeVRView: kneeboard {} does not exist", event.mKneeboard);
    co_return;
  }

  auto viewsSettings = mSettings.mViews;
  auto view = std::ranges::find(
    viewsSettings.mViews, kneeboard->GetPersistentGUID(), &ViewSettings::mGuid);
  if (
    view == viewsSettings.mViews.end()
    || view->mVR.GetType() != ViewVRSettings::Type::Independent) {
    dprint(
      "NudgeVRView: kneeboard {} does not have its own VR settings",
      event.mKneeboard);
    co_return;
  }

  for (const auto& delta:
       {event.mX,
        event.mEyeY,
        event.mZ,
        event.mRX,
        event.mRY,
        event.mRZ,
        event.mMaxWidth,
        event.mMaxHeight}) {
    if (delta && !std::isfinite(*delta)) {
      dprint("NudgeVRView: ignoring event with a non-finite value");
      co_return;
    }
  }

  auto config = view->mVR.GetIndependentSettings();
  auto& pose = config.mPose;
  auto& size = config.mMaximumPhysicalSize;
  const auto nudge = [](float& value, const std::optional<float>& delta) {
    if (delta) {
      value += *delta;
    }
  };
  // Keep rotations within +/- pi, the range the settings app shows
  const auto nudgeAngle = [](float& value, const std::optional<float>& delta) {
    if (delta) {
      value = std::remainder(value + *delta, 2 * std::numbers::pi_v<float>);
    }
  };
  nudge(pose.mX, event.mX);
  nudge(pose.mEyeY, event.mEyeY);
  nudge(pose.mZ, event.mZ);
  nudgeAngle(pose.mRX, event.mRX);
  nudgeAngle(pose.mRY, event.mRY);
  nudgeAngle(pose.mRZ, event.mRZ);
  nudge(size.mWidth, event.mMaxWidth);
  nudge(size.mHeight, event.mMaxHeight);
  // A nudge can't make the kneeboard vanish or flip
  size.mWidth = std::max(size.mWidth, 0.01f);
  size.mHeight = std::max(size.mHeight, 0.01f);

  view->mVR.SetIndependentSettings(config);
  co_await this->SetViewsSettings(viewsSettings);
}

task<void> KneeboardState::ChangeVRViewVisibility(
  uint8_t kneeboardIndex,
  UserAction action) {
  // The active view is always visible: showing it does nothing, toggling hides
  if (kneeboardIndex == 0 && action != UserAction::HIDE) {
    dprint(
      "Ignoring {} for the active kneeboard; a kneeboard number is required",
      to_string(action));
    co_return;
  }

  if (
    action == UserAction::TOGGLE_VISIBILITY
    && co_await this->ShowAllViewsIfAllHidden()) {
    co_return;
  }

  std::shared_ptr<KneeboardView> kneeboard;
  if (kneeboardIndex == 0) {
    kneeboard = GetVRViewForGlobalInput();
  } else if (kneeboardIndex <= mViews.size()) {
    kneeboard = mViews.at(kneeboardIndex - 1);
  }
  if (!kneeboard) {
    dprint("Can not change visibility of kneeboard {}", kneeboardIndex);
    co_return;
  }

  auto viewsSettings = mSettings.mViews;
  auto view = std::ranges::find(
    viewsSettings.mViews, kneeboard->GetPersistentGUID(), &ViewSettings::mGuid);
  if (view == viewsSettings.mViews.end()) {
    dprint("Kneeboard {} is not in the settings", kneeboardIndex);
    co_return;
  }

  const bool visible = (action == UserAction::SHOW)
    || (action == UserAction::TOGGLE_VISIBILITY && !view->mVR.mEnabled);
  if (visible == view->mVR.mEnabled) {
    co_return;
  }
  view->mVR.mEnabled = visible;
  co_await this->SetViewsSettings(viewsSettings);
}

task<bool> KneeboardState::ShowAllViewsIfAllHidden() {
  auto viewsSettings = mSettings.mViews;
  auto& views = viewsSettings.mViews;
  if (views.empty() || std::ranges::any_of(views, [](const auto& view) {
        return view.mVR.mEnabled;
      })) {
    co_return false;
  }
  dprint("Every view is hidden in VR; showing all of them");
  for (auto& view: views) {
    view.mVR.mEnabled = true;
  }
  co_await this->SetViewsSettings(viewsSettings);
  co_return true;
}

task<void> KneeboardState::SetVRViewOpacity(
  const SetVRViewOpacityEvent& event) {
  std::shared_ptr<KneeboardView> kneeboard;
  if (event.mKneeboard == 0) {
    kneeboard = GetVRViewForGlobalInput();
  } else if (event.mKneeboard <= mViews.size()) {
    kneeboard = mViews.at(event.mKneeboard - 1);
  }
  if (!kneeboard) {
    dprint("SetVRViewOpacity: kneeboard {} does not exist", event.mKneeboard);
    co_return;
  }

  if (!std::isfinite(event.mValue)) {
    dprint("SetVRViewOpacity: ignoring event with a non-finite value");
    co_return;
  }

  auto viewsSettings = mSettings.mViews;
  auto view = std::ranges::find(
    viewsSettings.mViews, kneeboard->GetPersistentGUID(), &ViewSettings::mGuid);
  // A mirror has no independent opacity; it inherits the view it mirrors.
  if (
    view == viewsSettings.mViews.end()
    || view->mVR.GetType() != ViewVRSettings::Type::Independent) {
    dprint(
      "SetVRViewOpacity: kneeboard {} does not have its own VR settings",
      event.mKneeboard);
    co_return;
  }

  auto config = view->mVR.GetIndependentSettings();
  const auto apply = [&event](float& value) {
    using Action = SetVRViewOpacityEvent::Action;
    value = std::clamp(
      (event.mAction == Action::Add) ? (value + event.mValue) : event.mValue,
      0.0f,
      1.0f);
  };
  using Target = SetVRViewOpacityEvent::Target;
  switch (event.mTarget) {
    case Target::Gaze:
      apply(config.mOpacity.mGaze);
      break;
    case Target::Normal:
      apply(config.mOpacity.mNormal);
      break;
    case Target::Both:
      // Each opacity is changed and clamped on its own, so with `Add`, the
      // gap between them is kept until one of them reaches 0 or 1.
      apply(config.mOpacity.mGaze);
      apply(config.mOpacity.mNormal);
      break;
  }

  if (config.mOpacity == view->mVR.GetIndependentSettings().mOpacity) {
    co_return;
  }
  view->mVR.SetIndependentSettings(config);
  co_await this->SetViewsSettings(viewsSettings);
}

task<void> KneeboardState::SwitchProfile(Direction direction) {
  if (!mProfiles.mEnabled) {
    co_return;
  }
  const auto count = mProfiles.mProfiles.size();
  if (count < 2) {
    co_return;
  }
  const auto profiles = mProfiles.GetSortedProfiles();
  using Profile = ProfileSettings::Profile;
  const auto it =
    std::ranges::find(profiles, mProfiles.mActiveProfile, &Profile::mGuid);
  if (it == profiles.end()) {
    dprint(
      "Current profile '{}' is not in profiles list.",
      mProfiles.mActiveProfile);
    co_return;
  }
  const auto oldIdx = it - profiles.begin();
  const auto nextIdx =
    (direction == Direction::Previous) ? (oldIdx - 1) : (oldIdx + 1);
  if (!mProfiles.mLoopProfiles) {
    if (nextIdx < 0 || nextIdx >= count) {
      dprint("Ignoring profile switch request, looping disabled");
      co_return;
    }
  }

  auto settings = mProfiles;
  settings.mActiveProfile =
    (profiles.begin() + ((nextIdx + count) % count))->mGuid;
  co_await this->SetProfileSettings(settings);
}

bool KneeboardState::IsRepaintNeeded() const { return mNeedsRepaint; }

void KneeboardState::SetRepaintNeeded() {
  OPENKNEEBOARD_TraceLoggingWrite("KneeboardState::SetRepaintNeeded()");
  mNeedsRepaint = true;
}

void KneeboardState::Repainted() { mNeedsRepaint = false; }

void KneeboardState::lock() {
  if (mUniqueLockThread != std::this_thread::get_id()) {
    mMutex.lock();
    mUniqueLockThread = std::this_thread::get_id();
    OPENKNEEBOARD_ASSERT(mUniqueLockDepth == 0);
  }
  ++mUniqueLockDepth;
}

bool KneeboardState::try_lock() {
  if (mUniqueLockThread != std::this_thread::get_id()) {
    const auto success = mMutex.try_lock();
    if (!success) {
      return false;
    }
    mUniqueLockThread = std::this_thread::get_id();
    OPENKNEEBOARD_ASSERT(mUniqueLockDepth == 0);
  }
  ++mUniqueLockDepth;
  return true;
}

void KneeboardState::unlock() {
  OPENKNEEBOARD_ASSERT(mUniqueLockThread == std::this_thread::get_id());
  OPENKNEEBOARD_ASSERT(mUniqueLockDepth > 0);
  if (--mUniqueLockDepth == 0) {
    mUniqueLockThread = std::nullopt;
    mMutex.unlock();
  }
}

void KneeboardState::lock_shared() { mMutex.lock_shared(); }

bool KneeboardState::try_lock_shared() { return mMutex.try_lock_shared(); }

void KneeboardState::unlock_shared() { mMutex.unlock_shared(); }

void KneeboardState::InitializeViews() {
  const auto oldViews = std::exchange(mViews, {});

  for (const auto& config: mSettings.mViews.mViews) {
    const auto it = std::ranges::find(
      oldViews, config.mGuid, &KneeboardView::GetPersistentGUID);
    if (it != oldViews.end()) {
      (*it)->SetName(config.mName);
      mViews.push_back(*it);
      continue;
    }

    mViews.push_back(
      KneeboardView::Create(mDXResources, this, config.mGuid, config.mName));
    AddEventListener(
      mViews.back()->evNeedsRepaintEvent,
      std::bind_front(&KneeboardState::SetRepaintNeeded, this));
  }

  // Never one of `mViews`, so there is a view even without any kneeboards
  if (!mAppWindowView) {
    mAppWindowView = KneeboardView::Create(
      mDXResources, this, {}, "OKB internal app window view");
    AddEventListener(
      mAppWindowView->evNeedsRepaintEvent,
      std::bind_front(&KneeboardState::SetRepaintNeeded, this));
  }

  this->ApplyAppsToViews();

  bool viewChanged = false;
  const auto active =
    ClampActiveKneeboard(mGlobalInputViewIndex, mViews.size()).value_or(0);
  if (active != mGlobalInputViewIndex) {
    mGlobalInputViewIndex = active;
    viewChanged = true;
  }
  if (this->EnsureActiveInGameViewIsVisible()) {
    viewChanged = true;
  }

  if (viewChanged) {
    evActiveViewChangedEvent.Emit();
  }
  this->SetRepaintNeeded();
}

void KneeboardState::ApplyAppsToViews() {
  const EventDelay delay;// listeners see every view's new apps
  const auto getIDs = [](const std::vector<std::shared_ptr<ITab>>& tabs) {
    return tabs | std::views::transform(&ITab::GetRuntimeID)
      | std::ranges::to<std::vector>();
  };
  const auto getApps = [&](const std::shared_ptr<KneeboardView>& view) {
    return getIDs(this->GetTabsForKneeboard(view->GetPersistentGUID()));
  };

  // A swap lasts until either kneeboard's apps change
  if (mSwappedViews) {
    const auto& [a, b] = *mSwappedViews;
    const auto& oldA = mAppliedApps[a->GetPersistentGUID()].mApps;
    const auto& oldB = mAppliedApps[b->GetPersistentGUID()].mApps;
    const bool stillFirstTwo =
      mViews.size() >= 2 && mViews.at(0) == a && mViews.at(1) == b;
    if (!stillFirstTwo || getApps(a) != oldA || getApps(b) != oldB) {
      // With the same apps on both, there's no list to put back
      if (oldA != oldB) {
        a->SwapState(*b);
      }
      mSwappedViews.reset();
    }
  }

  const auto lastApplied = std::exchange(mAppliedApps, {});
  for (const auto& view: mViews) {
    const auto id = view->GetPersistentGUID();
    const auto config =
      std::ranges::find(mSettings.mViews.mViews, id, &ViewSettings::mGuid);
    const auto defaultApp = (config == mSettings.mViews.mViews.end())
      ? winrt::guid {}
      : config->mDefaultTabID;
    const auto tabs = this->GetTabsForKneeboard(id);
    const AppliedApps apps {getIDs(tabs), defaultApp};
    const auto last = lastApplied.find(id);
    const bool isNew = last == lastApplied.end();

    // While swapped, the app being shown is from the other kneeboard's list,
    // so it only counts as gone when the list changes. Loading a profile
    // replaces every app, even those with the same ID.
    bool shownAppStays = true;
    if (isNew || apps.mApps != last->second.mApps) {
      const auto tabView = view->GetCurrentTabView();
      const auto tab = tabView ? tabView->GetRootTab().lock() : nullptr;
      shownAppStays =
        tab && std::ranges::contains(apps.mApps, tab->GetRuntimeID());
      view->SetTabs(tabs);
    }

    if (
      ShouldShowDefaultApp(
        defaultApp,
        isNew ? std::nullopt : std::optional {last->second.mDefaultApp},
        shownAppStays)) {
      const auto shown = view->GetRootTabs();
      const auto it =
        std::ranges::find(shown, defaultApp, &ITab::GetPersistentID);
      if (it != shown.end()) {
        dprint(
          "Setting view '{}' ({}) to default tab '{}' ({})",
          view->GetName(),
          id,
          (*it)->GetTitle(),
          defaultApp);
        view->SetCurrentTabByRuntimeID((*it)->GetRuntimeID());
      } else {
        dprint(
          "Couldn't find default tab {} for view '{}' ({})",
          defaultApp,
          view->GetName(),
          id);
      }
    }
    mAppliedApps.emplace(id, apps);
  }

  if (mAppWindowView) {
    mAppWindowView->SetTabs(mTabsList->GetTabs());
  }
}

void KneeboardState::BeforeFrame() {
  OPENKNEEBOARD_TraceLoggingScope("KneeboardState::BeforeFrame()");

  const auto px = SHM::ActiveConsumers::Get().mNonVRPixelSize;
  if (px == mLastNonVRPixelSize) {
    return;
  }
  mLastNonVRPixelSize = px;
  this->SetRepaintNeeded();
}

void KneeboardState::AfterFrame(FramePostEventKind) {
  OPENKNEEBOARD_TraceLoggingScope("KneeboardState::AfterFrame()");

  const auto consumers = SHM::ActiveConsumers::Get();

  const auto mouseHookActive = consumers.mActiveViewID
    && KneeboardViewID::FromTemporaryValue(consumers.mActiveViewID)
    && ((std::chrono::steady_clock::now() - consumers.AnyVR())
        < std::chrono::seconds(1))
    && (!mTabletInput->HaveAnyTablet());

  if (!mouseHookActive) {
    mGlobalMouseHook.reset();
  } else if (!mGlobalMouseHook) {
    mGlobalMouseHook = GlobalMouseHook::Get(this);
  }

  const auto inputViewID =
    KneeboardViewID::FromTemporaryValue(consumers.mGlobalInputViewID);
  if (!inputViewID) {
    return;
  }

  const auto activeView = this->GetVRViewForGlobalInput();
  if (activeView && activeView->GetRuntimeID() == inputViewID) {
    return;
  }

  this->SetInGameViewForGlobalInput(inputViewID);
}

#define IT(cpptype, name) \
  cpptype KneeboardState::Get##name##Settings() const { \
    return mSettings.m##name; \
  } \
  task<void> KneeboardState::Reset##name##Settings() { \
    auto newSettings = mSettings; \
    newSettings.Reset##name##Section( \
      mProfiles.mDefaultProfile, mProfiles.mActiveProfile); \
    co_await this->Set##name##Settings(newSettings.m##name); \
  }
OPENKNEEBOARD_SETTINGS_SECTIONS
#undef IT

task<void> KneeboardState::RestoreVRPageDefaults() {
  auto defaults = mSettings;
  // Also removes the file, so that this profile follows the default one again
  defaults.ResetVRSection(mProfiles.mDefaultProfile, mProfiles.mActiveProfile);
  co_await this->SetVRSettings(WithVRPageDefaults(mSettings.mVR, defaults.mVR));
}

}// namespace OpenKneeboard
