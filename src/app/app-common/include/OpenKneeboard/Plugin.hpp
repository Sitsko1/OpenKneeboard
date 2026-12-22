// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include <OpenKneeboard/Pixels.hpp>

#include <OpenKneeboard/json/Geometry2D.hpp>

#include <OpenKneeboard/json.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace OpenKneeboard {

struct Plugin {
  struct Metadata {
    std::string mPluginName;
    std::string mPluginReadableVersion;
    std::string mPluginSemanticVersion;
    std::string mOKBMinimumVersion {"1.9"};
    std::string mOKBMaximumTestedVersion;

    std::string mAuthor;
    std::string mWebsite;

    bool operator==(const Metadata&) const noexcept = default;
  };

  struct CustomAction {
    std::string mID;
    std::string mName;

    bool operator==(const CustomAction&) const noexcept = default;
  };

  struct TabType {
    enum class Implementation {
      Invalid,
      WebBrowser,
    };

    struct Setting {
      enum class Type { Invalid, Text, Choice };
      struct Choice {
        std::string mValue;
        std::string mName;

        bool operator==(const Choice&) const noexcept = default;
      };

      std::string mID;
      std::string mName;
      std::string mDescription;
      Type mType {Type::Invalid};
      std::string mDefault;
      std::vector<Choice> mChoices;

      bool operator==(const Setting&) const noexcept = default;
    };

    using EmptyArgs = std::monostate;
    struct InvalidImplementationArgs {
      std::string mName;
      nlohmann::json mArgs;

      bool operator==(const InvalidImplementationArgs&) const noexcept =
        default;
    };
    struct WebBrowserArgs {
      std::string mURI;
      PixelSize mInitialSize {1024, 768};

      bool operator==(const WebBrowserArgs&) const noexcept = default;
    };
    using ImplementationArgs =
      std::variant<EmptyArgs, InvalidImplementationArgs, WebBrowserArgs>;

    std::string mID;
    std::string mName;
    std::string mGlyph;
    std::string mCategoryID;

    std::vector<CustomAction> mCustomActions;
    /// v2.json only
    std::vector<Setting> mSettings;

    Implementation mImplementation {Implementation::Invalid};
    ImplementationArgs mImplementationArgs {};

    bool operator==(const TabType&) const noexcept = default;
  };

  // v2.json only: a WebAssembly component. `mPath` is stored as given
  // (relative to the plugin directory).
  struct Component {
    std::string mPath;

    bool operator==(const Component&) const noexcept = default;
  };

  struct Permissions {
    struct NetHttp {
      std::vector<std::string> mHosts;

      bool operator==(const NetHttp&) const noexcept = default;
    };

    bool mUITab {false};
    bool mStoragePluginDir {false};
    std::optional<NetHttp> mNetHttp;
    bool mSimDcsRead {false};

    bool operator==(const Permissions&) const noexcept = default;
  };

  std::string mID;
  Metadata mMetadata;
  std::vector<TabType> mTabTypes;
  std::optional<Component> mComponent;
  Permissions mPermissions;

  bool HasComponent() const noexcept { return mComponent.has_value(); }

  std::string GetIDHash() const noexcept;
  std::filesystem::path mJSONPath;

  bool operator==(const Plugin&) const noexcept = default;
};

OPENKNEEBOARD_DECLARE_SPARSE_JSON(Plugin);
OPENKNEEBOARD_DECLARE_SPARSE_JSON(Plugin::Permissions::NetHttp);
OPENKNEEBOARD_DECLARE_SPARSE_JSON(Plugin::Permissions);

/// The object `okb_plugin_start`/`okb_plugin_validate` expect as
/// `permissions_json`: `UITab`, `StoragePluginDir`, `SimDcsRead` always
/// present; `NetHttp: { Hosts }` present only when granted.
nlohmann::json ToHostPermissionsJSON(const Plugin::Permissions&);

}// namespace OpenKneeboard
