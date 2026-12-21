#include "translator.h"
#include <windows.h>
#include <winhttp.h>
#include <wincrypt.h>
#include <filesystem>
#include <string>
#include <vector>
#include <algorithm>
#include <cwctype>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <new>
#include <system_error>

namespace {
constexpr wchar_t SETTINGS_CLASS[] = L"LinuoTranslatorSettingsWindow";
constexpr int ID_APPID_EDIT = 8101;
constexpr int ID_KEY_EDIT = 8102;
constexpr int ID_SAVE = 8103;
constexpr int ID_CANCEL = 8104;
constexpr wchar_t CONFIG_VERSION[] = L"BAIDU_IMAGE_TRANSLATOR_V4\n";
constexpr wchar_t CONFIG_VERSION_V3[] = L"BAIDU_IMAGE_OCR_V3\n";
constexpr wchar_t CONFIG_VERSION_V2[] = L"BAIDU_TRANSLATOR_V2\n";
constexpr wchar_t CONFIG_VERSION_V1[] = L"BAIDU_TRANSLATOR_V1\n";
static HWND g_settingsWindow = nullptr;

struct SettingsState {
    HWND appIdEdit = nullptr;
    HWND keyEdit = nullptr;
};

static std::wstring TranslatorConfigPath() {
    std::wstring dir = LocalAppDataPath() + L"\\LinuoClipboard";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir + L"\\translator.dat";
}

static std::wstring GetControlText(HWND hwnd) {
    const int length = hwnd ? GetWindowTextLengthW(hwnd) : 0;
    std::wstring value(static_cast<size_t>(std::max(0, length)) + 1, L'\0');
    if (length > 0) GetWindowTextW(hwnd, value.data(), length + 1);
    value.resize(static_cast<size_t>(std::max(0, length)));
    return value;
}

static std::wstring Trim(std::wstring value) {
    while (!value.empty() && iswspace(value.front())) value.erase(value.begin());
    while (!value.empty() && iswspace(value.back())) value.pop_back();
    return value;
}

static void AppendUtf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

static bool ParseJsonString(const std::string& json, size_t quotePos,
                            std::wstring& value, size_t* endPos = nullptr) {
    if (quotePos >= json.size() || json[quotePos] != '"') return false;

    std::string utf8;
    for (size_t i = quotePos + 1; i < json.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(json[i]);
        if (ch == '"') {
            value = Utf8ToWide(utf8);
            if (endPos) *endPos = i + 1;
            return true;
        }
        if (ch != '\\') {
            utf8.push_back(static_cast<char>(ch));
            continue;
        }

        if (++i >= json.size()) return false;
        switch (json[i]) {
        case '"': utf8.push_back('"'); break;
        case '\\': utf8.push_back('\\'); break;
        case '/': utf8.push_back('/'); break;
        case 'b': utf8.push_back('\b'); break;
        case 'f': utf8.push_back('\f'); break;
        case 'n': utf8.push_back('\n'); break;
        case 'r': utf8.push_back('\r'); break;
        case 't': utf8.push_back('\t'); break;
        case 'u': {
            if (i + 4 >= json.size()) return false;
            uint32_t cp = 0;
            for (int k = 1; k <= 4; ++k) {
                const char h = json[i + k];
                cp <<= 4;
                if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(h - 'a' + 10);
                else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(h - 'A' + 10);
                else return false;
            }
            i += 4;

            // 将 JSON 中的 UTF-16 代理对合并为一个 Unicode 码点。
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 < json.size() &&
                json[i + 1] == '\\' && json[i + 2] == 'u') {
                uint32_t low = 0;
                bool valid = true;
                for (int k = 3; k <= 6; ++k) {
                    const char h = json[i + k];
                    low <<= 4;
                    if (h >= '0' && h <= '9') low |= static_cast<uint32_t>(h - '0');
                    else if (h >= 'a' && h <= 'f') low |= static_cast<uint32_t>(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') low |= static_cast<uint32_t>(h - 'A' + 10);
                    else { valid = false; break; }
                }
                if (valid && low >= 0xDC00 && low <= 0xDFFF) {
                    cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                    i += 6;
                }
            }
            AppendUtf8(utf8, cp);
            break;
        }
        default:
            return false;
        }
    }
    return false;
}

static bool ExtractJsonValueText(const std::string& json,
                                 const std::string& key,
                                 std::wstring& value) {
    const size_t keyPos = json.find("\"" + key + "\"");
    if (keyPos == std::string::npos) return false;

    const size_t colon = json.find(':', keyPos + key.size() + 2);
    if (colon == std::string::npos) return false;

    size_t start = colon + 1;
    while (start < json.size() &&
           (json[start] == ' ' || json[start] == '\r' ||
            json[start] == '\n' || json[start] == '\t')) {
        ++start;
    }
    if (start >= json.size()) return false;

    if (json[start] == '"') {
        return ParseJsonString(json, start, value);
    }

    size_t end = json.find_first_of(",}", start);
    if (end == std::string::npos) end = json.size();
    while (end > start &&
           (json[end - 1] == ' ' || json[end - 1] == '\r' ||
            json[end - 1] == '\n' || json[end - 1] == '\t')) {
        --end;
    }
    value = Utf8ToWide(json.substr(start, end - start));
    return !value.empty();
}

static bool ReadHttpBody(HINTERNET request, std::string& body) {
    body.clear();
    DWORD available = 0;
    for (;;) {
        if (!WinHttpQueryDataAvailable(request, &available)) return false;
        if (available == 0) break;
        if (body.size() + available > 8 * 1024 * 1024) return false;

        const size_t oldSize = body.size();
        body.resize(oldSize + available);
        DWORD read = 0;
        if (!WinHttpReadData(request, body.data() + oldSize, available, &read)) return false;
        body.resize(oldSize + read);
        if (read == 0) break;
    }
    return true;
}

static std::string UrlEncodeUtf8(const std::string& value) {
    static constexpr char HEX[] = "0123456789ABCDEF";
    std::string encoded;
    encoded.reserve(value.size() * 3);

    for (const unsigned char ch : value) {
        const bool unreserved =
            (ch >= 'A' && ch <= 'Z') ||
            (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') ||
            ch == '-' || ch == '_' || ch == '.' || ch == '~';
        if (unreserved) {
            encoded.push_back(static_cast<char>(ch));
        } else {
            encoded.push_back('%');
            encoded.push_back(HEX[(ch >> 4) & 0x0F]);
            encoded.push_back(HEX[ch & 0x0F]);
        }
    }
    return encoded;
}

static bool MakeSalt(std::string& salt) {
    BYTE randomBytes[16]{};
    HCRYPTPROV provider = 0;
    if (!CryptAcquireContextW(&provider, nullptr, nullptr,
                              PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) {
        return false;
    }

    const BOOL randomOk = CryptGenRandom(
        provider,
        static_cast<DWORD>(sizeof(randomBytes)),
        randomBytes);
    CryptReleaseContext(provider, 0);
    if (!randomOk) return false;

    static constexpr char HEX[] = "0123456789abcdef";
    salt.clear();
    salt.reserve(sizeof(randomBytes) * 2);
    for (const BYTE byte : randomBytes) {
        salt.push_back(HEX[(byte >> 4) & 0x0F]);
        salt.push_back(HEX[byte & 0x0F]);
    }
    SecureZeroMemory(randomBytes, sizeof(randomBytes));
    return true;
}

static std::string Md5Hex(const std::string& data) {
    HCRYPTPROV provider = 0;
    HCRYPTHASH hash = 0;
    if (!CryptAcquireContextW(&provider, nullptr, nullptr,
                              PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) {
        return {};
    }

    bool ok = CryptCreateHash(provider, CALG_MD5, 0, 0, &hash) != FALSE;
    if (ok) {
        ok = CryptHashData(
            hash,
            reinterpret_cast<const BYTE*>(data.data()),
            static_cast<DWORD>(data.size()),
            0) != FALSE;
    }

    BYTE digest[16]{};
    DWORD digestSize = static_cast<DWORD>(sizeof(digest));
    if (ok) {
        ok = CryptGetHashParam(hash, HP_HASHVAL, digest, &digestSize, 0) != FALSE;
    }

    if (hash) CryptDestroyHash(hash);
    CryptReleaseContext(provider, 0);
    if (!ok || digestSize != sizeof(digest)) return {};

    static constexpr char HEX[] = "0123456789abcdef";
    std::string result;
    result.reserve(32);
    for (const BYTE byte : digest) {
        result.push_back(HEX[(byte >> 4) & 0x0F]);
        result.push_back(HEX[byte & 0x0F]);
    }
    SecureZeroMemory(digest, sizeof(digest));
    return result;
}

static std::wstring BaiduTargetLanguage(const std::wstring& target) {
    if (target.empty() || target == L"zh-Hans" || target == L"zh-CN" || target == L"zh")
        return L"zh";       // 百度简体中文
    if (target == L"zh-Hant" || target == L"zh-TW")
        return L"cht";      // 百度繁体中文
    return target;
}

static LRESULT CALLBACK SettingsWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<SettingsState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_NCCREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    case WM_CREATE: {
        state = reinterpret_cast<SettingsState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        auto label = [&](const wchar_t* text, int y) {
            return CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE,
                18, y, 390, 20, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        };
        auto edit = [&](int id, int y, bool password = false) {
            return CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | (password ? ES_PASSWORD : 0),
                18, y, 390, 25, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                GetModuleHandleW(nullptr), nullptr);
        };
        label(L"百度图片翻译 APP ID", 18);
        state->appIdEdit = edit(ID_APPID_EDIT, 40);
        label(L"百度图片翻译 AppKey", 82);
        state->keyEdit = edit(ID_KEY_EDIT, 104, true);
        label(L"图片翻译由百度 API 提供；文本 OCR 使用 Windows 系统本机识别。", 148);
        label(L"文本 OCR 不会调用百度 OCR，也不会上传到百度云。", 172);
        label(L"图片翻译密钥使用 Windows DPAPI 加密保存在本机。", 196);
        HWND save = CreateWindowExW(0, L"BUTTON", L"保存",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
            238, 228, 78, 30, hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_SAVE)),
            GetModuleHandleW(nullptr), nullptr);
        HWND cancel = CreateWindowExW(0, L"BUTTON", L"取消",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            328, 228, 78, 30, hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_CANCEL)),
            GetModuleHandleW(nullptr), nullptr);
        for (HWND control : { state->appIdEdit, state->keyEdit, save, cancel }) {
            if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        }
        TranslatorConfig config;
        LoadTranslatorConfig(config);
        SetWindowTextW(state->appIdEdit, config.imageAppId.c_str());
        SetWindowTextW(state->keyEdit, config.imageKey.c_str());
        for (std::wstring* value : { &config.imageAppId, &config.imageKey })
            if (!value->empty()) SecureZeroMemory(value->data(), value->size() * sizeof(wchar_t));
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == ID_SAVE) {
            if (!state) return 0;
            TranslatorConfig config;
            config.imageAppId = Trim(GetControlText(state->appIdEdit));
            config.imageKey = Trim(GetControlText(state->keyEdit));
            std::wstring error;
            if (!SaveTranslatorConfig(config, &error)) {
                MessageBoxW(hwnd, error.c_str(), L"百度图片翻译设置", MB_OK | MB_ICONWARNING);
                if (!config.imageAppId.empty()) SecureZeroMemory(config.imageAppId.data(), config.imageAppId.size() * sizeof(wchar_t));
                if (!config.imageKey.empty()) SecureZeroMemory(config.imageKey.data(), config.imageKey.size() * sizeof(wchar_t));
                return 0;
            }
            if (!config.imageAppId.empty()) SecureZeroMemory(config.imageAppId.data(), config.imageAppId.size() * sizeof(wchar_t));
            if (!config.imageKey.empty()) SecureZeroMemory(config.imageKey.data(), config.imageKey.size() * sizeof(wchar_t));

            HWND owner = GetWindow(hwnd, GW_OWNER);
            MessageBoxW(hwnd, L"百度图片翻译设置已安全保存。", L"图片翻译设置", MB_OK | MB_ICONINFORMATION);
            DestroyWindow(hwnd);
            if (owner && IsWindow(owner))
                PostMessageW(owner, WM_TRANSLATOR_CONFIG_SAVED, 0, 0);
            return 0;
        }
        if (LOWORD(wParam) == ID_CANCEL) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        delete state;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        g_settingsWindow = nullptr;
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}
} // namespace

