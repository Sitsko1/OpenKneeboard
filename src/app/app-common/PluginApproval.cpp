// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/PluginApproval.hpp>

#include <algorithm>

namespace OpenKneeboard {

namespace {
bool HasHost(const Plugin::Permissions::NetHttp& n, const std::string& host) {
  return std::ranges::find(n.mHosts, host) != n.mHosts.end();
}
}// namespace

bool IsCoveredBy(
  const Plugin::Permissions& declared,
  const Plugin::Permissions& approved) noexcept {
  if (
    (declared.mUITab && !approved.mUITab)
    || (declared.mStoragePluginDir && !approved.mStoragePluginDir)
    || (declared.mSimDcsRead && !approved.mSimDcsRead)) {
    return false;
  }
  if (!declared.mNetHttp) {
    return true;
  }
  if (!approved.mNetHttp) {
    return false;
  }
  return std::ranges::all_of(declared.mNetHttp->mHosts, [&](const auto& h) {
    return HasHost(*approved.mNetHttp, h);
  });
}

Plugin::Permissions NewPermissions(
  const Plugin::Permissions& declared,
  const Plugin::Permissions& approved) {
  Plugin::Permissions ret {
    .mUITab = declared.mUITab && !approved.mUITab,
    .mStoragePluginDir = declared.mStoragePluginDir && !approved.mStoragePluginDir,
    .mSimDcsRead = declared.mSimDcsRead && !approved.mSimDcsRead,
  };
  if (!declared.mNetHttp) {
    return ret;
  }
  if (!approved.mNetHttp) {
    ret.mNetHttp = *declared.mNetHttp;
    return ret;
  }
  Plugin::Permissions::NetHttp added;
  for (const auto& h : declared.mNetHttp->mHosts) {
    if (!HasHost(*approved.mNetHttp, h)) {
      added.mHosts.push_back(h);
    }
  }
  if (!added.mHosts.empty()) {
    ret.mNetHttp = std::move(added);
  }
  return ret;
}

}// namespace OpenKneeboard
