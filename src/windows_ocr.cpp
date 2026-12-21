// Build with Visual Studio 2022 x64 C++ tools + Windows 10/11 SDK, C++20.
// Direct in-process Windows.Media.Ocr call, following QuickClipboard 0.2.0 / qcocr.
// The API support contract still depends on Windows package-identity rules; runtime HRESULT is reported.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <unknwn.h>
#include "windows_ocr.h"
#include <appmodel.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <climits>
#include <limits>
#include <cwctype>
#include <string>
#include <utility>
#include <thread>

using namespace winrt;
using namespace Windows::Globalization;
using namespace Windows::Graphics::Imaging;
using namespace Windows::Media::Ocr;
using namespace Windows::Storage::Streams;

// C++/WinRT interop interface used to adjust bitmap contrast in-place.
struct __declspec(uuid("5B0D3235-4DBA-4D44-865E-8F1D0E4FD04D")) __declspec(novtable) IMemoryBufferByteAccess : ::IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetBuffer(BYTE** value, UINT32* capacity) = 0;
};

namespace {

static bool IsHan(wchar_t ch) noexcept {
    return (ch >= 0x3400 && ch <= 0x4DBF) ||
           (ch >= 0x4E00 && ch <= 0x9FFF) ||
           (ch >= 0xF900 && ch <= 0xFAFF) ||
           (ch >= 0x20000 && ch <= 0x2FA1F);
}

static bool IsCjkPunctuation(wchar_t ch) noexcept {
    return (ch >= 0x3000 && ch <= 0x303F) ||
           (ch >= 0xFE30 && ch <= 0xFE4F) ||
           (ch >= 0xFF01 && ch <= 0xFF0F) ||
           (ch >= 0xFF1A && ch <= 0xFF20) ||
           (ch >= 0xFF3B && ch <= 0xFF40) ||
           (ch >= 0xFF5B && ch <= 0xFF65);
}

static bool IsCjkOpening(wchar_t ch) noexcept {
    return ch == L'（' || ch == L'〔' || ch == L'［' || ch == L'｛' ||
           ch == L'〈' || ch == L'《' || ch == L'「' || ch == L'『' ||
           ch == L'【' || ch == L'〖' || ch == L'〘' || ch == L'〚';
}

static bool IsCjkClosing(wchar_t ch) noexcept {
    return ch == L'）' || ch == L'〕' || ch == L'］' || ch == L'｝' ||
           ch == L'〉' || ch == L'》' || ch == L'」' || ch == L'』' ||
           ch == L'】' || ch == L'〗' || ch == L'〙' || ch == L'〛' ||
           ch == L'，' || ch == L'。' || ch == L'、' || ch == L'；' ||
           ch == L'：' || ch == L'！' || ch == L'？' || ch == L'…';
}

static bool IsAsciiOpening(wchar_t ch) noexcept {
    return ch == L'(' || ch == L'[' || ch == L'{' || ch == L'"' || ch == L'\'';
}

static bool IsAsciiClosing(wchar_t ch) noexcept {
    return ch == L')' || ch == L']' || ch == L'}' || ch == L',' ||
           ch == L'.' || ch == L';' || ch == L':' || ch == L'!' ||
           ch == L'?' || ch == L'%' || ch == L'"' || ch == L'\'';
}

static bool RemoveSpaceBetween(wchar_t left, wchar_t right) noexcept {
    if (IsHan(left) && IsHan(right)) return true;
    if (IsHan(left) && (IsCjkPunctuation(right) || IsAsciiClosing(right))) return true;
    if (IsCjkOpening(left) && (IsHan(right) || IsCjkPunctuation(right))) return true;
    if ((IsCjkPunctuation(left) || IsCjkClosing(left)) &&
        (IsHan(right) || IsCjkPunctuation(right))) return true;
    if (IsAsciiOpening(left) && IsHan(right)) return true;
    return false;
}

// Windows OCR sometimes inserts spaces between each Chinese character.
// Remove only spaces that split CJK text; keep normal English and number spacing.
static std::wstring NormalizeOcrLine(const std::wstring& source) {
    std::wstring out;
    out.reserve(source.size());
    bool pendingSpace = false;

    for (wchar_t ch : source) {
        if (std::iswspace(static_cast<wint_t>(ch)) || ch == 0x3000) {
            pendingSpace = true;
            continue;
        }

        if (pendingSpace && !out.empty() && !RemoveSpaceBetween(out.back(), ch)) {
            if (out.back() != L' ') out.push_back(L' ');
        }
        out.push_back(ch);
        pendingSpace = false;
    }

    while (!out.empty() && out.back() == L' ') out.pop_back();
    return out;
}

static void BuildReadableResult(
    const OcrResult& result,
    uint32_t originalWidth,
    uint32_t originalHeight,
    uint32_t processedWidth,
    uint32_t processedHeight,
    WindowsOcrResult& output) {
    output.text.clear();
    output.lines.clear();
    output.imageWidth = originalWidth;
    output.imageHeight = originalHeight;

    const double scaleX = processedWidth ? static_cast<double>(originalWidth) / processedWidth : 1.0;
    const double scaleY = processedHeight ? static_cast<double>(originalHeight) / processedHeight : 1.0;
    const auto lines = result.Lines();
    for (uint32_t i = 0; i < lines.Size(); ++i) {
        const auto line = lines.GetAt(i);
        const std::wstring normalized = NormalizeOcrLine(std::wstring(line.Text().c_str()));
        if (normalized.empty()) continue;

        // OcrLine has no BoundingRect property in Windows.Media.Ocr.
        // Geometry belongs to OcrWord, so union each word rectangle to obtain
        // a line-sized hit area for the selectable text overlay.
        double left = (std::numeric_limits<double>::max)();
        double top = (std::numeric_limits<double>::max)();
        double right = (std::numeric_limits<double>::lowest)();
        double bottom = (std::numeric_limits<double>::lowest)();
        bool hasBounds = false;

        const auto words = line.Words();
        for (uint32_t wordIndex = 0; wordIndex < words.Size(); ++wordIndex) {
            const auto wordBounds = words.GetAt(wordIndex).BoundingRect();
            const double wordX = static_cast<double>(wordBounds.X);
            const double wordY = static_cast<double>(wordBounds.Y);
            const double wordWidth = static_cast<double>(wordBounds.Width);
            const double wordHeight = static_cast<double>(wordBounds.Height);
            if (wordWidth <= 0.0 || wordHeight <= 0.0) continue;

            left = (std::min)(left, wordX);
            top = (std::min)(top, wordY);
            right = (std::max)(right, wordX + wordWidth);
            bottom = (std::max)(bottom, wordY + wordHeight);
            hasBounds = true;
        }

        // Keep the complete plain-text result even if a rare OCR line has no
        // word geometry; only positioned overlay entries require valid bounds.
        if (hasBounds) {
            WindowsOcrLine item;
            item.text = normalized;
            item.x = static_cast<float>((std::max)(0.0, left * scaleX));
            item.y = static_cast<float>((std::max)(0.0, top * scaleY));
            item.width = static_cast<float>((std::max)(1.0, (right - left) * scaleX));
            item.height = static_cast<float>((std::max)(1.0, (bottom - top) * scaleY));
            output.lines.push_back(std::move(item));
        }

        if (!output.text.empty()) output.text += L"\r\n";
        output.text += normalized;
    }
}

static OcrEngine CreatePreferredEngine() {
    // Simplified Chinese is preferred for the default Chinese UI/workflow.
    // Traditional Chinese and the user's configured languages remain fallbacks.
    auto engine = OcrEngine::TryCreateFromLanguage(Language(L"zh-CN"));
    if (engine) return engine;

    engine = OcrEngine::TryCreateFromLanguage(Language(L"zh-TW"));
    if (engine) return engine;

    engine = OcrEngine::TryCreateFromUserProfileLanguages();
    if (engine) return engine;

    return OcrEngine::TryCreateFromLanguage(Language(L"en-US"));
}

static void EnhanceBitmapContrast(const SoftwareBitmap& bitmap) {
    if (bitmap.BitmapPixelFormat() != BitmapPixelFormat::Bgra8) return;

    auto buffer = bitmap.LockBuffer(BitmapBufferAccessMode::ReadWrite);
    auto reference = buffer.CreateReference();
    auto access = reference.as<IMemoryBufferByteAccess>();

    uint8_t* pixels = nullptr;
    uint32_t capacity = 0;
    check_hresult(access->GetBuffer(&pixels, &capacity));

    const auto plane = buffer.GetPlaneDescription(0);
    if (!pixels || plane.Stride <= 0 || plane.Width == 0 || plane.Height == 0) return;

    const uint64_t required = static_cast<uint64_t>(plane.StartIndex) +
        static_cast<uint64_t>(plane.Stride) * plane.Height;
    if (required > capacity) return;

    // Mild contrast boost preserves color while making small dark UI text clearer.
    constexpr double contrast = 1.12;
    for (uint32_t y = 0; y < plane.Height; ++y) {
        uint8_t* row = pixels + plane.StartIndex + static_cast<uint64_t>(y) * plane.Stride;
        for (uint32_t x = 0; x < plane.Width; ++x) {
            uint8_t* pixel = row + static_cast<uint64_t>(x) * 4;
            // Leave transparent/anti-aliased pixels untouched so premultiplied alpha stays valid.
            if (pixel[3] < 250) continue;
            for (int channel = 0; channel < 3; ++channel) {
                const double adjusted = (static_cast<double>(pixel[channel]) - 128.0) * contrast + 128.0;
                pixel[channel] = static_cast<uint8_t>(std::clamp(adjusted, 0.0, 255.0));
            }
        }
    }
}

static SoftwareBitmap DecodeForOcr(const BitmapDecoder& decoder) {
    const uint32_t width = decoder.PixelWidth();
    const uint32_t height = decoder.PixelHeight();
    if (width == 0 || height == 0) {
        throw winrt::hresult_invalid_argument(L"The source image has invalid dimensions.");
    }

    const uint32_t sourceMax = std::max(width, height);
    const uint32_t ocrMax = OcrEngine::MaxImageDimension();

    // Upscale smaller screenshots to improve recognition of compact toolbar text.
    // Larger originals are kept at native resolution, or reduced only when required
    // by the Windows OCR engine's documented maximum image dimension.
    double scale = sourceMax < 1800 ? 2.0 : 1.0;
    if (ocrMax > 0 && static_cast<double>(sourceMax) * scale > ocrMax) {
        scale = static_cast<double>(ocrMax) / static_cast<double>(sourceMax);
    }

    const uint32_t targetWidth = std::max<uint32_t>(1,
        static_cast<uint32_t>(std::lround(static_cast<double>(width) * scale)));
    const uint32_t targetHeight = std::max<uint32_t>(1,
        static_cast<uint32_t>(std::lround(static_cast<double>(height) * scale)));

    BitmapTransform transform;
    transform.ScaledWidth(targetWidth);
    transform.ScaledHeight(targetHeight);
    transform.InterpolationMode(BitmapInterpolationMode::Fant);

    auto bitmap = decoder.GetSoftwareBitmapAsync(
        BitmapPixelFormat::Bgra8,
        BitmapAlphaMode::Premultiplied,
        transform,
        ExifOrientationMode::RespectExifOrientation,
        ColorManagementMode::ColorManageToSRgb).get();

    EnhanceBitmapContrast(bitmap);
    return bitmap;
}

static HRESULT RecognizeOnWorker(
    const unsigned char* pngData,
    unsigned int pngSize,
    WindowsOcrResult& output) noexcept {
    bool apartmentInitialized = false;
    HRESULT hr = E_FAIL;

    try {
        // Use a dedicated MTA worker so the host Win32 UI thread's COM apartment
        // is never changed or blocked by WinRT apartment initialization.
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        apartmentInitialized = true;

        InMemoryRandomAccessStream stream;
        DataWriter writer(stream);
        writer.WriteBytes(array_view<const uint8_t>(pngData, pngData + pngSize));
        writer.StoreAsync().get();
        writer.DetachStream();
        stream.Seek(0);

        auto decoder = BitmapDecoder::CreateAsync(stream).get();
        output.imageWidth = decoder.PixelWidth();
        output.imageHeight = decoder.PixelHeight();
        auto engine = CreatePreferredEngine();
        if (!engine) {
            hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        } else {
            auto bitmap = DecodeForOcr(decoder);
            auto result = engine.RecognizeAsync(bitmap).get();
            BuildReadableResult(result, output.imageWidth, output.imageHeight,
                bitmap.PixelWidth(), bitmap.PixelHeight(), output);
            hr = S_OK;
        }
    } catch (const winrt::hresult_error& e) {
        hr = e.code().value;
    } catch (...) {
        hr = E_FAIL;
    }

    if (apartmentInitialized) {
        winrt::uninit_apartment();
    }
    return hr;
}

} // namespace