bool LoadTranslatorConfig(TranslatorConfig& config) {
    config = {};
    const std::wstring path = TranslatorConfigPath();
    HANDLE file = CreateFileW(
        path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    const DWORD fileSize = GetFileSize(file, nullptr);
    if (fileSize == INVALID_FILE_SIZE || fileSize == 0 || fileSize > 65536) {
        CloseHandle(file);
        return false;
    }

    std::vector<BYTE> encrypted(fileSize);
    DWORD read = 0;
    const bool readOk = ReadFile(file, encrypted.data(), fileSize, &read, nullptr) &&
                        read == fileSize;
    CloseHandle(file);
    if (!readOk) return false;

    DATA_BLOB input{ static_cast<DWORD>(encrypted.size()), encrypted.data() };
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        return false;
    }

    std::wstring value;
    if (output.cbData >= sizeof(wchar_t) && output.cbData % sizeof(wchar_t) == 0) {
        value.assign(
            reinterpret_cast<const wchar_t*>(output.pbData),
            output.cbData / sizeof(wchar_t));
    }
    if (output.pbData) {
        SecureZeroMemory(output.pbData, output.cbData);
        LocalFree(output.pbData);
    }

    // V1/V2/V3 旧配置继续兼容：只读取前两项图片翻译凭证，忽略并清理历史 OCR 凭证。
    const std::wstring v4(CONFIG_VERSION), v3(CONFIG_VERSION_V3),
        v2(CONFIG_VERSION_V2), v1(CONFIG_VERSION_V1);
    size_t prefix = 0;
    if (value.compare(0, v4.size(), v4) == 0) prefix = v4.size();
    else if (value.compare(0, v3.size(), v3) == 0) prefix = v3.size();
    else if (value.compare(0, v2.size(), v2) == 0) prefix = v2.size();
    else if (value.compare(0, v1.size(), v1) == 0) prefix = v1.size();
    else {
        if (!value.empty()) SecureZeroMemory(value.data(), value.size() * sizeof(wchar_t));
        return false;
    }
    std::vector<std::wstring> fields;
    size_t pos = prefix;
    for (;;) {
        size_t eol = value.find(L'\n', pos);
        if (eol == std::wstring::npos) { fields.push_back(value.substr(pos)); break; }
        fields.push_back(value.substr(pos, eol - pos));
        pos = eol + 1;
    }
    if (fields.size() < 2) {
        if (!value.empty()) SecureZeroMemory(value.data(), value.size() * sizeof(wchar_t));
        return false;
    }
    config.imageAppId = fields[0];
    config.imageKey = fields[1];
    for (auto& field : fields) {
        if (!field.empty()) SecureZeroMemory(field.data(), field.size() * sizeof(wchar_t));
    }
    if (!value.empty()) SecureZeroMemory(value.data(), value.size() * sizeof(wchar_t));
    return !config.imageAppId.empty() || !config.imageKey.empty();
}

