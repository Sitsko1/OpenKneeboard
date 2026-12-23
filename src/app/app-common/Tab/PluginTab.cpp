// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.

#include <OpenKneeboard/ChromiumPageSource.hpp>
#include <OpenKneeboard/D2DErrorRenderer.hpp>
#include <OpenKneeboard/IHasDisposeAsync.hpp>
#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/PluginRuntime.hpp>
#include <OpenKneeboard/PluginSettings.hpp>
#include <OpenKneeboard/PluginStore.hpp>
#include <OpenKneeboard/PluginTab.hpp>

#include <OpenKneeboard/format/filesystem.hpp>
#include <OpenKneeboard/semver.hpp>
#include <OpenKneeboard/version.hpp>

#include <Shlwapi.h>

#include <wininet.h>

namespace OpenKneeboard {

PluginTab::PluginTab(
  const audited_ptr<DXResources>& dxr,
  KneeboardState* kbs,
  const winrt::guid& persistentID,
  std::string_view title,
  const Settings& settings)
  : TabBase(persistentID, title),
    PageSourceWithDelegates(dxr, kbs),
    mDXResources(dxr),
    mKneeboard(kbs),
    mSettings(settings) {
  mErrorRenderer = std::make_unique<D2DErrorRenderer>(dxr);
  mStatusToken = AddEventListener(
    kbs->GetPluginRuntime()->evStatusChanged,
    [this](const std::string& pluginID) {
      if (!mPluginID.empty() && pluginID == mPluginID) {
        this->OnPluginStatusChanged();
      }
    });
}

task<std::shared_ptr<PluginTab>> PluginTab::Create(
  const audited_ptr<DXResources>& dxr,
  KneeboardState* kbs,
  const winrt::guid& persistentID,
  std::string_view title,
  const Settings& settings) {
  std::shared_ptr<PluginTab> ret {
    new PluginTab(dxr, kbs, persistentID, title, settings)};
  co_await ret->Load();
  co_return ret;
}

PluginTab::~PluginTab() { this->RemoveEventListener(mStatusToken); }

std::string PluginTab::GetGlyph() const {
  static const std::string sDefault = "\uea86";// puzzle

  if (!mTabType) {
    return sDefault;
  }

  if (mTabType->mGlyph.empty()) {
    return sDefault;
  }

  return mTabType->mGlyph;
}

nlohmann::json PluginTab::GetSettings() const { return mSettings; }

task<void> PluginTab::Reload() {
  co_await this->Load();
  // Only an explicit reload (user, or after a plugin update) restarts the
  // back end; creating a tab must not lose a running back end's state.
  if (!mPluginID.empty()) {
    mKneeboard->GetPluginRuntime()->OnTabReloaded(mPluginID);
  }
}

task<void> PluginTab::Load() {
  // Everything has to be from the same version of the plugin, so if another
  // load starts during a wait, this one leaves the rest to it.
  const auto load = ++mLoadCount;
  const auto disposable =
    std::dynamic_pointer_cast<IHasDisposeAsync>(mDelegate);
  if (disposable) {
    co_await disposable->DisposeAsync();
    if (load != mLoadCount) {
      co_return;
    }
  }

  mState = State::Uninit;
  mDelegate = nullptr;
  mTabType = std::nullopt;
  mPluginID.clear();
  mStoppedReason.clear();

  // Before anything is awaited: meanwhile, settings would be ignored
  Plugin plugin {};
  for (auto&& it: mKneeboard->GetPluginStore()->GetPlugins()) {
    for (auto&& tabType: it.mTabTypes) {
      if (tabType.mID == mSettings.mPluginTabTypeID) {
        mTabType = tabType;
        plugin = it;
        break;
      }
    }
  }
  co_await this->SetDelegates({});
  if (load != mLoadCount) {
    co_return;
  }

  if (!mTabType) {
    mState = State::PluginNotFound;
    dprint.Error(
      "Couldn't find plugin and implementation for tab type `{}`",
      mSettings.mPluginTabTypeID);
    co_return;
  }

  if (
    CompareVersions(plugin.mMetadata.mOKBMinimumVersion, Version::ReleaseName)
    == ThreeWayCompareResult::GreaterThan) {
    dprint.Warning("OpenKneeboard is too old for plugin `{}`", plugin.mID);
    mState = State::OpenKneeboardTooOld;
    co_return;
  }

  using Kind = Plugin::TabType::Implementation;
  switch (mTabType->mImplementation) {
    case Kind::WebBrowser: {
      const auto args = std::get<Plugin::TabType::WebBrowserArgs>(
        mTabType->mImplementationArgs);
      WebPageSourceSettings settings {
        .mInitialSize = args.mInitialSize,
        .mIntegrateWithSimHub = false,
        .mURI = args.mURI,
      };

      const std::string_view pluginScheme {"plugin://"};
      if (settings.mURI.starts_with(pluginScheme)) {
        const auto vhost =
          std::format("{}.openkneeboardplugins.localhost", plugin.GetIDHash());
        const auto path = plugin.mJSONPath.parent_path();
        settings.mVirtualHosts.emplace(vhost, path);
        settings.mURI.replace(
          0, pluginScheme.size(), std::format("https://{}/", vhost));
        dprint(
          "🧩 Serving plugin '{}' from `https://{}` => `{}`",
          plugin.mID,
          vhost,
          path);
      }
      if (plugin.HasComponent() && plugin.mPermissions.mUITab) {
        settings.mPluginID = plugin.mID;
      }
      settings.mAppSettings = this->GetAppSettings();

      const auto delegate = co_await ChromiumPageSource::Create(
        mDXResources, mKneeboard, WebPageSourceKind::Plugin, settings);
      if (load != mLoadCount) {
        co_return;
      }
      mDelegate = delegate;
      // They can have changed during the wait
      delegate->SetAppSettings(this->GetAppSettings());
      co_await this->SetDelegates({mDelegate});
      if (load != mLoadCount) {
        co_return;
      }
      mState = State::OK;
      if (plugin.HasComponent()) {
        mPluginID = plugin.mID;
        this->OnPluginStatusChanged();
      }
      co_return;
    }
    default:
      dprint("Unrecognized plugin implementation");
      OPENKNEEBOARD_BREAK;
      co_return;
  }
}

void PluginTab::PostCustomAction(
  KneeboardViewID viewID,
  std::string_view id,
  const nlohmann::json& arg) {
  if (!mTabType) {
    return;
  }

  if (!id.starts_with(mTabType->mID + ";")) {
    return;
  }

  const auto actions = mTabType->mCustomActions;
  const auto it = std::ranges::find(actions, id, &Plugin::CustomAction::mID);
  if (it == actions.end()) {
    dprint(
      "Action ID `{}` seems to be for tab `{}`, but action ID is not "
      "recognized",
      mTabType->mID,
      id);
    return;
  }

  const auto postable =
    std::dynamic_pointer_cast<ChromiumPageSource>(mDelegate);
  if (postable) {
    postable->PostCustomAction(viewID, id, arg);
  }
}

std::string PluginTab::GetPluginTabTypeID() const noexcept {
  return mSettings.mPluginTabTypeID;
}

std::vector<Plugin::TabType::Setting> PluginTab::GetDeclaredAppSettings()
  const {
  return mTabType ? mTabType->mSettings
                  : std::vector<Plugin::TabType::Setting> {};
}

nlohmann::json PluginTab::GetAppSettings() const {
  if (!mTabType) {
    return nlohmann::json::object();
  }
  return ResolvePluginSettings(*mTabType, mSettings.mAppSettings);
}

void PluginTab::SetAppSetting(std::string_view id, nlohmann::json value) {
  if (
    mTabType
    && SetPluginSetting(*mTabType, mSettings.mAppSettings, id, value)) {
    if (
      const auto page =
        std::dynamic_pointer_cast<ChromiumPageSource>(mDelegate)) {
      page->SetAppSettings(this->GetAppSettings());
    }
    evSettingsChangedEvent.Emit();
  }
}

void PluginTab::OnPluginStatusChanged() {
  if (
    mState == State::Uninit || mState == State::PluginNotFound
    || mState == State::OpenKneeboardTooOld) {
    return;
  }
  using RuntimeState = PluginRuntime::State;
  const auto status = mKneeboard->GetPluginRuntime()->GetStatus(mPluginID);
  auto state = State::OK;
  if (status.mState == RuntimeState::ApprovalNeeded) {
    state = State::ApprovalNeeded;
  } else if (status.mState == RuntimeState::Stopped) {
    state = State::BackendStopped;
  }
  if (state == mState && status.mStoppedReason == mStoppedReason) {
    return;
  }
  mState = state;
  mStoppedReason = status.mStoppedReason;
  evNeedsRepaintEvent.Emit();
}

PageIndex PluginTab::GetPageCount() const {
  // The page is still loaded in the back-end states; only its rendering is
  // replaced.
  if (
    mState == State::OK || mState == State::ApprovalNeeded
    || mState == State::BackendStopped) {
    return PageSourceWithDelegates::GetPageCount();
  }
  return 1;
}

task<void>
PluginTab::RenderPage(RenderContext ctx, PageID page, PixelRect rect) {
  if (mState != State::OK) {
    // The message is black, and what's behind it can be dark
    ctx.d2d()->FillRectangle(rect, mDXResources->mWhiteBrush.get());
  }
  switch (mState) {
    case State::OK:
      co_await PageSourceWithDelegates::RenderPage(ctx, page, rect);
      co_return;
    case State::Uninit:
      // Shouldn't get here :/
      mErrorRenderer->Render(ctx.d2d(), _("💩"), rect);
      co_return;
    case State::PluginNotFound:
      mErrorRenderer->Render(ctx.d2d(), _("Plugin Not Installed"), rect);
      co_return;
    case State::OpenKneeboardTooOld:
      mErrorRenderer->Render(
        ctx.d2d(), _("Plugin Requires Newer OpenKneeboard"), rect);
      co_return;
    case State::ApprovalNeeded:
      mErrorRenderer->Render(
        ctx.d2d(),
        _("Plugin needs approval: open OpenKneeboard to approve it"),
        rect);
      co_return;
    case State::BackendStopped:
      mErrorRenderer->Render(
        ctx.d2d(), std::format(_("Plugin stopped: {}"), mStoppedReason), rect);
      co_return;
  }
  std::unreachable();
}

OPENKNEEBOARD_DEFINE_SPARSE_JSON(
  PluginTab::Settings,
  mPluginTabTypeID,
  mAppSettings);

}// namespace OpenKneeboard
