// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/KneeboardText.hpp>

#include <OpenKneeboard/config.hpp>

#include <algorithm>
#include <format>

namespace OpenKneeboard {

std::string JoinNames(const std::vector<std::string>& names) {
  std::string ret;
  for (std::size_t i = 0; i < names.size(); ++i) {
    if (i > 0) {
      ret += (i + 1 == names.size()) ? _(" and ") : _(", ");
    }
    ret += names[i];
  }
  return ret;
}

std::vector<std::string> GetKneeboardNames(
  const Kneeboards& k,
  const Guids& apps,
  const Guids& available) {
  std::vector<std::string> ret;
  for (const auto& view: k.mViews.mViews) {
    const auto shown =
      ResolveKneeboardApps(GetAppList(k.mApps, view.mGuid), available);
    if (std::ranges::any_of(apps, [&](const auto& app) {
          return std::ranges::contains(shown, app);
        })) {
      ret.push_back(view.mName);
    }
  }
  return ret;
}

std::string DescribeKneeboards(
  const Kneeboards& k,
  const winrt::guid& app,
  const Guids& available) {
  const auto names = GetKneeboardNames(k, {app}, available);
  return names.empty() ? _("Not on any kneeboard")
                       : std::format(_("On {}"), JoinNames(names));
}

std::string RemoveAppText(
  const std::vector<std::string>& kneeboards,
  const bool hasOriginalFile) {
  auto ret = kneeboards.empty()
    ? std::string {_("It isn't on any kneeboard.")}
    : std::format(_("It's on {}."), JoinNames(kneeboards));
  ret +=
    _(" If you keep its settings, you can restore it later with its bookmarks "
      "and places on kneeboards.");
  if (hasOriginalFile) {
    ret += _(" The original file isn't deleted.");
  }
  return ret;
}

std::string UninstallPluginText(
  const std::vector<std::string>& apps,
  const std::vector<std::string>& kneeboards) {
  return std::format(
    _("This removes {} from this profile ({}). If you keep their settings, you "
      "can restore them with their bookmarks and places on kneeboards after "
      "installing the plugin again. Profiles with their own apps keep them, "
      "but they stop working until then. Files the plugin saved are kept "
      "either way. To update a plugin, install the new version over this one."),
    JoinNames(apps),
    kneeboards.empty() ? std::string {_("not on any kneeboard")}
                       : std::format(_("on {}"), JoinNames(kneeboards)));
}

std::string RestorePluginAppsText(
  std::string_view plugin,
  const std::vector<std::string>& apps) {
  const auto names = JoinNames(apps);
  if (apps.size() == 1) {
    return std::format(
      _("The plugin '{}' is now installed. You kept the settings of its app "
        "{}. Do you want to restore the app, with its bookmarks and places on "
        "kneeboards?"),
      plugin,
      names);
  }
  return std::format(
    _("The plugin '{}' is now installed. You kept the settings of its apps "
      "{}. Do you want to restore the apps, with their bookmarks and places on "
      "kneeboards?"),
    plugin,
    names);
}

}// namespace OpenKneeboard