bool SaveTranslatorConfig(const TranslatorConfig& config, std::wstring* error) {
    const std::wstring appId = Trim(config.imageAppId);
    const std::wstring key = Trim(config.imageKey);
    if (appId.empty() != key.empty()) {
        if (error) *error = L"百度图片翻译 APP ID 和 AppKey 必须成对填写。";
        return false;
    }
    if (appId.find_first_of(L"\r\n") != std::wstring::npos || key.find_first_of(L"\r\n") != std::wstring::npos) {
        if (error) *error = L"图片翻译凭证格式不正确。";
        return false;
    }

    std::wstring plainText = std::wstring(CONFIG_VERSION) + appId + L"\n" + key;
    DATA_BLOB input{
        static_cast<DWORD>(plainText.size() * sizeof(wchar_t)),
        reinterpret_cast<BYTE*>(plainText.data())
    };
    DATA_BLOB output{};
    const BOOL protectOk = CryptProtectData(
        &input,
        L"WINDOWS助手 百度图片翻译设置",
        nullptr,
        nullptr,
        nullptr,
        CRYPTPROTECT_UI_FORBIDDEN,
        &output);
    if (!plainText.empty()) SecureZeroMemory(plainText.data(), plainText.size() * sizeof(wchar_t));

    if (!protectOk) {
        if (error) *error = L"Windows DPAPI 加密失败，错误码：" +
                            std::to_wstring(GetLastError());
        return false;
    }

    const std::wstring path = TranslatorConfigPath();
    const std::wstring tempPath = path + L".tmp";
    HANDLE file = CreateFileW(
        tempPath.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (output.pbData) {
            SecureZeroMemory(output.pbData, output.cbData);
            LocalFree(output.pbData);
        }
        if (error) *error = L"无法写入图片翻译设置文件，错误码：" +
                            std::to_wstring(GetLastError());
        return false;
    }

    DWORD written = 0;
    const bool writeOk = WriteFile(
        file, output.pbData, output.cbData, &written, nullptr) &&
        written == output.cbData;
    FlushFileBuffers(file);
    CloseHandle(file);
    if (output.pbData) {
        SecureZeroMemory(output.pbData, output.cbData);
        LocalFree(output.pbData);
    }

    if (!writeOk || !MoveFileExW(
            tempPath.c_str(), path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD code = GetLastError();
        DeleteFileW(tempPath.c_str());
        if (error) *error = L"保存图片翻译设置失败，错误码：" + std::to_wstring(code);
        return false;
    }
    return true;
}

void OpenTranslatorSettings(HWND owner) {
    if (g_settingsWindow && IsWindow(g_settingsWindow)) {
        ShowWindow(g_settingsWindow, SW_SHOW);
        SetForegroundWindow(g_settingsWindow);
        return;
    }

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = SettingsWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    wc.lpszClassName = SETTINGS_CLASS;
    RegisterClassExW(&wc);

    auto* state = new (std::nothrow) SettingsState();
    if (!state) return;

    RECT ownerRect{};
    if (owner && IsWindow(owner)) GetWindowRect(owner, &ownerRect);
    else SystemParametersInfoW(SPI_GETWORKAREA, 0, &ownerRect, 0);
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);

    constexpr int width = 444;
    constexpr int height = 310;
    int x = ownerRect.left + (ownerRect.right - ownerRect.left - width) / 2;
    int y = ownerRect.top + (ownerRect.bottom - ownerRect.top - height) / 2;
    x = std::clamp(x, static_cast<int>(work.left),
                   std::max(static_cast<int>(work.left), static_cast<int>(work.right) - width));
    y = std::clamp(y, static_cast<int>(work.top),
                   std::max(static_cast<int>(work.top), static_cast<int>(work.bottom) - height));

    g_settingsWindow = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_DLGMODALFRAME,
        SETTINGS_CLASS,
        L"百度图片翻译设置",
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        x, y, width, height,
        owner, nullptr, GetModuleHandleW(nullptr), state);
    if (!g_settingsWindow) {
        delete state;
        return;
    }

    ShowWindow(g_settingsWindow, SW_SHOW);
    UpdateWindow(g_settingsWindow);
    SetForegroundWindow(g_settingsWindow);
    SetFocus(GetDlgItem(g_settingsWindow, ID_APPID_EDIT));
}

