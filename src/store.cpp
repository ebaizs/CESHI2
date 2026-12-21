#include "common.h"
#include "classify.h"
#include <sqlite3.h>
#include <shlobj.h>
#include <filesystem>
#include <algorithm>

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n, nullptr, nullptr);
    return out;
}
std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n);
    return out;
}
std::wstring LocalAppDataPath() {
    PWSTR p = nullptr;
    std::wstring result;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p)) && p) {
        result = p; CoTaskMemFree(p);
    } else {
        wchar_t buf[MAX_PATH]{}; GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH); result = buf;
    }
    return result;
}

static std::wstring DbPath() {
    std::wstring dir = LocalAppDataPath() + L"\\LinuoClipboard";
    std::filesystem::create_directories(dir);
    return dir + L"\\clipboard.db";
}
Store::Store() { Open(); }
Store::~Store() { if (db_) sqlite3_close(db_); }
bool Store::Open() {
    if (db_) return true;
    std::string path = WideToUtf8(DbPath());
    if (sqlite3_open(path.c_str(), &db_) != SQLITE_OK) return false;
    const char* sql = "CREATE TABLE IF NOT EXISTS records("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, kind TEXT, content TEXT, image BLOB,"
        "created TEXT, favorite INTEGER DEFAULT 0);";
    const char* translationSql = "CREATE TABLE IF NOT EXISTS translations("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, source TEXT NOT NULL, translated TEXT NOT NULL,"
        "target TEXT NOT NULL DEFAULT 'zh-Hans', created TEXT NOT NULL DEFAULT (datetime('now','localtime')));";
    char* err = nullptr;
    if (sqlite3_exec(db_, sql, nullptr, nullptr, &err) != SQLITE_OK) { if(err) sqlite3_free(err); return false; }
    if (sqlite3_exec(db_, translationSql, nullptr, nullptr, &err) != SQLITE_OK) { if(err) sqlite3_free(err); return false; }
    // 一次性数据迁移：V1.1 的截图与普通图片都存为 image，借助 content 标签区分。
    int version = 0;
    {
        sqlite3_stmt* v = nullptr;
        if (sqlite3_prepare_v2(db_, "PRAGMA user_version;", -1, &v, nullptr) == SQLITE_OK) {
            if (sqlite3_step(v) == SQLITE_ROW) version = sqlite3_column_int(v, 0);
            sqlite3_finalize(v);
        }
    }
    if (version < 2) {
        // V1.1 将截图和普通图片都保存为 kind=image，使用内容标签区分。
        // 兼容旧参考版本可能已经统一迁移成 screenshot 的数据库：按标签恢复普通图片分类。
        sqlite3_exec(db_,
            "UPDATE records SET kind=CASE "
            "WHEN COALESCE(content,'')='截屏记录' OR COALESCE(content,'') LIKE '截图%' THEN 'screenshot' "
            "ELSE 'image' END "
            "WHERE kind IN ('image','screenshot');", nullptr, nullptr, nullptr);
        sqlite3_exec(db_, "PRAGMA user_version=2;", nullptr, nullptr, nullptr);
    }
    return true;
}
bool Store::Add(const std::wstring& kind, const std::wstring& text, const std::vector<BYTE>& image) {
    if (!Open()) return false;
    bool textLike = IsTextLikeKind(kind);
    
    if (textLike && text.find_first_not_of(L" \t\r\n") == std::wstring::npos) return false;
    sqlite3_stmt* st = nullptr;
    // Text records are unique by exact content: remove older duplicate(s) first.
    if (textLike) {
        sqlite3_stmt* dup = nullptr;
        const char* del = "DELETE FROM records WHERE kind=? AND content=?;";
        std::string key = WideToUtf8(kind);
        if (sqlite3_prepare_v2(db_, del, -1, &dup, nullptr) == SQLITE_OK) {
            std::string value = WideToUtf8(text);
            sqlite3_bind_text(dup, 1, key.c_str(), (int)key.size(), SQLITE_TRANSIENT);
            sqlite3_bind_text(dup, 2, value.c_str(), (int)value.size(), SQLITE_TRANSIENT);
            sqlite3_step(dup);
            sqlite3_finalize(dup);
        }
    }
    const char* sql = "INSERT INTO records(kind,content,image,created) VALUES(?,?,?,datetime('now','localtime'));";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    std::string k = WideToUtf8(kind), t = WideToUtf8(text);
    sqlite3_bind_text(st, 1, k.c_str(), (int)k.size(), SQLITE_TRANSIENT);
    if (!text.empty()) sqlite3_bind_text(st, 2, t.c_str(), (int)t.size(), SQLITE_TRANSIENT); else sqlite3_bind_null(st, 2);
    if (!image.empty()) sqlite3_bind_blob(st, 3, image.data(), (int)image.size(), SQLITE_TRANSIENT); else sqlite3_bind_null(st, 3);
    bool ok = sqlite3_step(st) == SQLITE_DONE; sqlite3_finalize(st);
    if (ok) sqlite3_exec(db_, "DELETE FROM records WHERE id NOT IN (SELECT id FROM records ORDER BY favorite DESC,id DESC LIMIT 100);", nullptr, nullptr, nullptr);
    return ok;
}