WindowsOcrResult RecognizeWindowsOcrPng(const std::vector<BYTE>& pngData) {
    WindowsOcrResult output;
    if (pngData.empty()) {
        output.error = L"当前图片数据为空，无法识别。";
        return output;
    }
    if (pngData.size() > static_cast<size_t>(UINT_MAX)) {
        output.error = L"图片数据过大，超出 Windows OCR 单次处理范围。";
        return output;
    }

    HRESULT hr = E_FAIL;
    try {
        // Keep blocking WinRT work away from the host UI thread.
        std::thread worker([&]() {
            hr = RecognizeOnWorker(
                pngData.data(),
                static_cast<unsigned int>(pngData.size()),
                output);
        });
        worker.join();
    } catch (...) {
        output.error = L"创建 Windows OCR 工作线程失败。";
        return output;
    }

    if (FAILED(hr)) {
        wchar_t code[32]{};
        std::swprintf(code, sizeof(code) / sizeof(code[0]), L"0x%08X",
                      static_cast<unsigned int>(hr));

        UINT32 packageNameLength = 0;
        const LONG packageResult = GetCurrentPackageFullName(&packageNameLength, nullptr);
        const bool hasPackageIdentity =
            packageResult == ERROR_INSUFFICIENT_BUFFER || packageResult == ERROR_SUCCESS;

        output.error = L"Windows 系统内置 OCR 调用失败，HRESULT：";
        output.error += code;
        output.error += L"。";
        if (!hasPackageIdentity) {
            output.error += L"\n\n当前程序以普通桌面 EXE 运行，没有 MSIX Package Identity。";
            output.error += L"微软文档将 Windows.Media.Ocr 标注为需要 Package Identity 的 API；";
            output.error += L"当前系统可能拒绝该调用。";
        }
        output.error += L"\n\n请确认 Windows 已安装对应语言的 OCR 可选组件，并在 Windows 10/11 x64 上重试。";
        return output;
    }

    if (output.text.empty()) {
        output.error = L"没有识别到印刷文字。请确认图片清晰，并检查 Windows 是否已安装对应语言的 OCR 组件。";
    } else {
        output.engineName = L"Windows 系统 OCR（本机识别）";
    }
    return output;
}
