// OpenKneeboard
//
// Copyright (c) 2025 Fred Emmott <fred@fredemmott.com>
//
// This program is open source; see the LICENSE file in the root of the
// OpenKneeboard repository.
#include "ChromiumPageSource_Client.hpp"

#include "ChromiumPageSource_RenderHandler.hpp"

#include <OpenKneeboard/KneeboardState.hpp>
#include <OpenKneeboard/PluginRuntime.hpp>
#include <OpenKneeboard/TabletInfo.hpp>
#include <OpenKneeboard/TabletInputAdapter.hpp>

#include <OpenKneeboard/json/Geometry2D.hpp>

#include <OpenKneeboard/json.hpp>

#include <FredEmmott/magic_json_serialize_enum.hpp>
#include <include/cef_parser.h>
#include <include/wrapper/cef_stream_resource_handler.h>

using felly::numeric_cast;

namespace OpenKneeboard {
namespace {
struct ExperimentalFeatureView {
  std::string_view mName;
  uint64_t mVersion {};

  ExperimentalFeatureView() = delete;
  template <std::size_t N>
  constexpr ExperimentalFeatureView(const char (&name)[N], uint64_t version)
    : mName(name),
      mVersion(version) {}

  ExperimentalFeatureView(const ExperimentalFeature& f)
    : mName(f.mName),
      mVersion(f.mVersion) {}

  constexpr bool operator==(const ExperimentalFeatureView&) const noexcept =
    default;
};
void to_json(nlohmann::json& j, const ExperimentalFeatureView& v) {
  j = nlohmann::json::object({
    {"name", v.mName},
    {"version", v.mVersion},
  });
}
}// namespace
constexpr bool operator==(
  const ExperimentalFeatureView& a,
  const ExperimentalFeature& b) {
  return a.mVersion == b.mVersion && a.mName == b.mName;
}
}// namespace OpenKneeboard

template <std::convertible_to<OpenKneeboard::ExperimentalFeatureView> T>
struct std::formatter<T, char> : std::formatter<std::string, char> {
  auto format(const T& feature, auto& formatContext) const {
    return std::formatter<std::string, char>::format(
      std::format("`{}` version `{}`", feature.mName, feature.mVersion),
      formatContext);
  }
};