bool Store::AddImportedImage(const std::wstring& filename, const std::vector<BYTE>& bytes) {
    if (filename.empty() || bytes.empty() || !Open()) return false;
    sqlite3_stmt* d = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM records WHERE kind='image' AND content=? COLLATE NOCASE;", -1, &d, nullptr) == SQLITE_OK) {
        std::string n = WideToUtf8(filename);
        sqlite3_bind_text(d, 1, n.c_str(), (int)n.size(), SQLITE_TRANSIENT);
        sqlite3_step(d); sqlite3_finalize(d);
    }
    return Add(L"image", filename, bytes);
}

bool Store::AddFile(const std::wstring& filename, const std::vector<BYTE>& bytes) {
    if (filename.empty() || bytes.empty() || !Open()) return false;
    sqlite3_stmt* d = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM records WHERE kind='file' AND content=? COLLATE NOCASE;", -1, &d, nullptr) == SQLITE_OK) {
        std::string n = WideToUtf8(filename);
        sqlite3_bind_text(d, 1, n.c_str(), (int)n.size(), SQLITE_TRANSIENT);
        sqlite3_step(d); sqlite3_finalize(d);
    }
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "INSERT INTO records(kind,content,image,created) VALUES('file',?,?,datetime('now','localtime'));", -1, &st, nullptr) != SQLITE_OK) return false;
    std::string n = WideToUtf8(filename);
    sqlite3_bind_text(st, 1, n.c_str(), (int)n.size(), SQLITE_TRANSIENT);
    sqlite3_bind_blob(st, 2, bytes.data(), (int)bytes.size(), SQLITE_TRANSIENT);
    bool ok = sqlite3_step(st) == SQLITE_DONE; sqlite3_finalize(st);
    if (ok) sqlite3_exec(db_, "DELETE FROM records WHERE id NOT IN (SELECT id FROM records ORDER BY favorite DESC,id DESC LIMIT 100);", nullptr, nullptr, nullptr);
    return ok;
}

