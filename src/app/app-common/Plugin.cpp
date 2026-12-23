// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/Plugin.hpp>

#include <OpenKneeboard/config.hpp>
#include <OpenKneeboard/json.hpp>

#include <shims/winrt/base.h>

#include <winrt/Windows.Security.Cryptography.Core.h>
#include <winrt/Windows.Security.Cryptography.h>
#include <winrt/Windows.Storage.Streams.h>

namespace OpenKneeboard {

std::string Plugin::GetIDHash() const noexcept {
  using namespace winrt::Windows::Security::Cryptography::Core;
  using namespace winrt::Windows::Security::Cryptography;
  const auto size = static_cast<uint32_t>(mID.size());
  winrt::Windows::Storage::Streams::Buffer buffer {size};
  buffer.Length(size);
  memcpy(buffer.data(), mID.data(), mID.size());

  const auto hashProvider =
    HashAlgorithmProvider::OpenAlgorithm(HashAlgorithmNames::Sha256());
  auto hashObj = hashProvider.CreateHash();
  hashObj.Append(buffer);
  return winrt::to_string(
    winrt::Windows::Security::Cryptography::CryptographicBuffer::
      EncodeToHexString(hashObj.GetValueAndReset()));
}

OPENKNEEBOARD_DEFINE_JSON(
  Plugin::Metadata,
  mPluginName,
  mPluginReadableVersion,
  mPluginSemanticVersion,
  mOKBMinimumVersion,
  mOKBMaximumTestedVersion,
  mAuthor,
  mWebsite)

OPENKNEEBOARD_DEFINE_SPARSE_JSON(Plugin::CustomAction, mID, mName)

NLOHMANN_JSON_SERIALIZE_ENUM(
  Plugin::TabType::Implementation,
  {{Plugin::TabType::Implementation::Invalid, "Invalid"},
   {
     Plugin::TabType::Implementation::WebBrowser,
     "WebBrowser",
   }})

OPENKNEEBOARD_DEFINE_SPARSE_JSON(
  Plugin::TabType::WebBrowserArgs,
  mURI,
  mInitialSize);

NLOHMANN_JSON_SERIALIZE_ENUM(
  Plugin::TabType::Setting::Type,
  {{Plugin::TabType::Setting::Type::Invalid, "Invalid"},
   {Plugin::TabType::Setting::Type::Text, "Text"},
   {Plugin::TabType::Setting::Type::Choice, "Choice"}})

// Never throws: a value of the wrong JSON type makes the setting `Invalid`, so
// that it can be named or dropped, instead of losing the whole plugin
static Plugin::TabType::Setting ParseSetting(const nlohmann::json& j) {
  using Setting = Plugin::TabType::Setting;
  Setting ret;
  if (!j.is_object()) {
    return ret;
  }

  bool valid = true;
  const auto read =
    [&valid](const nlohmann::json& object, const char* key, std::string& out) {
      if (!object.contains(key)) {
        return false;
      }
      const auto& value = object.at(key);
      if (value.is_string()) {
        out = value.get<std::string>();
        return true;
      }
      valid = false;
      return false;
    };

  read(j, "ID", ret.mID);
  read(j, "Name", ret.mName);
  if (j.contains("Description") && !j.at("Description").is_null()) {
    read(j, "Description", ret.mDescription);
  }
  if (!read(j, "Default", ret.mDefault)) {
    valid = false;
  }

  std::string type;
  read(j, "Type", type);
  const auto parsedType = nlohmann::json(type).get<Setting::Type>();

  if (parsedType == Setting::Type::Choice && j.contains("Choices")) {
    const auto& choices = j.at("Choices");
    valid = valid && choices.is_array();
    if (choices.is_array()) {
      for (const auto& it: choices) {
        Setting::Choice choice;
        if (!(it.is_object() && read(it, "Value", choice.mValue)
              && read(it, "Name", choice.mName))) {
          valid = false;
          continue;
        }
        ret.mChoices.push_back(std::move(choice));
      }
    }
  }

  if (valid) {
    ret.mType = parsedType;
  } else {
    // An invalid setting is written out with that as its type, so the choices
    // wouldn't be read back
    ret.mChoices.clear();
  }
  return ret;
}

static void to_json(nlohmann::json& j, const Plugin::TabType::Setting& v) {
  j = {
    {"ID", v.mID},
    {"Name", v.mName},
    {"Description", v.mDescription},
    {"Type", v.mType},
    {"Default", v.mDefault},
  };
  for (const auto& choice: v.mChoices) {
    j["Choices"].push_back({{"Value", choice.mValue}, {"Name", choice.mName}});
  }
}

template <>
void from_json_postprocess<Plugin::TabType>(
  const nlohmann::json& j,
  Plugin::TabType& v) {
  using Implementation = Plugin::TabType::Implementation;
  const auto args = j.at("ImplementationArgs");

  // Not part of the macro below: that throws on a value of the wrong type
  v.mSettings.clear();
  if (j.contains("Settings") && !j.at("Settings").is_null()) {
    const auto& settings = j.at("Settings");
    if (settings.is_array()) {
      for (const auto& it: settings) {
        v.mSettings.push_back(ParseSetting(it));
      }
    } else {
      v.mSettings.emplace_back();
    }
  }

  switch (v.mImplementation) {
    case Implementation::Invalid:
      v.mImplementationArgs = Plugin::TabType::InvalidImplementationArgs {
        .mName = j.at("Implementation"),
        .mArgs = args,
      };
      break;
    case Implementation::WebBrowser:
      v.mImplementationArgs = args.get<Plugin::TabType::WebBrowserArgs>();
      break;
  }
}

void to_json(nlohmann::json& j, const Plugin::TabType::ImplementationArgs& v) {
  if (std::holds_alternative<Plugin::TabType::EmptyArgs>(v)) {
    return;
  }

  using InvalidImplementationArgs = Plugin::TabType::InvalidImplementationArgs;
  if (std::holds_alternative<InvalidImplementationArgs>(v)) {
    j.update(std::get<InvalidImplementationArgs>(v));
    return;
  }

  using WebBrowserArgs = Plugin::TabType::WebBrowserArgs;
  if (std::holds_alternative<WebBrowserArgs>(v)) {
    to_json(j, std::get<WebBrowserArgs>(v));
    return;
  }

  OPENKNEEBOARD_BREAK;
}

template <>
void to_json_postprocess<Plugin::TabType>(
  nlohmann::json& j,
  const Plugin::TabType& v) {
  using Implementation = Plugin::TabType::Implementation;

  to_json(j["ImplementationArgs"], v.mImplementationArgs);
  for (const auto& setting: v.mSettings) {
    nlohmann::json it;
    to_json(it, setting);
    j["Settings"].push_back(std::move(it));
  }

  using InvalidImplementationArgs = Plugin::TabType::InvalidImplementationArgs;
  if (
    v.mImplementation == Implementation::Invalid
    && std::holds_alternative<InvalidImplementationArgs>(
      v.mImplementationArgs)) {
    const auto& args =
      std::get<InvalidImplementationArgs>(v.mImplementationArgs);
    j["Implementation"] = args.mName;
  }
}

OPENKNEEBOARD_DEFINE_SPARSE_JSON(
  Plugin::TabType,
  mID,
  mName,
  mGlyph,
  mCategoryID,
  mCustomActions,
  mImplementation)

OPENKNEEBOARD_DEFINE_SPARSE_JSON(Plugin::Component, mPath)
OPENKNEEBOARD_DEFINE_SPARSE_JSON(Plugin::Permissions::NetHttp, mHosts)
// The sparse writer emits `null` for an engaged-but-default `NetHttp` (empty
// hosts), which reloads as "not granted". Always write the object.
template <>
void to_json_postprocess<Plugin::Permissions>(
  nlohmann::json& j,
  const Plugin::Permissions& v) {
  if (v.mNetHttp) {
    j["NetHttp"] = {{"Hosts", v.mNetHttp->mHosts}};
  }
}

OPENKNEEBOARD_DEFINE_SPARSE_JSON(
  Plugin::Permissions,
  mUITab,
  mStoragePluginDir,
  mNetHttp,
  mSimDcsRead)

OPENKNEEBOARD_DEFINE_SPARSE_JSON(
  Plugin,
  mID,
  mMetadata,
  mTabTypes,
  mComponent,
  mPermissions)

nlohmann::json ToHostPermissionsJSON(const Plugin::Permissions& p) {
  nlohmann::json ret {
    {"UITab", p.mUITab},
    {"StoragePluginDir", p.mStoragePluginDir},
    {"SimDcsRead", p.mSimDcsRead},
  };
  if (p.mNetHttp) {
    ret["NetHttp"] = {{"Hosts", p.mNetHttp->mHosts}};
  }
  return ret;
}

}// namespace OpenKneeboard
