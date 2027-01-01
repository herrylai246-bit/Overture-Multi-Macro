#ifdef OVERTURE_SINGLE_FILE
#include "../common/RuntimeFiles.hpp"
#endif
#include "BrowserLogin.hpp"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

#include "../app/Config.hpp"
#include "../common/Http.hpp"
#include "../common/Json.hpp"
#include "WebView2.h"

namespace {

constexpr wchar_t kWindowClass[] = L"OvertureWebView2Login";
constexpr UINT_PTR kCookieTimer = 1;

struct LoginContext;

template <typename Interface>
class HandlerBase : public Interface {
public:
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG left = --references_;
        if (left == 0) delete this;
        return left;
    }

protected:
    virtual ~HandlerBase() = default;
    std::atomic<ULONG> references_{1};
};

class EnvironmentHandler final
    : public HandlerBase<
          ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler> {
public:
    explicit EnvironmentHandler(const std::shared_ptr<LoginContext>& context) : context_(context) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override;
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT error,
                                     ICoreWebView2Environment* environment) override;

private:
    std::weak_ptr<LoginContext> context_;
};

class ControllerHandler final
    : public HandlerBase<
          ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
public:
    explicit ControllerHandler(const std::shared_ptr<LoginContext>& context) : context_(context) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override;
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT error,
                                     ICoreWebView2Controller* controller) override;

private:
    std::weak_ptr<LoginContext> context_;
};

class CookieHandler final
    : public HandlerBase<ICoreWebView2GetCookiesCompletedHandler> {
public:
    explicit CookieHandler(const std::shared_ptr<LoginContext>& context) : context_(context) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override;
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT error,
                                     ICoreWebView2CookieList* cookies) override;

private:
    std::weak_ptr<LoginContext> context_;
};

using CreateEnvironmentFn = HRESULT(STDAPICALLTYPE*)(
    PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*,
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);

struct LoginContext : std::enable_shared_from_this<LoginContext> {
    HWND window = nullptr;
    ICoreWebView2Controller* controller = nullptr;
    ICoreWebView2* webView = nullptr;
    bool cookieRequestInFlight = false;
    bool finished = false;
    std::chrono::steady_clock::time_point deadline;
    BrowserLoginResult result;

    ~LoginContext() {
        if (controller) {
            controller->Close();
            controller->Release();
        }
        if (webView) webView->Release();
    }

    void fail(const std::string& error) {
        if (finished) return;
        result.error = error;
        finished = true;
        if (window) PostMessageW(window, WM_CLOSE, 0, 0);
    }

    void onEnvironment(HRESULT error, ICoreWebView2Environment* environment) {
        if (FAILED(error) || !environment) {
            fail("WebView2 無法建立瀏覽器環境。請安裝或修復 Microsoft Edge "
                 "WebView2 Runtime。");
            return;
        }
        auto* handler = new ControllerHandler(shared_from_this());
        HRESULT hr =
            environment->CreateCoreWebView2Controller(window, handler);
        handler->Release();
        if (FAILED(hr)) fail("WebView2 無法建立登入控制器。");
    }

    void onController(HRESULT error, ICoreWebView2Controller* value) {
        if (FAILED(error) || !value) {
            fail("WebView2 無法開啟內嵌登入頁面。");
            return;
        }
        controller = value;
        controller->AddRef();
        if (FAILED(controller->get_CoreWebView2(&webView)) || !webView) {
            fail("WebView2 無法顯示登入頁面。");
            return;
        }
        resize();
        if (FAILED(webView->Navigate(L"https://www.roblox.com/login"))) {
            fail("無法開啟 Roblox 登入頁面。請關閉後重試。");
        }
    }

    void resize() {
        if (!controller || !window) return;
        RECT bounds{};
        GetClientRect(window, &bounds);
        controller->put_Bounds(bounds);
    }

    void requestCookies() {
        if (finished) return;
        if (std::chrono::steady_clock::now() >= deadline) {
            fail(webView ? "登入逾時，請重新開啟登入視窗。"
                         : "登入視窗初始化逾時，請確認 WebView2 Runtime 後重試。");
            return;
        }

        if (!webView || cookieRequestInFlight) return;

        ICoreWebView2_2* webView2 = nullptr;
        if (FAILED(webView->QueryInterface(IID_ICoreWebView2_2,
                                           reinterpret_cast<void**>(&webView2))) ||
            !webView2) {
            fail("目前的 WebView2 Runtime 版本無法讀取登入資料，請更新後再試。");
            return;
        }
        ICoreWebView2CookieManager* manager = nullptr;
        HRESULT hr = webView2->get_CookieManager(&manager);
        webView2->Release();
        if (FAILED(hr) || !manager) return;

        cookieRequestInFlight = true;
        auto* handler = new CookieHandler(shared_from_this());
        hr = manager->GetCookies(L"https://www.roblox.com", handler);
        handler->Release();
        manager->Release();
        if (FAILED(hr)) cookieRequestInFlight = false;
    }