namespace {
static bool DecodeBase64Image(const std::wstring& encoded, std::vector<BYTE>& bytes) {
    bytes.clear();
    std::string input = WideToUtf8(encoded);
    if (input.empty()) return false;
    const size_t comma = input.find(',');
    if (input.rfind("data:image/", 0) == 0 && comma != std::string::npos) input.erase(0, comma + 1);
    static const char* alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int val = 0, bits = -8;
    for (unsigned char c : input) {
        if (c == '=') break;
        const char* p = std::strchr(alphabet, c);
        if (!p) continue;
        val = (val << 6) + static_cast<int>(p - alphabet); bits += 6;
        if (bits >= 0) { bytes.push_back(static_cast<BYTE>((val >> bits) & 0xFF)); bits -= 8; }
    }
    return !bytes.empty();
}
static bool ExtractLastJsonString(const std::string& json, const std::string& key, std::wstring& value) {
    const std::string needle = "\"" + key + "\"";
    size_t pos = json.rfind(needle);
    if (pos == std::string::npos) return false;
    size_t colon = json.find(':', pos + needle.size());
    if (colon == std::string::npos) return false;
    size_t quote = json.find('"', colon + 1);
    return quote != std::string::npos && ParseJsonString(json, quote, value);
}
}

bool TranslateBaiduImage(const TranslatorConfig& config,
                         const std::vector<BYTE>& imageBytes,
                         const std::wstring& targetLanguage,
                         std::wstring& sourceText,
                         std::wstring& translatedText,
                         std::vector<BYTE>& translatedImage,
                         std::wstring& errorText) {
    sourceText.clear(); translatedText.clear(); translatedImage.clear(); errorText.clear();
    const std::string appId = WideToUtf8(Trim(config.imageAppId));
    const std::string key = WideToUtf8(Trim(config.imageKey));
    if (appId.empty() || key.empty()) { errorText = L"请先配置百度图片翻译 APP ID 和密钥。"; return false; }
    if (imageBytes.empty()) { errorText = L"待翻译图片为空。"; return false; }
    if (imageBytes.size() > 4 * 1024 * 1024) {
        errorText = L"图片翻译失败：\r\n图片大小须不超过 4MB，请压缩后重试。";
        return false;
    }

    auto checkBitmap = BitmapFromPng(imageBytes);
    if (!checkBitmap || checkBitmap->GetLastStatus() != Gdiplus::Ok) {
        errorText = L"图片翻译失败：\r\n图片格式无效或数据损坏。";
        return false;
    }

    const UINT imageW = checkBitmap->GetWidth();
    const UINT imageH = checkBitmap->GetHeight();
    const UINT minEdge = (std::min)(imageW, imageH);
    const UINT maxEdge = (std::max)(imageW, imageH);
    const double aspectRatio = static_cast<double>(maxEdge) / (std::max)(1u, minEdge);

    // 百度图片翻译 V1.0 的最大尺寸和长宽比仍需遵守；最短边不足 30px 时自动等比放大。
    if (imageW == 0 || imageH == 0 || maxEdge > 4096 || aspectRatio > 3.0) {
        errorText = L"图片翻译失败：\r\n最长边须≤4096px，长宽比须≤3:1。";
        return false;
    }

    // 仅在最短边小于 30px 时生成放大后的临时 PNG，不修改原图和界面中的原始图片。
    std::vector<BYTE> resizedImageBytes;
    const std::vector<BYTE>* uploadImageBytes = &imageBytes;
    if (minEdge < 30) {
        const double scale = 30.0 / static_cast<double>(minEdge);
        const UINT resizedW = (std::max)(30u,
            static_cast<UINT>(static_cast<double>(imageW) * scale + 0.5));
        const UINT resizedH = (std::max)(30u,
            static_cast<UINT>(static_cast<double>(imageH) * scale + 0.5));

        Gdiplus::Bitmap enlargedBitmap(resizedW, resizedH, PixelFormat32bppARGB);
        if (enlargedBitmap.GetLastStatus() != Gdiplus::Ok) {
            errorText = L"图片翻译失败：\r\n小图自动放大失败，请更换图片。";
            return false;
        }

        Gdiplus::Graphics graphics(&enlargedBitmap);
        graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        graphics.SetCompositingQuality(Gdiplus::CompositingQualityHighQuality);
        if (graphics.GetLastStatus() != Gdiplus::Ok ||
            graphics.DrawImage(checkBitmap.get(), 0, 0,
                static_cast<INT>(resizedW), static_cast<INT>(resizedH)) != Gdiplus::Ok ||
            !BitmapToPng(&enlargedBitmap, resizedImageBytes) || resizedImageBytes.empty()) {
            errorText = L"图片翻译失败：\r\n小图自动放大失败，请更换图片。";
            return false;
        }

        if (resizedImageBytes.size() > 4 * 1024 * 1024) {
            errorText = L"图片翻译失败：\r\n放大后超过 4MB，请压缩图片。";
            return false;
        }
        uploadImageBytes = &resizedImageBytes;
    }
    const std::vector<BYTE>& requestImageBytes = *uploadImageBytes;
    std::string salt;
    if (!MakeSalt(salt)) { errorText = L"生成图片翻译签名随机数失败。"; return false; }
    const std::string cuid = "APICUID";
    const std::string mac = "mac";
    const std::string imageMd5 = Md5Hex(std::string(reinterpret_cast<const char*>(requestImageBytes.data()), requestImageBytes.size()));
    const std::string sign = Md5Hex(appId + imageMd5 + salt + cuid + mac + key);
    if (imageMd5.empty() || sign.empty()) { errorText = L"百度图片翻译签名生成失败。"; return false; }
    std::string target = WideToUtf8(BaiduTargetLanguage(targetLanguage.empty() ? L"zh-Hans" : targetLanguage));
    if (target.empty()) target = "zh";

    const std::string boundary = "----LinuoBaiduImageV1_7MA4YWxkTrZu0gW";
    std::vector<BYTE> body;
    auto append = [&](const std::string& v) { body.insert(body.end(), v.begin(), v.end()); };
    auto field = [&](const char* name, const std::string& value) {
        append("--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + name + "\"\r\n\r\n");
        append(value); append("\r\n");
    };
    field("from", "auto"); field("to", target); field("appid", appId);
    field("salt", salt); field("cuid", cuid); field("mac", mac);
    field("version", "3"); field("sign", sign);
    // 请求整图译文回填；若服务端未返回 pasteImg，后续仍尝试提取文字译文。
    field("paste", "1");
    append("--" + boundary + "\r\nContent-Disposition: form-data; name=\"image\"; filename=\"source.png\"\r\nContent-Type: image/png\r\n\r\n");
    body.insert(body.end(), requestImageBytes.begin(), requestImageBytes.end());
    append("\r\n--" + boundary + "--\r\n");

    HINTERNET session = WinHttpOpen(L"WINDOWS助手/BaiduImageTranslatorV1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) { errorText = L"无法初始化 WinHTTP 网络组件。"; return false; }
    WinHttpSetTimeouts(session, 10000, 10000, 20000, 60000);
    HINTERNET connection = WinHttpConnect(session, L"fanyi-api.baidu.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET request = connection ? WinHttpOpenRequest(connection, L"POST", L"/api/trans/sdk/picture",
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
    bool ok = request != nullptr;
    const std::wstring headers = L"Content-Type: multipart/form-data; boundary=" + std::wstring(boundary.begin(), boundary.end()) + L"\r\n";
    if (ok) ok = WinHttpAddRequestHeaders(request, headers.c_str(), static_cast<DWORD>(-1L),
        WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE) != FALSE;
    if (ok) ok = WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, body.data(),
        static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0) != FALSE;
    if (ok) ok = WinHttpReceiveResponse(request, nullptr) != FALSE;
    DWORD status = 0, statusSize = sizeof(status);
    if (ok) ok = WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX) != FALSE;
    std::string response;
    if (ok) ok = ReadHttpBody(request, response);
    if (!ok) errorText = L"百度图片翻译网络请求失败，Windows 错误码：" + std::to_wstring(GetLastError());
    else if (status < 200 || status >= 300) {
        std::wstring code, message; ExtractJsonValueText(response, "error_code", code); ExtractJsonValueText(response, "error_msg", message);
        errorText = L"百度图片翻译 HTTP 状态码：" + std::to_wstring(status);
        if (!code.empty()) errorText += L"，错误代码：" + code;
        if (!message.empty()) errorText += L"，原因：" + message;
    } else {
        std::wstring code, message; ExtractJsonValueText(response, "error_code", code); ExtractJsonValueText(response, "error_msg", message);
        if (!code.empty() && code != L"0") {
            errorText = L"百度图片翻译失败（" + code + L"）";
            if (!message.empty()) errorText += L"：" + message;
        } else {
            // V1.0 响应可能同时包含摘要、分段 content 和整图 pasteImg。
            // 优先使用摘要；摘要缺失时从 content 的 src/dst 字段拼接文字结果。
            ExtractJsonValueText(response, "sumSrc", sourceText);
            ExtractJsonValueText(response, "sumDst", translatedText);

            if (sourceText.empty() || translatedText.empty()) {
                size_t scan = 0;
                std::wstring contentSource, contentTranslated;
                while ((scan = response.find("\"src\"", scan)) != std::string::npos) {
                    const size_t srcKey = scan;
                    std::wstring srcPart, dstPart;
                    const size_t srcColon = response.find(':', srcKey + 5);
                    if (srcColon == std::string::npos) break;
                    size_t srcQuote = response.find('\"', srcColon + 1);
                    if (srcQuote == std::string::npos || !ParseJsonString(response, srcQuote, srcPart)) break;
                    const size_t dstKey = response.find("\"dst\"", srcQuote + 1);
                    if (dstKey == std::string::npos) break;
                    const size_t dstColon = response.find(':', dstKey + 5);
                    if (dstColon == std::string::npos) break;
                    const size_t dstQuote = response.find('\"', dstColon + 1);
                    if (dstQuote == std::string::npos || !ParseJsonString(response, dstQuote, dstPart)) break;
                    if (!srcPart.empty()) { if (!contentSource.empty()) contentSource += L"\n"; contentSource += srcPart; }
                    if (!dstPart.empty()) { if (!contentTranslated.empty()) contentTranslated += L"\n"; contentTranslated += dstPart; }
                    scan = dstQuote + 1;
                }
                if (sourceText.empty()) sourceText = std::move(contentSource);
                if (translatedText.empty()) translatedText = std::move(contentTranslated);
            }

            std::wstring encoded;
            if (ExtractLastJsonString(response, "pasteImg", encoded))
                DecodeBase64Image(encoded, translatedImage);

            // 没有整图回填图不等于翻译失败：只要有有效译文，就允许以原图+右侧译文方式显示。
            if (translatedText.empty()) {
                errorText = L"百度接口返回成功状态，但没有找到有效译文或图片回填数据。请检查接口返回内容和服务权限。";
                if (!message.empty()) errorText += L" 百度信息：" + message;
            }
        }
    }
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    if (!body.empty()) SecureZeroMemory(body.data(), body.size());
    return errorText.empty() && (!translatedText.empty() || !translatedImage.empty());
}