static Record ReadRecord(sqlite3_stmt* st) {
    Record r;
    r.id = sqlite3_column_int64(st, 0);
    const unsigned char* k = sqlite3_column_text(st, 1); if(k) r.kind = Utf8ToWide((const char*)k);
    const unsigned char* t = sqlite3_column_text(st, 2); if(t) r.content = Utf8ToWide((const char*)t);
    const void* b = sqlite3_column_blob(st, 3); int n = sqlite3_column_bytes(st, 3); if(b && n>0) r.image.assign((const BYTE*)b, (const BYTE*)b+n);
    const unsigned char* c = sqlite3_column_text(st, 4); if(c) r.created = Utf8ToWide((const char*)c);
    r.favorite = sqlite3_column_int(st, 5) != 0;
    return r;
}
std::vector<Record> Store::List(const std::wstring& kind, const std::wstring& query) {
    std::vector<Record> out; if (!Open()) return out;
    std::string sql = "SELECT id,kind,content,image,created,favorite FROM records WHERE 1=1";
    if (kind != L"all") sql += " AND kind=?";
    if (!query.empty()) sql += " AND content LIKE ?";
    sql += " ORDER BY favorite DESC,id DESC;";
    sqlite3_stmt* st = nullptr; if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return out;
    int i=1; if(kind != L"all") { auto k=WideToUtf8(kind); sqlite3_bind_text(st,i++,k.c_str(),-1,SQLITE_TRANSIENT); }
    if(!query.empty()) { auto q=WideToUtf8(L"%"+query+L"%"); sqlite3_bind_text(st,i++,q.c_str(),-1,SQLITE_TRANSIENT); }
    while(sqlite3_step(st)==SQLITE_ROW) out.push_back(ReadRecord(st)); sqlite3_finalize(st); return out;
}
bool Store::Get(int64_t id, Record& out) {
    if(!Open()) return false; sqlite3_stmt* st=nullptr;
    if(sqlite3_prepare_v2(db_,"SELECT id,kind,content,image,created,favorite FROM records WHERE id=?",-1,&st,nullptr)!=SQLITE_OK) return false;
    sqlite3_bind_int64(st,1,id); bool ok=sqlite3_step(st)==SQLITE_ROW; if(ok) out=ReadRecord(st); sqlite3_finalize(st); return ok;
}
bool Store::Delete(int64_t id) { if(!Open()) return false; sqlite3_stmt* s=nullptr; sqlite3_prepare_v2(db_,"DELETE FROM records WHERE id=?",-1,&s,nullptr); sqlite3_bind_int64(s,1,id); bool ok=sqlite3_step(s)==SQLITE_DONE; sqlite3_finalize(s); return ok; }
bool Store::ToggleFavorite(int64_t id) { if(!Open()) return false; sqlite3_stmt* s=nullptr; sqlite3_prepare_v2(db_,"UPDATE records SET favorite=1-favorite WHERE id=?",-1,&s,nullptr); sqlite3_bind_int64(s,1,id); bool ok=sqlite3_step(s)==SQLITE_DONE; sqlite3_finalize(s); return ok; }
bool Store::UpdateText(int64_t id, const std::wstring& text) { if(!Open()) return false; sqlite3_stmt* s=nullptr; sqlite3_prepare_v2(db_,"UPDATE records SET content=? WHERE id=?",-1,&s,nullptr); auto t=WideToUtf8(text); sqlite3_bind_text(s,1,t.c_str(),(int)t.size(),SQLITE_TRANSIENT); sqlite3_bind_int64(s,2,id); bool ok=sqlite3_step(s)==SQLITE_DONE; sqlite3_finalize(s); return ok; }
bool Store::UpdateImage(int64_t id, const std::vector<BYTE>& image) { if(!Open()||image.empty()) return false; sqlite3_stmt* s=nullptr; if(sqlite3_prepare_v2(db_,"UPDATE records SET image=? WHERE id=? AND kind IN ('image','screenshot')",-1,&s,nullptr)!=SQLITE_OK) return false; sqlite3_bind_blob(s,1,image.data(),(int)image.size(),SQLITE_TRANSIENT); sqlite3_bind_int64(s,2,id); bool ok=sqlite3_step(s)==SQLITE_DONE && sqlite3_changes(db_)>0; sqlite3_finalize(s); return ok; }
int Store::Count(const std::wstring& kind) { if(!Open()) return 0; sqlite3_stmt*s=nullptr; std::string sql="SELECT COUNT(*) FROM records WHERE kind=?"; sqlite3_prepare_v2(db_,sql.c_str(),-1,&s,nullptr); auto k=WideToUtf8(kind); sqlite3_bind_text(s,1,k.c_str(),-1,SQLITE_TRANSIENT); int c=sqlite3_step(s)==SQLITE_ROW?sqlite3_column_int(s,0):0; sqlite3_finalize(s); return c; }
int Store::DeleteKind(const std::wstring& kind) { if(!Open()) return 0; sqlite3_stmt*s=nullptr; sqlite3_prepare_v2(db_,"DELETE FROM records WHERE kind=?",-1,&s,nullptr); auto k=WideToUtf8(kind); sqlite3_bind_text(s,1,k.c_str(),-1,SQLITE_TRANSIENT); sqlite3_step(s); int n=sqlite3_changes(db_); sqlite3_finalize(s); return n; }
bool Store::DeleteMany(const std::vector<int64_t>& ids) { if(!Open()) return false; sqlite3_exec(db_,"BEGIN",nullptr,nullptr,nullptr); sqlite3_stmt*s=nullptr; sqlite3_prepare_v2(db_,"DELETE FROM records WHERE id=?",-1,&s,nullptr); for(auto id:ids){sqlite3_bind_int64(s,1,id);sqlite3_step(s);sqlite3_reset(s);sqlite3_clear_bindings(s);} sqlite3_finalize(s); return sqlite3_exec(db_,"COMMIT",nullptr,nullptr,nullptr)==SQLITE_OK; }

