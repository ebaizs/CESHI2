#pragma once
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <cstring>
#include <cwctype>
#include <cwchar>
#include <objbase.h>
struct sqlite3;
#include <gdiplus.h>
#include <string>
#include <vector>
#include <set>
#include <memory>
#include <atomic>
#include <cstdint>

struct Record {
    int64_t id = 0;
    std::wstring kind;
    std::wstring content;
    std::vector<BYTE> image;
    std::wstring created;
    bool favorite = false;
};

struct TranslationRecord {
    int64_t id = 0;
    std::wstring source;
    std::wstring translated;
    std::wstring target;
    std::wstring created;
};

std::string WideToUtf8(const std::wstring& s);
std::wstring Utf8ToWide(const std::string& s);
std::wstring LocalAppDataPath();
std::unique_ptr<Gdiplus::Bitmap> BitmapFromPng(const std::vector<BYTE>& data);
bool BitmapToPng(Gdiplus::Bitmap* bitmap, std::vector<BYTE>& out);
bool BitmapToJpeg(Gdiplus::Bitmap* bitmap, std::vector<BYTE>& out, ULONG quality = 90);

class Store {
public:
    Store();
    ~Store();
    bool Open();
    bool Add(const std::wstring& kind, const std::wstring& text, const std::vector<BYTE>& image);
    bool AddFile(const std::wstring& filename, const std::vector<BYTE>& bytes);
    bool AddImportedImage(const std::wstring& filename, const std::vector<BYTE>& bytes);
    std::vector<Record> List(const std::wstring& kind, const std::wstring& query = L"");
    bool Get(int64_t id, Record& out);
    bool Delete(int64_t id);
    bool ToggleFavorite(int64_t id);
    bool UpdateText(int64_t id, const std::wstring& text);
    bool UpdateImage(int64_t id, const std::vector<BYTE>& image);
    int Count(const std::wstring& kind);
    int DeleteKind(const std::wstring& kind);
    bool DeleteMany(const std::vector<int64_t>& ids);
    bool AddTranslationHistory(const std::wstring& source, const std::wstring& translated, const std::wstring& target);
    bool FindTranslationHistory(const std::wstring& source, const std::wstring& target, std::wstring& translated);
    std::vector<TranslationRecord> ListTranslationHistory(int limit = 100);
private:
    sqlite3* db_ = nullptr;
};
