// OpenKneeboard
//
// Copyright (c) 2026 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/KneeboardText.hpp>

#include <OpenKneeboard/config.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <numbers>

namespace OpenKneeboard {

namespace {
std::string_view Trim(std::string_view text) {
  constexpr std::string_view spaces {" \t"};
  const auto begin = text.find_first_not_of(spaces);
  if (begin == text.npos) {
    return {};
  }
  return text.substr(begin, text.find_last_not_of(spaces) - begin + 1);
}

struct NumberAndRest {
  float mNumber {};
  /// In lower case, without spaces around it
  std::string mRest;
};
std::optional<NumberAndRest> ReadNumber(std::string_view text) {
  std::string lower {Trim(text)};
  std::ranges::transform(lower, lower.begin(), [](const char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
  });
  if (constexpr std::string_view minus {"\u2212"}; lower.starts_with(minus)) {
    lower.replace(0, minus.size(), "-");
  }
  NumberAndRest ret;
  const auto end = lower.data() + lower.size();
  const auto [rest, error] = std::from_chars(lower.data(), end, ret.mNumber);
  if (error != std::errc {} || !std::isfinite(ret.mNumber)) {
    return std::nullopt;
  }
  ret.mRest = Trim({rest, end});
  return ret;
}

double Round(const double value, const int decimals) {
  const auto scale = std::pow(10.0, decimals);
  // Not -0
  return (std::round(value * scale) / scale) + 0.0;
}
}// namespace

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

std::string CountApps(const std::size_t count) {
  return count == 0 ? _("No apps")
    : count == 1    ? _("1 app")
                    : std::format(_("{} apps"), count);
}

std::string DescribeApps(
  const std::size_t count,
  const std::vector<std::string>& notOnKneeboard,
  const bool isAnyKneeboard) {
  if (count == 0) {
    return _("No apps yet.");
  }
  if (!isAnyKneeboard) {
    return std::format(_("{} ready to use."), CountApps(count));
  }
  auto ret = std::format("{}.", CountApps(count));
  const auto missing = notOnKneeboard.size();
  if (missing == 1) {
    ret +=
      std::format(_(" {} isn't on any kneeboard."), notOnKneeboard.front());
  } else if (missing == 2) {
    ret +=
      std::format(_(" {} aren't on any kneeboard."), JoinNames(notOnKneeboard));
  } else if (missing > 2 && missing == count) {
    ret += _(" None of them is on a kneeboard.");
  } else if (missing > 2) {
    ret += std::format(_(" {} of them aren't on any kneeboard."), missing);
  }
  return ret;
}

std::string CountMore(const std::size_t count, const std::size_t max) {
  return count > max ? std::format(_("and {} more"), count - max)
                     : std::string {};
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

std::string PartlyRestoredText(
  const std::vector<std::string>& restored,
  const std::vector<std::string>& notRestored) {
  return std::format(
    _("Restored: {}. Not restored: {}, because the profile changed. What "
      "wasn't restored is still in Removed apps, in the profile you started "
      "from."),
    JoinNames(restored),
    JoinNames(notRestored));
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

std::string FormatOffset(
  const float meters,
  const std::string_view negative,
  const std::string_view positive) {
  const auto cm = Round(meters * 100.0, 1);
  const auto word = cm < 0 ? negative : positive;
  if (cm == 0 || word.empty()) {
    return std::format(_("{} cm"), cm);
  }
  return std::format(_("{} cm {}"), std::abs(cm), word);
}

std::optional<float> ParseOffset(
  const std::string_view text,
  const std::string_view negative,
  const std::string_view positive) {
  const auto number = ReadNumber(text);
  if (!number) {
    return std::nullopt;
  }
  const auto meters = number->mNumber / 100;
  std::string_view word {number->mRest};
  if (word.starts_with("cm")) {
    word = Trim(word.substr(2));
  }
  if (word.empty()) {
    return meters;
  }
  // "-17 cm right" could mean either side
  if (std::signbit(meters)) {
    return std::nullopt;
  }
  if (word == negative) {
    return -meters;
  }
  if (word == positive) {
    return meters;
  }
  return std::nullopt;
}

std::string FormatNumber(
  const float value,
  const std::string_view unit,
  const int decimals) {
  return std::format("{}{}", Round(value, decimals), unit);
}

std::optional<float> ParseNumber(
  const std::string_view text,
  const std::string_view unit) {
  const auto number = ReadNumber(text);
  if (!(number && (number->mRest.empty() || number->mRest == unit))) {
    return std::nullopt;
  }
  return number->mNumber;
}

std::string DescribePosition(const VRPose& pose) {
  const auto isZero = [](const float meters) {
    return Round(meters * 100.0, 1) == 0;
  };
  const auto side = isZero(pose.mX)
    ? std::string {_("Centered")}
    : FormatOffset(pose.mX, _("left"), _("right"));
  return isZero(pose.mEyeY)
    ? std::format(_("{}, at eye level"), side)
    : std::format(
        _("{}, {} eye level"),
        side,
        FormatOffset(pose.mEyeY, _("below"), _("above")));
}

std::string DescribeFullPosition(const VRPose& pose) {
  // Forward is -Z in 3D
  const auto ahead = 0 - pose.mZ;
  return std::format(
    "{}, {}{}",
    DescribePosition(pose),
    FormatOffset(ahead, _("behind you"), _("forward")),
    Round(ahead * 100.0, 1) == 0 ? _(" forward") : "");
}

float RotationToDegrees(const float radians) {
  constexpr auto pi = std::numbers::pi_v<float>;
  // Not negated: that gives -0
  return 0 - (std::remainder(radians, 2 * pi) * 180 / pi);
}

float DegreesToRotation(const float degrees) {
  return 0
    - (std::remainder(degrees, 360.0f) * std::numbers::pi_v<float> / 180);
}

}// namespace OpenKneeboard
