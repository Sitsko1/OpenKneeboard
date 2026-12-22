// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include <OpenKneeboard/ChromiumPageSource.hpp>
#include <OpenKneeboard/FilePageSource.hpp>
#include <OpenKneeboard/ImageFilePageSource.hpp>
#include <OpenKneeboard/PDFFilePageSource.hpp>
#include <OpenKneeboard/PlainTextFilePageSource.hpp>
#include <OpenKneeboard/SingleFileTab.hpp>

#include <OpenKneeboard/scope_exit.hpp>

#include <shims/nlohmann/json.hpp>

namespace OpenKneeboard {

SingleFileTab::SingleFileTab(
  const audited_ptr<DXResources>& dxr,
  KneeboardState* kbs,
  const winrt::guid& persistentID,
  std::string_view title)
  : TabBase(persistentID, title),
    PageSourceWithDelegates(dxr, kbs),
    mDXR(dxr),
    mKneeboard(kbs) {}

task<std::shared_ptr<SingleFileTab>> SingleFileTab::Create(
  const audited_ptr<DXResources>& dxr,
  KneeboardState* kbs,
  const std::filesystem::path& path) {
  return Create(
    dxr, kbs, winrt::guid {}, to_utf8(path.stem()), path, std::nullopt);
}

task<std::shared_ptr<SingleFileTab>> SingleFileTab::Create(
  const audited_ptr<DXResources>& dxr,
  KneeboardState* kbs,
  const winrt::guid& persistentID,
  std::string_view title,
  const nlohmann::json& settings) {
  return Create(
    dxr,
    kbs,
    persistentID,
    title,
    settings.at("Path").get<std::filesystem::path>(),
    LoadTextSize(settings));
}

task<std::shared_ptr<SingleFileTab>> SingleFileTab::Create(
  const audited_ptr<DXResources>& dxr,
  KneeboardState* kbs,
  const winrt::guid& persistentID,
  std::string_view title,
  const std::filesystem::path& path,
  const std::optional<float> textSize) {
  std::shared_ptr<SingleFileTab> ret {
    new SingleFileTab(dxr, kbs, persistentID, title)};
  ret->mTextSize = textSize;
  co_await ret->SetPath(path);
  co_return ret;
}

SingleFileTab::~SingleFileTab() {}

nlohmann::json SingleFileTab::GetSettings() const {
  nlohmann::json ret {{"Path", GetPath()}};
  SaveTextSize(ret, mTextSize);
  return ret;
}

std::optional<float> SingleFileTab::GetTextSize() const { return mTextSize; }

void SingleFileTab::SetTextSize(const std::optional<float> size) {
  if (size == mTextSize) {
    return;
  }
  mTextSize = size;
  if (mText) {
    mText->SetTextSize(size);
  }
  this->evSettingsChangedEvent.Emit();
}

bool SingleFileTab::HasPlainText() const { return static_cast<bool>(mText); }

std::string SingleFileTab::GetGlyph() const {
  switch (mKind) {
    case Kind::PDFFile:
      return "\uEA90";
    case Kind::ImageFile:
      return "\uE91B";
    case Kind::PlainTextFile:
      return "\uE8A5";
    case Kind::HTMLFile:
      return "\ueb41";
    default:
      return "";
  }
}

std::string SingleFileTab::GetStaticGlyph() { return "\ue8e5"; }

std::filesystem::path SingleFileTab::GetPath() const { return mPath; }

task<void> SingleFileTab::Reload() {
  mKind = Kind::Unknown;
  auto path = std::exchange(mPath, {});
  co_await this->SetPath(path);
}

OpenKneeboard::fire_and_forget SingleFileTab::OnMissingFileChanged(
  std::filesystem::path) {
  // Loading suspends, and the app can be removed meanwhile
  const auto keepAlive = shared_from_this();
  co_await mUIThread;
  // Anything in the folder wakes the watcher
  std::error_code ec;
  if (
    mDisposal.HasStarted()
    || !(mWatcher && std::filesystem::is_regular_file(mPath, ec))) {
    co_return;
  }
  mWatcher = {};
  co_await this->Reload();
}

task<void> SingleFileTab::SetPath(std::filesystem::path rawPath) {
  auto path = rawPath;
  if (std::filesystem::exists(path)) {
    path = std::filesystem::canonical(path);
  }
  if (path == mPath) {
    co_return;
  }
  mPath = path;
  mWatcher = {};

  auto delegate = co_await FilePageSource::Create(mDXR, mKneeboard, mPath);
  if (mDisposal.HasStarted()) {
    co_return;
  }
  if (!delegate) {
    std::error_code ec;
    if (!std::filesystem::exists(mPath, ec)) {
      mWatcher = FilesystemWatcher::Create(mPath);
      AddEventListener(
        mWatcher->evFilesystemModifiedEvent,
        &SingleFileTab::OnMissingFileChanged | bind_refs_front(this));
    }
    co_return;
  }

  if (std::dynamic_pointer_cast<PDFFilePageSource>(delegate)) {
    mKind = Kind::PDFFile;
  } else if (std::dynamic_pointer_cast<PlainTextFilePageSource>(delegate)) {
    mKind = Kind::PlainTextFile;
  } else if (std::dynamic_pointer_cast<ImageFilePageSource>(delegate)) {
    mKind = Kind::ImageFile;
  } else if (std::dynamic_pointer_cast<ChromiumPageSource>(delegate)) {
    mKind = Kind::HTMLFile;
  }

  mText = std::dynamic_pointer_cast<IHasTextSize>(delegate);
  if (mText) {
    mText->SetTextSize(mTextSize);
  }

  co_await this->SetDelegates({delegate});
  if (mDisposal.HasStarted()) {
    co_await this->SetDelegates({});
  }
}

}// namespace OpenKneeboard