static bool GetEncoder(const wchar_t* mime, CLSID* clsid) {
    UINT n=0, bytes=0; Gdiplus::GetImageEncodersSize(&n,&bytes); if(!bytes) return false;
    std::vector<BYTE> buf(bytes); auto* info=reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data()); Gdiplus::GetImageEncoders(n,bytes,info);
    for(UINT i=0;i<n;i++) if(wcscmp(info[i].MimeType,mime)==0){*clsid=info[i].Clsid;return true;} return false;
}
std::unique_ptr<Gdiplus::Bitmap> BitmapFromPng(const std::vector<BYTE>& data) {
    if(data.empty()) return nullptr;
    HGLOBAL h=GlobalAlloc(GMEM_MOVEABLE,data.size()); if(!h) return nullptr;
    void* p=GlobalLock(h); memcpy(p,data.data(),data.size()); GlobalUnlock(h);
    IStream* stream=nullptr; if(CreateStreamOnHGlobal(h,TRUE,&stream)!=S_OK){GlobalFree(h);return nullptr;}
    auto* src=Gdiplus::Bitmap::FromStream(stream,FALSE); std::unique_ptr<Gdiplus::Bitmap> out;
    if(src && src->GetLastStatus()==Gdiplus::Ok){ auto* clone=src->Clone(0,0,src->GetWidth(),src->GetHeight(),PixelFormat32bppARGB); if(clone) out.reset(clone); }
    delete src; stream->Release(); return out;
}
bool BitmapToPng(Gdiplus::Bitmap* bitmap, std::vector<BYTE>& out) {
    if(!bitmap) return false; CLSID enc{}; if(!GetEncoder(L"image/png",&enc)) return false;
    IStream* s=nullptr; if(CreateStreamOnHGlobal(nullptr,TRUE,&s)!=S_OK) return false;
    if(bitmap->Save(s,&enc,nullptr)!=Gdiplus::Ok){s->Release();return false;}
    STATSTG stat{}; s->Stat(&stat,STATFLAG_NONAME); LARGE_INTEGER zero{}; s->Seek(zero,STREAM_SEEK_SET,nullptr);
    ULONG size=(ULONG)stat.cbSize.QuadPart; out.resize(size); ULONG read=0; s->Read(out.data(),size,&read); s->Release(); out.resize(read); return read>0;
}