    void onCookies(HRESULT error, ICoreWebView2CookieList* cookies) {
        cookieRequestInFlight = false;
        if (FAILED(error) || !cookies || finished) return;

        UINT32 count = 0;
        if (FAILED(cookies->get_Count(&count))) return;
        for (UINT32 index = 0; index < count; ++index) {
            ICoreWebView2Cookie* cookie = nullptr;
            if (FAILED(cookies->GetValueAtIndex(index, &cookie)) || !cookie) {
                continue;
            }
            LPWSTR name = nullptr;
            LPWSTR value = nullptr;
            LPWSTR domain = nullptr;
            cookie->get_Name(&name);
            cookie->get_Value(&value);
            cookie->get_Domain(&domain);

            const bool match =
                name && value && domain &&
                std::wstring(name) == L".ROBLOSECURITY" &&
                std::wstring(domain).find(L"roblox.com") != std::wstring::npos;
            if (match) result.cookie = http::toUtf8(value);

            if (name) CoTaskMemFree(name);
            if (value) CoTaskMemFree(value);
            if (domain) CoTaskMemFree(domain);
            cookie->Release();
            if (!result.cookie.empty()) break;
        }

        if (result.cookie.empty()) return;
        http::Response identity = http::get(
            "https://users.roblox.com/v1/users/authenticated",
            {{"Cookie", ".ROBLOSECURITY=" + result.cookie},
             {"User-Agent", "Mozilla/5.0"}});
        json::Value user;
        if (!identity.ok() || !json::parse(identity.body, user)) {
            result.cookie.clear();
            return;
        }
        result.userId = std::to_string(user["id"].as_int(0));
        result.username = user["name"].as_string();
        result.displayName = user["displayName"].as_string();
        if (result.userId == "0" || result.username.empty()) {
            result.cookie.clear();
            return;
        }

        result.success = true;
        finished = true;
        PostMessageW(window, WM_CLOSE, 0, 0);
    }
};

