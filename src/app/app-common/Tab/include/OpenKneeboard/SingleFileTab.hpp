// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#pragma once

#include "ITab.hpp"
#include "ITabWithSettings.hpp"
#include "TabBase.hpp"

#include <OpenKneeboard/DXResources.hpp>
#include <OpenKneeboard/FilesystemWatcher.hpp>
#include <OpenKneeboard/IHasTextSize.hpp>
#include <OpenKneeboard/PageSourceWithDelegates.hpp>

#include <OpenKneeboard/audited_ptr.hpp>

#include <filesystem>

namespace OpenKneeboard {

class PlainTextFilePageSource;

class SingleFileTab final : public TabBase,
                            public ITabWithSettings,
                            public IHasTextSize,
                            public PageSourceWithDelegates {
 public:
  enum class Kind {
    Unknown,
    PDFFile,
    PlainTextFile,
    ImageFile,
    HTMLFile,
  };
  static task<std::shared_ptr<SingleFileTab>> Create(
    const audited_ptr<DXResources>&,
    KneeboardState*,
    const std::filesystem::path& path);
  static task<std::shared_ptr<SingleFileTab>> Create(
    const audited_ptr<DXResources>&,
    KneeboardState*,
    const winrt::guid& persistentID,
    std::string_view title,
    const nlohmann::json&);
  virtual ~SingleFileTab();

  virtual std::string GetGlyph() const override;
  static std::string GetStaticGlyph();
  [[nodiscard]]
  virtual task<void> Reload() override;

  virtual nlohmann::json GetSettings() const override;

  std::optional<float> GetTextSize() const override;
  void SetTextSize(std::optional<float>) override;
  bool HasPlainText() const override;

  std::filesystem::path GetPath() const;
  [[nodiscard]]
  virtual task<void> SetPath(std::filesystem::path);

 private:
  static task<std::shared_ptr<SingleFileTab>> Create(
    const audited_ptr<DXResources>&,
    KneeboardState*,
    const winrt::guid& persistentID,
    std::string_view title,
    const std::filesystem::path& path,
    std::optional<float> textSize);
  SingleFileTab(
    const audited_ptr<DXResources>&,
    KneeboardState*,
    const winrt::guid& persistentID,
    std::string_view title);
  OpenKneeboard::fire_and_forget OnUnloadedFileChanged(std::filesystem::path);

  winrt::apartment_context mUIThread;
  /// Only while the file can't be loaded; otherwise its page source watches it
  std::shared_ptr<FilesystemWatcher> mWatcher;

  audited_ptr<DXResources> mDXR;
  KneeboardState* mKneeboard;

  std::optional<float> mTextSize;
  /// Only while showing a plain text file
  std::shared_ptr<IHasTextSize> mText;
  Kind mKind = Kind::Unknown;
  std::filesystem::path mPath;
};

}// namespace OpenKneeboard