bool BitmapToJpeg(Gdiplus::Bitmap* bitmap, std::vector<BYTE>& out, ULONG quality) {
    if (!bitmap) return false;
    CLSID enc{}; if (!GetEncoder(L"image/jpeg", &enc)) return false;
    IStream* stream = nullptr; if (CreateStreamOnHGlobal(nullptr, TRUE, &stream) != S_OK) return false;
    Gdiplus::EncoderParameters ep{};
    ep.Count = 1;
    ep.Parameter[0].Guid = Gdiplus::EncoderQuality;
    ep.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
    ep.Parameter[0].NumberOfValues = 1;
    ep.Parameter[0].Value = &quality;
    if (bitmap->Save(stream, &enc, &ep) != Gdiplus::Ok) { stream->Release(); return false; }
    STATSTG stat{}; stream->Stat(&stat, STATFLAG_NONAME);
    LARGE_INTEGER zero{}; stream->Seek(zero, STREAM_SEEK_SET, nullptr);
    ULONG size = (ULONG)stat.cbSize.QuadPart; out.resize(size);
    ULONG got = 0; stream->Read(out.data(), size, &got); stream->Release();
    out.resize(got); return got > 0;
}


bool Store::AddTranslationHistory(const std::wstring& source, const std::wstring& translated, const std::wstring& target) {
    if (source.empty() || translated.empty() || !Open()) return false;
    sqlite3_stmt* st = nullptr;
    const char* sql = "INSERT INTO translations(source,translated,target,created) VALUES(?,?,?,datetime('now','localtime'));";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    const std::string sourceUtf8 = WideToUtf8(source);
    const std::string translatedUtf8 = WideToUtf8(translated);
    const std::string targetUtf8 = WideToUtf8(target.empty() ? L"zh-Hans" : target);
    sqlite3_bind_text(st, 1, sourceUtf8.c_str(), static_cast<int>(sourceUtf8.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, translatedUtf8.c_str(), static_cast<int>(translatedUtf8.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, targetUtf8.c_str(), static_cast<int>(targetUtf8.size()), SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (ok) sqlite3_exec(db_, "DELETE FROM translations WHERE id NOT IN (SELECT id FROM translations ORDER BY id DESC LIMIT 300);", nullptr, nullptr, nullptr);
    return ok;
}

bool Store::FindTranslationHistory(const std::wstring& source, const std::wstring& target, std::wstring& translated) {
    translated.clear();
    if (!Open()) return false;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT translated FROM translations WHERE source=? AND target=? ORDER BY id DESC LIMIT 1;", -1, &st, nullptr) != SQLITE_OK) return false;
    const std::string sourceUtf8 = WideToUtf8(source);
    const std::string targetUtf8 = WideToUtf8(target.empty() ? L"zh-Hans" : target);
    sqlite3_bind_text(st, 1, sourceUtf8.c_str(), static_cast<int>(sourceUtf8.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, targetUtf8.c_str(), static_cast<int>(targetUtf8.size()), SQLITE_TRANSIENT);
    const bool found = sqlite3_step(st) == SQLITE_ROW;
    if (found) {
        const unsigned char* value = sqlite3_column_text(st, 0);
        if (value) translated = Utf8ToWide(reinterpret_cast<const char*>(value));
    }
    sqlite3_finalize(st);
    return found && !translated.empty();
}

std::vector<TranslationRecord> Store::ListTranslationHistory(int limit) {
    std::vector<TranslationRecord> out;
    if (!Open()) return out;
    limit = std::clamp(limit, 1, 300);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT id,source,translated,target,created FROM translations ORDER BY id DESC LIMIT ?;", -1, &st, nullptr) != SQLITE_OK) return out;
    sqlite3_bind_int(st, 1, limit);
    while (sqlite3_step(st) == SQLITE_ROW) {
        TranslationRecord item;
        item.id = sqlite3_column_int64(st, 0);
        const unsigned char* source = sqlite3_column_text(st, 1);
        const unsigned char* translated = sqlite3_column_text(st, 2);
        const unsigned char* target = sqlite3_column_text(st, 3);
        const unsigned char* created = sqlite3_column_text(st, 4);
        if (source) item.source = Utf8ToWide(reinterpret_cast<const char*>(source));
        if (translated) item.translated = Utf8ToWide(reinterpret_cast<const char*>(translated));
        if (target) item.target = Utf8ToWide(reinterpret_cast<const char*>(target));
        if (created) item.created = Utf8ToWide(reinterpret_cast<const char*>(created));
        out.push_back(std::move(item));
    }
    sqlite3_finalize(st);
    return out;
}
