// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <OpenKneeboard/ITabWithSettings.hpp>
#include <OpenKneeboard/KneeboardViewID.hpp>
#include <OpenKneeboard/PageSourceWithDelegates.hpp>
#include <OpenKneeboard/Plugin.hpp>
#include <OpenKneeboard/TabBase.hpp>

#include <OpenKneeboard/json.hpp>

#include <optional>
#include <vector>

namespace OpenKneeboard {
class D2DErrorRenderer;

class PluginTab final : public TabBase,
                        public ITabWithSettings,
                        public PageSourceWithDelegates {
 public:
  struct Settings {
    std::string mPluginTabTypeID;
    /// What differs from the manifest's defaults. Kept as it is, also without
    /// the plugin; see `SetPluginSetting()`.
    nlohmann::json mAppSettings;

    bool operator==(const Settings&) const noexcept = default;
  };

  PluginTab() = delete;
  static task<std::shared_ptr<PluginTab>> Create(
    const audited_ptr<DXResources>&,
    KneeboardState*,
    const winrt::guid& persistentID,
    std::string_view title,
    const Settings&);

  ~PluginTab();

  std::string GetGlyph() const override;
  task<void> Reload() final override;
  nlohmann::json GetSettings() const override;
  PageIndex GetPageCount() const override;
  task<void> RenderPage(RenderContext, PageID, PixelRect rect) override;

  std::string GetPluginTabTypeID() const noexcept;
  /// In the order of the manifest; empty without the plugin.
  std::vector<Plugin::TabType::Setting> GetDeclaredAppSettings() const;
  /// Every setting the plugin declares for this app; empty without the plugin.
  nlohmann::json GetAppSettings() const;
  /// Ignores invalid values.
  void SetAppSetting(std::string_view id, nlohmann::json value);
  bool IsPluginMissing() const noexcept {
    return mState == State::PluginNotFound;
  }

  void PostCustomAction(
    KneeboardViewID,
    std::string_view id,
    const nlohmann::json& arg);

 private:
  enum class State {
    OK,
    Uninit,
    PluginNotFound,
    OpenKneeboardTooOld,
    // Loaded, but the plugin's back end needs approval or stopped on a fault.
    ApprovalNeeded,
    BackendStopped,
  };

  PluginTab(
    const audited_ptr<DXResources>&,
    KneeboardState*,
    const winrt::guid& persistentID,
    std::string_view title,
    const Settings&);
  audited_ptr<DXResources> mDXResources;
  KneeboardState* mKneeboard {nullptr};
  Settings mSettings;

  State mState {State::Uninit};
  std::unique_ptr<D2DErrorRenderer> mErrorRenderer;

  std::shared_ptr<IPageSource> mDelegate;

  std::optional<Plugin::TabType> mTabType;
  uint64_t mLoadCount {};

  // Set only for a loaded plugin with a component (not `v1.json`).
  std::string mPluginID;
  std::string mStoppedReason;
  EventHandlerToken mStatusToken;

  // `Reload()` without telling the runtime; used on creation.
  task<void> Load();
  void OnPluginStatusChanged();
};

OPENKNEEBOARD_DECLARE_SPARSE_JSON(PluginTab::Settings);

}// namespace OpenKneeboard