HRESULT EnvironmentHandler::QueryInterface(REFIID iid, void** object) {
    if (!object) return E_POINTER;
    if (iid == IID_IUnknown ||
        iid == IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler) {
        *object = static_cast<
            ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*>(this);
        AddRef();
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

HRESULT EnvironmentHandler::Invoke(HRESULT error,
                                   ICoreWebView2Environment* environment) {
    if (auto context = context_.lock(); context && !context->finished) {
        context->onEnvironment(error, environment);
    }
    return S_OK;
}

HRESULT ControllerHandler::QueryInterface(REFIID iid, void** object) {
    if (!object) return E_POINTER;
    if (iid == IID_IUnknown ||
        iid == IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler) {
        *object = static_cast<
            ICoreWebView2CreateCoreWebView2ControllerCompletedHandler*>(this);
        AddRef();
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

HRESULT ControllerHandler::Invoke(HRESULT error,
                                  ICoreWebView2Controller* controller) {
    if (auto context = context_.lock(); context && !context->finished) {
        context->onController(error, controller);
    }
    return S_OK;
}

HRESULT CookieHandler::QueryInterface(REFIID iid, void** object) {
    if (!object) return E_POINTER;
    if (iid == IID_IUnknown ||
        iid == IID_ICoreWebView2GetCookiesCompletedHandler) {
        *object =
            static_cast<ICoreWebView2GetCookiesCompletedHandler*>(this);
        AddRef();
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

HRESULT CookieHandler::Invoke(HRESULT error,
                              ICoreWebView2CookieList* cookies) {
    if (auto context = context_.lock(); context && !context->finished) {
        context->onCookies(error, cookies);
    }
    return S_OK;
}

LRESULT CALLBACK loginWindowProc(HWND window, UINT message, WPARAM wParam,
                                 LPARAM lParam) {
    LoginContext* context = reinterpret_cast<LoginContext*>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        context = static_cast<LoginContext*>(create->lpCreateParams);
        context->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA,
                         reinterpret_cast<LONG_PTR>(context));
    }
    if (!context) return DefWindowProcW(window, message, wParam, lParam);

    switch (message) {
        case WM_SIZE:
            context->resize();
            return 0;
        case WM_TIMER:
            if (wParam == kCookieTimer) context->requestCookies();
            return 0;
        case WM_CLOSE:
            if (!context->finished) {
                context->result.error = "登入已取消。";
                context->finished = true;
            }
            DestroyWindow(window);
            return 0;
        case WM_DESTROY:
            context->finished = true;
            context->window = nullptr;
            KillTimer(window, kCookieTimer);
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(window, message, wParam, lParam);
    }
}

std::wstring loaderPath() {
#ifdef OVERTURE_SINGLE_FILE
    return (runtime_files::directory() / L"WebView2Loader.dll").wstring();
#else
    wchar_t modulePath[MAX_PATH * 4]{};
    GetModuleFileNameW(nullptr, modulePath, static_cast<DWORD>(std::size(modulePath)));
    std::filesystem::path path(modulePath);
    return (path.parent_path() / L"WebView2Loader.dll").wstring();
#endif
}

} // namespace

bool BrowserLogin::showPending(HWND owner) {
    for (HWND window = FindWindowExW(nullptr, nullptr, kWindowClass, nullptr); window;
         window = FindWindowExW(nullptr, window, kWindowClass, nullptr)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        if (pid == GetCurrentProcessId() && GetWindow(window, GW_OWNER) == owner) {
            ShowWindowAsync(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
            SetForegroundWindow(window);
            return true;
        }
    }
    return false;
}

BrowserLoginResult BrowserLogin::capture(int timeoutSeconds, HWND owner) {
    auto lifetime = std::make_shared<LoginContext>();
    LoginContext& context = *lifetime;
    context.deadline = std::chrono::steady_clock::now() +
                       std::chrono::seconds(timeoutSeconds);

    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
        context.result.error = "Windows COM 初始化失敗。";
        return context.result;
    }

    HMODULE loader = LoadLibraryExW(loaderPath().c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
    if (!loader) {
        context.result.error =
            "無法載入 WebView2Loader.dll。請重新開啟 Macro。";
        CoUninitialize();
        return context.result;
    }
    auto createEnvironment = reinterpret_cast<CreateEnvironmentFn>(
        GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions"));
    if (!createEnvironment) {
        context.result.error = "WebView2Loader.dll 無效。";
        FreeLibrary(loader);
        CoUninitialize();
        return context.result;
    }

    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = loginWindowProc;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.lpszClassName = kWindowClass;
    windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
    windowClass.hbrBackground =
        reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    RegisterClassW(&windowClass);

    RECT desired{0, 0, 920, 720};
    AdjustWindowRect(&desired, WS_OVERLAPPEDWINDOW, FALSE);
    HWND window = CreateWindowExW(
        0, kWindowClass, L"登入 Roblox — Overture Multi Macro",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
        desired.right - desired.left, desired.bottom - desired.top, owner,
        nullptr, windowClass.hInstance, &context);
    if (!window) {
        context.result.error = "無法建立登入視窗。";
        FreeLibrary(loader);
        CoUninitialize();
        return context.result;
    }

    // Each login gets its own throwaway profile. If a previous WebView2
    // browser process still holds its folder locked (crash, slow teardown),
    // remove_all fails silently and the old cookie jar — including the last
    // account's .ROBLOSECURITY — would otherwise be reused by this login.
    const std::wstring configDirWide = http::toWide(Config::configDir());
    const std::wstring profilePrefix = L"webview2-login-profile";
    std::error_code fileError;
    for (const auto& entry :
         std::filesystem::directory_iterator(configDirWide, fileError)) {
        if (entry.is_directory(fileError) &&
            entry.path().filename().wstring().rfind(profilePrefix, 0) == 0) {
            std::filesystem::remove_all(entry.path(), fileError);
        }
    }
    const std::wstring profile =
        configDirWide + L"\\" + profilePrefix + L"-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetTickCount64());
    std::filesystem::remove_all(profile, fileError);
    if (!SetTimer(window, kCookieTimer, 1000, nullptr)) {
        context.fail("無法啟動登入計時器，請重試。");
    } else {
        auto* handler = new EnvironmentHandler(lifetime);
        HRESULT createResult =
            createEnvironment(nullptr, profile.c_str(), nullptr, handler);
        handler->Release();
        if (FAILED(createResult)) {
            context.fail("WebView2 Runtime 無法使用。請安裝 Microsoft Edge WebView2 Runtime。");
        }
    }

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    // Release WebView COM objects before deleting their user-data directory.
    if (context.controller) {
        context.controller->Close();
        context.controller->Release();
        context.controller = nullptr;
    }
    if (context.webView) {
        context.webView->Release();
        context.webView = nullptr;
    }
    FreeLibrary(loader);
    CoUninitialize();
    // WebView2 child processes can hold files for a short time after the
    // controller closes. Retry so the isolated login profile (including
    // cookies/cache) is not left behind.
    for (int attempt = 0; attempt < 10; ++attempt) {
        fileError.clear();
        std::filesystem::remove_all(profile, fileError);
        if (!std::filesystem::exists(profile)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }
    return context.result;
}