namespace OpenKneeboard {

OPENKNEEBOARD_DEFINE_JSON(ExperimentalFeature, mName, mVersion);

void to_json(nlohmann::json& j, const ChromiumPageSource::APIPage& v) {
  j.update({
    {"guid", std::format("{:nobraces}", v.mGuid)},
    {"pixelSize",
     {
       {"width", v.mPixelSize.mWidth},
       {"height", v.mPixelSize.mHeight},
     }},
    {"extraData", v.mExtraData},
  });
}

void from_json(const nlohmann::json& j, ChromiumPageSource::APIPage& v) {
  v.mGuid = j.at("guid");
  if (j.contains("extraData")) {
    v.mExtraData = j.at("extraData");
  }
  if (j.contains("pixelSize")) {
    const auto ps = j.at("pixelSize");
    v.mPixelSize = PixelSize {
      ps.at("width"),
      ps.at("height"),
    };
  }
}

namespace {
using JSAPIResult = std::expected<nlohmann::json, std::string>;

template <class... Args>
auto jsapi_error(std::format_string<Args...> fmt, Args&&... args) {
  return std::unexpected {std::format(fmt, std::forward<Args>(args)...)};
}

auto jsapi_missing_feature_error(const ExperimentalFeatureView& feature) {
  return jsapi_error("Missing required experimental feature:{}", feature);
}

void SendAPIEvent(
  const CefRefPtr<CefBrowser>& browser,
  std::string_view name,
  const nlohmann::json& detail) {
  const auto frame = browser->GetMainFrame();
  if (!frame) {
    return;
  }
  // The page can have gone to another site, which mustn't get the plugin's
  // data. Only the renderer knows which document gets the message, so it checks
  // that.
  const auto isForPlugin =
    name == "appSettingsChanged" || name.starts_with("pluginBackend");
  auto message = CefProcessMessage::Create(
    isForPlugin ? "okbPluginEvent/apiEvent" : "okbEvent/apiEvent");
  auto args = message->GetArgumentList();
  args->SetString(0, CefString(name.data(), name.size()));
  args->SetString(
    1, detail.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
  frame->SendProcessMessage(PID_RENDERER, message);
}

template <class T>
struct method_reflection;

template <class R, class O, class... Args>
struct method_reflection<R (O::*)(Args...)> {
  using args_tuple = std::tuple<Args...>;
  static constexpr std::size_t args_count = sizeof...(Args);
};

template <auto TMethod>
task<JSAPIResult> JSInvoke(auto self, nlohmann::json args) {
  using Reflection = method_reflection<decltype(TMethod)>;
  using ArgsTuple = Reflection::args_tuple;
  constexpr auto ArgCount = Reflection::args_count;

  if (!args.is_array()) {
    co_return jsapi_error("Native API call arguments must be an array");
  }
  if (args.size() != ArgCount) {
    co_return jsapi_error(
      "Native API call required {} arguments, {} provided",
      ArgCount,
      args.size());
  }

  const auto argsTuple = [&]<std::size_t... I>(std::index_sequence<I...>)
    -> std::expected<ArgsTuple, nlohmann::json::exception> {
    try {
      return ArgsTuple {
        args.at(I).get<std::tuple_element_t<I, ArgsTuple>>()...};
    } catch (const nlohmann::json::exception& e) {
      return std::unexpected(e);
    }
  }(std::make_index_sequence<ArgCount> {});
  if (!argsTuple.has_value()) {
    co_return jsapi_error(
      "Error decoding native API arguments: {}", argsTuple.error().what());
  }

  co_return co_await std::apply(std::bind_front(TMethod, self), *argsTuple);
}

constexpr ExperimentalFeatureView DoodlesOnlyFeature {
  "DoodlesOnly",
  2024071802,
};

constexpr ExperimentalFeatureView SetCursorEventsModeFeature {
  "SetCursorEventsMode",
  2024071801};

constexpr ExperimentalFeatureView PageBasedContentFeature {
  "PageBasedContent",
  2024072001};
constexpr ExperimentalFeatureView PageBasedContentWithRequestPageChangeFeature {
  "PageBasedContent",
  2024073001};

constexpr ExperimentalFeatureView GraphicsTabletInfoFeature {
  "GraphicsTabletInfo",
  2025012901};

constexpr std::array SupportedExperimentalFeatures {
  DoodlesOnlyFeature,
  SetCursorEventsModeFeature,
  PageBasedContentFeature,
  PageBasedContentWithRequestPageChangeFeature,
  GraphicsTabletInfoFeature,
};

}// namespace

ChromiumPageSource::Client::Client(
  std::shared_ptr<ChromiumPageSource> pageSource,
  std::optional<KneeboardViewID> viewID)
  : mPageSource(pageSource),
    mViewID(viewID) {
  mRenderHandler = new RenderHandler(pageSource);
  mShutdownEvent.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  if (!pageSource->mSettings.mPluginID.empty()) {
    mPluginID = pageSource->mSettings.mPluginID;
    mPluginRuntime = pageSource->mKneeboard->GetPluginRuntime();
  }
}

ChromiumPageSource::Client::~Client() {
  if (mBrowser) {
    mBrowser->GetHost()->CloseBrowser(/* force = */ true);
  }
  WaitForSingleObject(mShutdownEvent.get(), INFINITE);
}

void ChromiumPageSource::Client::OnBeforeClose(CefRefPtr<CefBrowser> browser) {
  OPENKNEEBOARD_TraceLoggingScope(
    "ChromiumPageSource::Client::OnBeforeClose()");
  const FatalOnUncaughtExceptions exceptionBoundary;
  auto host = browser->GetHost();
  host->CloseDevTools();
  if (!mPluginID.empty()) {
    // The runtime is UI-thread only.
    [](
      winrt::apartment_context ui,
      std::weak_ptr<PluginRuntime> weak,
      int browserID) -> fire_and_forget {
      co_await ui;
      if (const auto runtime = weak.lock()) {
        runtime->UnregisterPage(browserID);
      }
    }(mUIThread, mPluginRuntime, browser->GetIdentifier());
  }
  mBrowser = nullptr;
  mRenderHandler = nullptr;
  SetEvent(mShutdownEvent.get());
}

void ChromiumPageSource::Client::OnDevToolsAgentDetached(
  CefRefPtr<CefBrowser>) {}

CefRefPtr<CefContextMenuHandler>
ChromiumPageSource::Client::GetContextMenuHandler() {
  return this;
}

void ChromiumPageSource::Client::OnBeforeContextMenu(
  CefRefPtr<CefBrowser> browser,
  CefRefPtr<CefFrame>,
  CefRefPtr<CefContextMenuParams>,
  CefRefPtr<CefMenuModel> model) {
  // It would open as a window on the desktop, not on the kneeboard. The
  // developer tools are a window on the desktop.
  if (browser->GetHost()->IsWindowRenderingDisabled()) {
    model->Clear();
  }
}

CefRefPtr<CefLifeSpanHandler> ChromiumPageSource::Client::GetLifeSpanHandler() {
  return this;
}

CefRefPtr<CefRenderHandler> ChromiumPageSource::Client::GetRenderHandler() {
  return mRenderHandler;
}

CefRefPtr<ChromiumPageSource::RenderHandler>
ChromiumPageSource::Client::GetRenderHandlerSubclass() {
  return mRenderHandler;
}
void ChromiumPageSource::Client::OnRenderProcessTerminated(
  CefRefPtr<CefBrowser> browser,
  TerminationStatus status,
  int error_code,
  const CefString& error_string) {
  const auto err = error_string.c_str();
  dprint.Warning(
    L"Status: {}; ec: {}; CEF renderer error: {}",
    std::to_underlying(status),
    error_code,
    reinterpret_cast<const wchar_t*>(err));
  std::ignore = std::tuple {browser, status, error_code, err};
  __debugbreak();
  CefRequestHandler::OnRenderProcessTerminated(
    browser, status, error_code, error_string);
}

CefRefPtr<CefDisplayHandler> ChromiumPageSource::Client::GetDisplayHandler() {
  return this;
}

CefRefPtr<CefRequestHandler> ChromiumPageSource::Client::GetRequestHandler() {
  return this;
}

CefRefPtr<CefResourceRequestHandler>
ChromiumPageSource::Client::GetResourceRequestHandler(
  CefRefPtr<CefBrowser>,
  CefRefPtr<CefFrame>,
  CefRefPtr<CefRequest>,
  bool /* is_navigation */,
  bool /* is_download */,
  const CefString& /*request_initiator*/,
  bool& /*disable_default_handling*/) {
  return this;
}

CefRefPtr<CefResourceHandler> ChromiumPageSource::Client::GetResourceHandler(
  CefRefPtr<CefBrowser>,
  CefRefPtr<CefFrame>,
  CefRefPtr<CefRequest> request) {
  const FatalOnUncaughtExceptions exceptionBoundary;
  auto make404 = []() {
    constexpr std::string_view content {"404 Not Found"};
    return new CefStreamResourceHandler(
      404,
      "Not found",
      "text/plain",
      {},
      CefStreamReader::CreateForData(
        const_cast<char*>(content.data()), content.size()));
  };
  const auto url = request->GetURL();
  CefURLParts parts {};
  CefParseURL(url, parts);
  const auto scheme = CefString(&parts.scheme).ToString();
  if (scheme != "https" && scheme != "http") {
    return nullptr;
  }
  const auto host = CefString(&parts.host).ToString();

  const auto pageSource = mPageSource.lock();
  if (!pageSource) {
    return nullptr;
  }

  const auto& vhosts = pageSource->mSettings.mVirtualHosts;
  auto it = std::ranges::find(
    vhosts, host, [](const auto& pair) { return pair.first; });
  if (it == vhosts.end()) {
    return nullptr;
  }
  auto relativePath = CefString(&parts.path).ToString();
  if (relativePath.starts_with('/')) {
    relativePath = relativePath.substr(1);
  }
  const auto path = it->second / relativePath;

  const auto ext = path.extension().wstring();
  if (!ext.starts_with(L'.')) {
    return make404();
  }
  const auto mime = CefGetMimeType(ext.substr(1));

  if (!std::filesystem::exists(path)) {
    return make404();
  }

  auto reader = CefStreamReader::CreateForFile(path.wstring());
  return new CefStreamResourceHandler(mime, reader);
}

bool ChromiumPageSource::Client::OnProcessMessageReceived(
  CefRefPtr<CefBrowser> browser,
  CefRefPtr<CefFrame> frame,
  CefProcessId process,
  CefRefPtr<CefProcessMessage> message) {
  const FatalOnUncaughtExceptions exceptionBoundary;
  const auto name = message->GetName().ToString();
  OPENKNEEBOARD_TraceLoggingScope(
    "ChromiumPageSource::Client::OnProcessMessageReceived()",
    TraceLoggingValue(name.c_str(), "MessageName"));
  if (name == "okb/onContextCreated") {
    if (!mPluginID.empty()) {
      // A new document missed any earlier `pluginBackendStarted`.
      [](
        winrt::apartment_context ui,
        std::weak_ptr<PluginRuntime> weak,
        std::string pluginID,
        CefRefPtr<CefBrowser> browser) -> fire_and_forget {
        co_await ui;// The runtime is UI-thread only.
        if (
          const auto runtime = weak.lock();
          runtime && runtime->IsBackendRunning(pluginID)) {
          OpenKneeboard::SendAPIEvent(
            browser, "pluginBackendStarted", nlohmann::json::object());
        }
      }(mUIThread, mPluginRuntime, mPluginID, browser);
    }
    return true;
  }
  if (name == "okb/onContextReleased") {
    mCurrentPage = {};
    mEnabledExperimentalFeatures = {};
    return true;
  }
#define IMPLEMENT_JS_API(X) \
  if (name == "okbjs/" #X) { \
    this->OnJSAsyncRequest<&Client::X>(frame, process, message); \
    return true; \
  }
  if (name == "okbjs/GetAppSettings" || name == "okbjs/SendToPluginBackend") {
    const auto args = message->GetArgumentList();
    // The page source can be gone; the plugin's back end isn't
    const auto pageSource = mPageSource.lock();
    const auto isPlugin =
      !mPluginID.empty() || (pageSource && pageSource->mKind == Kind::Plugin);
    if (isPlugin && !args->GetBool(2)) {
      this->SendJSAsyncResult(
        frame,
        process,
        args->GetInt(0),
        jsapi_error("This page is not the plugin's own"));
      return true;
    }
  }
  IMPLEMENT_JS_API(EnableExperimentalFeatures)
  IMPLEMENT_JS_API(GetPages)
  IMPLEMENT_JS_API(OpenDeveloperToolsWindow)
  IMPLEMENT_JS_API(RequestPageChange)
  IMPLEMENT_JS_API(SendMessageToPeers)
  IMPLEMENT_JS_API(SetCursorEventsMode)
  IMPLEMENT_JS_API(SetPages)
  IMPLEMENT_JS_API(SetPreferredPixelSize)
  IMPLEMENT_JS_API(GetGraphicsTabletInfo)
  IMPLEMENT_JS_API(GetUnits)
  IMPLEMENT_JS_API(GetAppSettings)
  IMPLEMENT_JS_API(SendToPluginBackend)
#undef IMPLEMENT_JS_API

  return CefClient::OnProcessMessageReceived(browser, frame, process, message);
}

bool ChromiumPageSource::Client::OnBeforePopup(
  CefRefPtr<CefBrowser>,
  CefRefPtr<CefFrame> frame,
  int /*popup_id*/,
  const CefString& target_url,
  const CefString& target_frame_name,
  CefLifeSpanHandler::WindowOpenDisposition,
  bool /*user_gesture*/,
  const CefPopupFeatures&,
  CefWindowInfo&,
  CefRefPtr<CefClient>&,
  CefBrowserSettings&,
  CefRefPtr<CefDictionaryValue>& /* extra_info */,
  bool* /* no_javascript_access */) {
  dprint.Warning(
    "CEF - blocking popup: {} in frame '{}'",
    target_url.ToString(),
    target_frame_name.ToString());

  auto message = CefProcessMessage::Create("okbEvent/console.warn");
  message->GetArgumentList()->SetString(
    0,
    std::format(
      "OpenKneeboard does not support popups; requested popup: {}",
      target_url.ToString()));
  frame->SendProcessMessage(PID_RENDERER, message);

  return /* cancel popup creation */ true;
}

template <auto TMethod>
fire_and_forget ChromiumPageSource::Client::OnJSAsyncRequest(
  CefRefPtr<CefFrame> frame,
  CefProcessId process,
  CefRefPtr<CefProcessMessage> message) {
  // The await can be unbounded (`SendToPluginBackend`): keep `this` alive.
  const CefRefPtr<Client> self {this};
  const auto callID = message->GetArgumentList()->GetInt(0);
  const auto args =
    nlohmann::json::parse(message->GetArgumentList()->GetString(1).ToString());

  self->SendJSAsyncResult(
    frame, process, callID, co_await JSInvoke<TMethod>(self.get(), args));
}

void ChromiumPageSource::Client::SendJSAsyncResult(
  CefRefPtr<CefFrame> frame,
  CefProcessId process,
  int callID,
  JSAPIResult result) {
  auto data = nlohmann::json::object({});
  if (result.has_value()) {
    data.emplace("result", result->is_null() ? "ok" : result.value());
  } else {
    data.emplace("error", result.error());
    dprint.Warning("JS API error: {}", result.error());
  }

  auto message = CefProcessMessage::Create("okb/asyncResult");
  auto args = message->GetArgumentList();
  args->SetInt(0, callID);
  args->SetString(1, data.dump());
  frame->SendProcessMessage(process, message);
}

void ChromiumPageSource::Client::EnableJSAPI(const std::string_view name) {
  auto message = CefProcessMessage::Create("okbEvent/enableAPI");
  auto args = message->GetArgumentList();
  args->SetString(0, CefString(name.data(), name.size()));
  mBrowser->GetMainFrame()->SendProcessMessage(PID_RENDERER, message);
}

void ChromiumPageSource::Client::OnTitleChange(
  CefRefPtr<CefBrowser>,
  const CefString& title) {
  if (auto it = mPageSource.lock()) {
    it->evDocumentTitleChangedEvent.EnqueueForContext(mUIThread, title);
  }
}

void ChromiumPageSource::Client::OnAfterCreated(CefRefPtr<CefBrowser> browser) {
  OPENKNEEBOARD_TraceLoggingScope(
    "ChromiumPageSource::Client::OnAfterCreated()");
  const FatalOnUncaughtExceptions exceptionBoundary;
  browser->GetHost()->AddDevToolsMessageObserver(this);
  mBrowser = browser;
  mBrowserId = mBrowser->GetIdentifier();
  if (!mPluginID.empty()) {
    // The runtime is UI-thread only.
    [](
      winrt::apartment_context ui,
      std::weak_ptr<PluginRuntime> weak,
      std::string pluginID,
      CefRefPtr<CefBrowser> browser) -> fire_and_forget {
      co_await ui;
      const auto runtime = weak.lock();
      if (!runtime) {
        co_return;
      }
      const auto browserID = browser->GetIdentifier();
      runtime->RegisterPage(
        pluginID,
        browserID,
        {
          .mSendEvent =
            [browser](std::string_view name, const nlohmann::json& detail) {
              OpenKneeboard::SendAPIEvent(browser, name, detail);
            },
        });
    }(mUIThread, mPluginRuntime, mPluginID, browser);
  }
}

CefRefPtr<CefBrowser> ChromiumPageSource::Client::GetBrowser() const {
  return mBrowser;
}

std::optional<int> ChromiumPageSource::Client::GetBrowserID() const {
  return mBrowserId;
}

void ChromiumPageSource::Client::PostCursorEvent(const CursorEvent& ev) {
  OPENKNEEBOARD_TraceLoggingScope(
    "ChromiumPageSource::Client::PostCursorEvent()");
  if (!this->GetBrowser()) {
    return;
  }

  const auto host = this->GetBrowser()->GetHost();
  if (!host) {
    return;
  }

  mLastCursorEventAt = std::chrono::steady_clock::now();

  for (const auto& it: mMouse.Next(ev)) {
    using Button = MouseEmulation::Button;
    using enum MouseEmulation::Event::Kind;

    // XButton1 and XButton2 are not currently supported by CEF
    CefMouseEvent cme;
    cme.x = it.mX;
    cme.y = it.mY;
    if (it.mHeld & std::to_underlying(Button::Left)) {
      cme.modifiers |= EVENTFLAG_LEFT_MOUSE_BUTTON;
    }
    if (it.mHeld & std::to_underlying(Button::Right)) {
      cme.modifiers |= EVENTFLAG_RIGHT_MOUSE_BUTTON;
    }
    if (it.mHeld & std::to_underlying(Button::Middle)) {
      cme.modifiers |= EVENTFLAG_MIDDLE_MOUSE_BUTTON;
    }

    switch (it.mKind) {
      case Move:
      case Leave:
        host->SendMouseMoveEvent(cme, /* mouseLeave = */ it.mKind == Leave);
        break;
      case Down:
      case Up: {
        const auto button = it.mButton == Button::Left ? MBT_LEFT
          : it.mButton == Button::Right                ? MBT_RIGHT
                                                       : MBT_MIDDLE;
        host->SendMouseClickEvent(cme, button, it.mKind == Up, 1);
        break;
      }
      case Wheel: {
        // TODO: scale by SPI_GETWHEELSCROLLLINES
        static constexpr int64_t PixelsPerNotch = 40;
        const auto deltaY =
          (it.mWheelDeltaY * PixelsPerNotch) / CursorEvent::MouseWheelDelta;
        host->SendMouseWheelEvent(
          cme, /* deltaX = */ 0, /* deltaY = */ static_cast<int>(deltaY));
        break;
      }
    }
  }
}

task<JSAPIResult> ChromiumPageSource::Client::SetPreferredPixelSize(
  uint32_t width,
  uint32_t height) {
  if (width < 1 || height < 1) {
    co_return jsapi_error("Requested 0px area, ignoring");
  }

  PixelSize size {width, height};
  if (
    width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION
    || height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) {
    dprint.Warning(
      "Web page requested resize to {}x{}, which is outside of D3D11 limits",
      width,
      height);
    size = size.ScaledToFit(
      {
        D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION,
        D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION,
      },
      Geometry2D::ScaleToFitMode::ShrinkOnly);
    if (size.mWidth < 1 || size.mHeight < 1) {
      co_return jsapi_error(
        "Requested size scales down to < 1px in at least 1 dimension");
    }
    dprint("Shrunk to fit: {}x{}", size.mWidth, size.mHeight);
  }

  this->GetRenderHandlerSubclass()->SetSize(size);
  this->GetBrowser()->GetHost()->WasResized();

  co_return nlohmann::json {
    {"result", "resized"},
    {
      "details",
      {
        {"width", size.mWidth},
        {"height", size.mHeight},
      },
    },
  };
}

task<JSAPIResult> ChromiumPageSource::Client::EnableExperimentalFeatures(
  std::vector<ExperimentalFeature> toEnable) {
  std::vector<ExperimentalFeature> enabledThisCall;

  const auto EnableFeature = [&, this](const ExperimentalFeatureView feature) {
    dprint.Warning("JS enabled experimental feature {}", feature);
    const std::string name {feature.mName};
    mEnabledExperimentalFeatures.emplace_back(name, feature.mVersion);
    enabledThisCall.emplace_back(name, feature.mVersion);
  };

  for (auto&& feature: toEnable) {
    if (
      std::ranges::contains(
        mEnabledExperimentalFeatures,
        feature.mName,
        &ExperimentalFeature::mName)) {
      co_return jsapi_error(
        "Experimental feature `{}` is already enabled", feature.mName);
    }

    if (!std::ranges::contains(SupportedExperimentalFeatures, feature)) {
      co_return jsapi_error(
        "`{}` is not a recognized experimental feature", feature);
    }

    EnableFeature(feature);

    if (feature == GraphicsTabletInfoFeature) {
      this->EnableJSAPI(GraphicsTabletInfoFeature.mName);
    }

    if (feature == SetCursorEventsModeFeature) {
      this->EnableJSAPI(SetCursorEventsModeFeature.mName);
    }

    if (feature == PageBasedContentFeature) {
      this->EnableJSAPI(PageBasedContentFeature.mName);
    }

    if (feature == PageBasedContentWithRequestPageChangeFeature) {
      EnableFeature(PageBasedContentFeature);
      this->EnableJSAPI("PageBasedContentWithRequestPageChange");
    }
  }

  co_return nlohmann::json {
    {"result", std::format("Enabled {} features", enabledThisCall.size())},
    {
      "details",
      {
        {"features", enabledThisCall},
      },
    },
  };
}

task<JSAPIResult> ChromiumPageSource::Client::OpenDeveloperToolsWindow() {
  CefWindowInfo windowInfo;
  windowInfo.windowless_rendering_enabled = false;
  CefBrowserSettings settings;
  mBrowser->GetHost()->ShowDevTools(windowInfo, nullptr, settings, {});
  co_return nlohmann::json {};
}

PageID ChromiumPageSource::Client::GetCurrentPage() const {
  return mCurrentPage;
}

nlohmann::json ChromiumPageSource::Client::GetSupportedExperimentalFeatures() {
  return SupportedExperimentalFeatures;
}

ChromiumPageSource::Client::CursorEventsMode
ChromiumPageSource::Client::GetCursorEventsMode() const {
  return mCursorEventsMode;
}

task<JSAPIResult> ChromiumPageSource::Client::SetCursorEventsMode(
  CursorEventsMode mode) {
  if (!std::ranges::contains(
        mEnabledExperimentalFeatures, SetCursorEventsModeFeature)) {
    co_return jsapi_missing_feature_error(SetCursorEventsModeFeature);
  }
  using enum CursorEventsMode;
  if (
    mode == DoodlesOnly
    && !std::ranges::contains(
      mEnabledExperimentalFeatures, DoodlesOnlyFeature)) {
    co_return jsapi_missing_feature_error(DoodlesOnlyFeature);
  }
  mCursorEventsMode = mode;
  co_return nlohmann::json {};
}

task<JSAPIResult> ChromiumPageSource::Client::GetPages() {
  if (!std::ranges::contains(
        mEnabledExperimentalFeatures, PageBasedContentFeature)) {
    co_return jsapi_missing_feature_error(PageBasedContentFeature);
  }
  const auto pageSource = mPageSource.lock();
  if (!pageSource) {
    co_return jsapi_error("Tab no longer exists");
  }

  {
    std::shared_lock lock(pageSource->mStateMutex);
    if (auto state = get_if<PageBasedState>(&pageSource->mState)) {
      if (state->mPages.empty()) {
        co_return nlohmann::json {{"havePages", false}};
      }
      co_return nlohmann::json {{"havePages", true}, {"pages", state->mPages}};
    }
  }

  std::unique_lock lock(pageSource->mStateMutex);
  if (auto state = get_if<PageBasedState>(&pageSource->mState)) {
    if (state->mPages.empty()) {
      co_return nlohmann::json {{"havePages", false}};
    }
    co_return nlohmann::json {{"havePages", true}, {"pages", state->mPages}};
  }
  auto primaryClient = get<ScrollableState>(pageSource->mState).mClient;
  OPENKNEEBOARD_ASSERT(primaryClient->GetBrowserID() == this->GetBrowserID());
  pageSource->mState = PageBasedState {primaryClient};
  co_return nlohmann::json {{"havePages", false}};
}

task<JSAPIResult> ChromiumPageSource::Client::SetPages(
  std::vector<APIPage> pages) {
  auto pageSource = mPageSource.lock();
  if (!pageSource) {
    co_return jsapi_error("Tab no longer exists");
  }
  {
    std::unique_lock lock(pageSource->mStateMutex);
    auto state = get_if<PageBasedState>(&pageSource->mState);
    if (!state) {
      co_return jsapi_error(
        "SetPages() called without first calling GetPages()");
    }

    state->mPages = pages;
  }

  const auto messageBody =
    nlohmann::json {
      {"pages", pages},
    }
      .dump();

  {
    std::shared_lock lock(pageSource->mStateMutex);
    for (auto&& [id, client]:
         get<PageBasedState>(pageSource->mState).mClients) {
      if (client->GetBrowserID() == this->GetBrowserID()) {
        continue;
      }

      auto message = CefProcessMessage::Create("okbEvent/apiEvent");
      auto args = message->GetArgumentList();
      args->SetString(0, "pagesChanged");
      args->SetString(1, messageBody);
      client->mBrowser->GetMainFrame()->SendProcessMessage(
        PID_RENDERER, message);
    }
  }

  pageSource->evContentChangedEvent.EnqueueForContext(mUIThread);
  pageSource->evAvailableFeaturesChangedEvent.EnqueueForContext(mUIThread);

  co_return nlohmann::json {};
}

task<JSAPIResult> ChromiumPageSource::Client::RequestPageChange(
  nlohmann::json data) {
  const auto pageSource = mPageSource.lock();
  if (!pageSource) {
    co_return jsapi_error("Tab no longer exists.");
  }

  std::shared_lock lock(pageSource->mStateMutex);
  auto state = get_if<PageBasedState>(&pageSource->mState);
  if (!state) {
    co_return jsapi_error(
      "RequestPageChange() called without calling GetPages() first");
  }

  if (
    pageSource->mKind != Kind::Plugin
    && (std::chrono::steady_clock::now() - mLastCursorEventAt)
      > std::chrono::milliseconds(100)) {
    co_return jsapi_error(
      "Web Dashboards can only call `RequestPageChange()` shortly after a "
      "cursor event; to remove this limit, create an OpenKneeboard plugin.");
  }

  const auto guid = data.at("guid").get<winrt::guid>();
  auto pageIt = std::ranges::find(state->mPages, guid, &APIPage::mGuid);
  if (pageIt == state->mPages.end()) {
    co_return jsapi_error("Couldn't find page with GUID {}", guid);
  }
  const auto page = *pageIt;
  const auto clientIt = std::ranges::find(
    state->mClients, this, [](const auto& pair) { return pair.second.get(); });
  if (clientIt == state->mClients.end()) {
    co_return jsapi_error("Couldn't find kneeboardViewID for current client");
  }
  lock.unlock();

  this->SetCurrentPage(page.mPageID, page.mPixelSize);
  co_return nlohmann::json {};
}

void ChromiumPageSource::Client::SetCurrentPage(
  PageID pageID,
  const PixelSize& size) {
  if (pageID == mCurrentPage) {
    return;
  }

  if (size != mRenderHandler->GetSize()) {
    mRenderHandler->SetSize(size);
    mBrowser->GetHost()->WasResized();
  }

  mCurrentPage = pageID;

  if (!mViewID.has_value()) {
    return;
  }

  const auto pageSource = mPageSource.lock();
  if (!pageSource) {
    return;
  }

  std::shared_lock lock(pageSource->mStateMutex);
  auto state = get_if<PageBasedState>(&pageSource->mState);
  if (!state) {
    return;
  }
  auto it = std::ranges::find(state->mPages, pageID, &APIPage::mPageID);
  if (it == state->mPages.end()) {
    return;
  }
  auto page = *it;
  lock.unlock();

  auto message = CefProcessMessage::Create("okbEvent/apiEvent");
  auto args = message->GetArgumentList();
  args->SetString(0, "pageChanged");
  args->SetString(1, nlohmann::json {{"page", page}}.dump());

  mBrowser->GetMainFrame()->SendProcessMessage(PID_RENDERER, message);

  pageSource->evPageChangeRequestedEvent.EnqueueForContext(
    mUIThread, mViewID.value(), page.mPageID);
}

task<JSAPIResult> ChromiumPageSource::Client::SendMessageToPeers(
  nlohmann::json apiMessage) {
  auto pageSource = mPageSource.lock();
  if (!pageSource) {
    co_return jsapi_error("Tab no longer exists");
  }
  std::shared_lock lock(pageSource->mStateMutex);
  auto state = get_if<PageBasedState>(&pageSource->mState);
  if (!state) {
    co_return jsapi_error(
      "SendMessageToPeers() called without first calling GetPages()");
  }

  const auto messageBody = nlohmann::json {{"message", apiMessage}}.dump();

  const auto myID = mBrowser->GetIdentifier();
  for (auto&& [view, client]: state->mClients) {
    auto browser = client->GetBrowser();
    if (!browser) {
      continue;
    }
    if (browser->GetIdentifier() == myID) {
      continue;
    }
    auto message = CefProcessMessage::Create("okbEvent/apiEvent");
    auto args = message->GetArgumentList();
    args->SetString(0, "peerMessage");
    args->SetString(1, messageBody);
    OPENKNEEBOARD_ASSERT(message->IsValid());
    browser->GetMainFrame()->SendProcessMessage(PID_RENDERER, message);
  }
  co_return {};
}

void ChromiumPageSource::Client::SetViewID(KneeboardViewID id) { mViewID = id; }

void ChromiumPageSource::Client::PostCustomAction(
  std::string_view actionID,
  const nlohmann::json& arg) {
  auto message = CefProcessMessage::Create("okbEvent/apiEvent");
  auto args = message->GetArgumentList();
  args->SetString(0, "plugin/tab/customAction");
  args->SetString(
    1,
    nlohmann::json {
      {"id", actionID},
      {"extraData", arg},
    }
      .dump());
  mBrowser->GetMainFrame()->SendProcessMessage(PID_RENDERER, message);
}

void ChromiumPageSource::Client::SendAPIEvent(
  const std::string_view name,
  const nlohmann::json& detail) {
  if (mBrowser) {
    OpenKneeboard::SendAPIEvent(mBrowser, name, detail);
  }
}

task<JSAPIResult> ChromiumPageSource::Client::GetUnits() {
  auto pageSource = mPageSource.lock();
  if (!pageSource) {
    co_return jsapi_error("Tab no longer exists");
  }
  // Always the current settings, never the init data: pages survive reloads.
  co_return ToJSAPI(pageSource->mKneeboard->GetAppSettings().mUnits);
}

task<JSAPIResult> ChromiumPageSource::Client::GetAppSettings() {
  auto pageSource = mPageSource.lock();
  if (!pageSource) {
    co_return jsapi_error("Tab no longer exists");
  }
  if (pageSource->mKind != Kind::Plugin) {
    co_return jsapi_error("This page is not a plugin app");
  }
  std::shared_lock lock(pageSource->mStateMutex);
  co_return pageSource->mSettings.mAppSettings;
}

task<JSAPIResult> ChromiumPageSource::Client::GetGraphicsTabletInfo() {
  auto pageSource = mPageSource.lock();
  if (!pageSource) {
    co_return jsapi_error("Tab no longer exists");
  }

  auto tablets = pageSource->mKneeboard->GetTabletInputAdapter();
  std::optional<TabletInfo> tablet;
  if (tablets) {
    const auto info = tablets->GetTabletInfo();
    if (!info.empty()) {
      tablet = {info.front()};
    }
  }
  auto orientation = TabletSettings::Device {}.mOrientation;
  if (tablet) {
    const auto& devices = tablets->GetSettings().mDevices;
    if (devices.contains(tablet->mDevicePersistentID)) {
      orientation = devices.at(tablet->mDevicePersistentID).mOrientation;
    }
  }

  if (!tablet) {
    co_return nlohmann::json {
      {"HaveTablet", false},
      {"SuggestedPixelSize", Config::DefaultPixelSize},
    };
  }

  const auto inputResolution = Geometry2D::Size {
    tablet->mMaxX,
    tablet->mMaxY,
  };
  const auto gcd = std::gcd(
    numeric_cast<uint32_t>(tablet->mMaxX),
    numeric_cast<uint32_t>(tablet->mMaxY));
  auto suggested =
    Geometry2D::Size {
      tablet->mMaxX / gcd,
      tablet->mMaxY / gcd,
    }
      .Rounded<uint32_t>()
      .IntegerScaledToFit(
        {1024, 1024}, Geometry2D::ScaleToFitMode::ShrinkOrGrow);

  using TO = TabletOrientation;
  if (orientation == TO::RotateCW270 || orientation == TO::RotateCW90) {
    std::swap(suggested.mWidth, suggested.mHeight);
  }

  co_return nlohmann::json {
    {"HaveTablet", true},
    {"InputResolution", inputResolution},
    {"InputOrientation", orientation},
    {"SuggestedPixelSize", suggested},
  };
}

task<JSAPIResult> ChromiumPageSource::Client::SendToPluginBackend(
  nlohmann::json message) {
  // Also checked here: a page can call the native API without the shim.
  if (mPluginID.empty() || !mBrowserId) {
    co_return jsapi_error("This page has no plugin back end");
  }
  const auto pluginID = mPluginID;
  const auto browserID = static_cast<uint64_t>(*mBrowserId);
  const auto weak = mPluginRuntime;
  co_await mUIThread;
  const auto runtime = weak.lock();
  if (!runtime) {
    co_return jsapi_error("not running");
  }
  auto reply =
    co_await runtime->SendToBackend(pluginID, browserID, std::move(message));
  if (!reply) {
    co_return std::unexpected {std::move(reply.error())};
  }
  // Wrapped, so a falsy reply such as `null` or `0` survives the shim.
  co_return nlohmann::json {{"reply", std::move(*reply)}};
}

}// namespace OpenKneeboard
