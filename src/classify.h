#pragma once
#include <string>
#include <vector>
#include <cwctype>
#include <algorithm>

// ---------------------------------------------------------------------------
// 记录分类：把剪贴板文本自动归入 文本 / 网址 / 命令 / 代码 四类之一。
// 只做轻量启发式判断，判断不准时一律回落到“文本”，不会丢内容。
// ---------------------------------------------------------------------------

inline bool IsImageRecordKind(const std::wstring& k) {
    return k == L"screenshot" || k == L"image";
}
inline bool IsTextLikeKind(const std::wstring& k) {
    return k == L"text" || k == L"url" || k == L"command" || k == L"code";
}
inline std::wstring KindLabel(const std::wstring& k) {
    if (k == L"screenshot") return L"截图";
    if (k == L"image")      return L"图片";
    if (k == L"url")        return L"网址";
    if (k == L"command")    return L"命令";
    if (k == L"code")       return L"代码";
    if (k == L"file")       return L"文件";
    return L"文本";
}

inline std::wstring TrimWS(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) a++;
    while (b > a && iswspace(s[b - 1])) b--;
    return s.substr(a, b - a);
}

inline bool HasCJK(const std::wstring& s) {
    for (wchar_t c : s) {
        if (c >= 0x2E80 && c <= 0x9FFF) return true;
        if (c >= 0xF900 && c <= 0xFAFF) return true;
    }
    return false;
}

inline bool HasSpace(const std::wstring& s) {
    for (wchar_t c : s) if (iswspace(c)) return true;
    return false;
}

inline bool LooksLikeUrl(const std::wstring& raw) {
    std::wstring t = TrimWS(raw);
    if (t.size() < 6 || t.size() > 3000) return false;
    if (HasSpace(t) || HasCJK(t)) return false;
    if (t.find(L'\n') != std::wstring::npos) return false;

    // 明确的协议前缀
    const wchar_t* schemes[] = { L"http://", L"https://", L"ftp://", L"ftps://",
                                 L"file://", L"mailto:", L"www.", L"magnet:?",
                                 L"ed2k://", L"steam://", L"tencent://" };
    for (auto s : schemes) {
        if (t.size() > wcslen(s)) {
            std::wstring head = t.substr(0, wcslen(s));
            std::transform(head.begin(), head.end(), head.begin(), towlower);
            if (head == s) return true;
        }
    }

    // 形如 xxx://yyy 的自定义协议
    size_t schemeEnd = t.find(L"://");
    if (schemeEnd != std::wstring::npos && schemeEnd > 0 && schemeEnd < 32) {
        bool ok = true;
        for (size_t i = 0; i < schemeEnd; i++) {
            wchar_t c = t[i];
            if (!(iswalnum(c) || c == L'+' || c == L'-' || c == L'.')) { ok = false; break; }
        }
        if (ok) return true;
    }

    // 裸域名：a.com / www.a.com/b?id=1
    if (t.find(L'/') != std::wstring::npos || t.find(L'.') != std::wstring::npos) {
        size_t slash = t.find(L'/');
        std::wstring host = slash == std::wstring::npos ? t : t.substr(0, slash);
        int dots = 0, bad = 0;
        for (wchar_t c : host) {
            if (c == L'.') dots++;
            else if (!(iswalnum(c) || c == L'-' || c == L'_' ||
                       (c >= 0x4E00 && c <= 0x9FFF))) bad++;
        }
        if (dots >= 1 && bad == 0 && host.size() >= 5 && host.size() <= 120) {
            // 排除 “1.5”“v1.2.3” 这类版本号
            bool allDigitParts = true;
            size_t start = 0;
            for (size_t i = 0; i <= host.size(); i++) {
                if (i == host.size() || host[i] == L'.') {
                    if (i > start) {
                        for (size_t j = start; j < i; j++) if (!iswdigit(host[j])) { allDigitParts = false; break; }
                    } else allDigitParts = false;
                    start = i + 1;
                }
            }
            if (!allDigitParts) return true;
        }
    }
    return false;
}

inline bool LooksLikeCode(const std::wstring& raw) {
    std::wstring t = raw;
    if (t.size() < 2) return false;

    struct Marker { const wchar_t* text; int weight; };
    static const Marker markers[] = {
        { L"#include", 4 }, { L"fn ", 3 }, { L"def ", 3 }, { L"class ", 3 },
        { L"function ", 3 }, { L"=>", 3 }, { L"->", 2 }, { L"</", 3 },
        { L"<?php", 4 }, { L"public ", 2 }, { L"private ", 2 }, { L"protected ", 2 },
        { L"void ", 2 }, { L"const ", 2 }, { L"let ", 2 }, { L"var ", 2 },
        { L"import ", 2 }, { L"from ", 2 }, { L"package ", 2 }, { L"SELECT ", 3 },
        { L"INSERT ", 3 }, { L"UPDATE ", 2 }, { L"CREATE TABLE", 3 },
        { L"console.log", 3 }, { L"printf(", 2 }, { L"std::", 3 }, { L"return ", 2 },
        { L"};", 3 }, { L"});", 3 }, { L"()", 2 }, { L"==", 1 }, { L"!=", 1 },
        { L"&&", 1 }, { L"||", 1 }, { L"::", 2 }, { L"</", 3 }, { L"#!/", 4 },
        { L"#!", 2 }, { L"@Override", 3 }, { L"async ", 2 }, { L"await ", 2 }
    };

    int score = 0;
    for (auto& m : markers) {
        if (t.find(m.text) != std::wstring::npos) score += m.weight;
    }
    if (t.find(L'{') != std::wstring::npos && t.find(L'}') != std::wstring::npos) score += 2;
    if (t.find(L';') != std::wstring::npos) score += 1;

    // 多行 + 行首缩进，通常是代码块
    int lines = 0, indented = 0;
    size_t pos = 0;
    while (pos <= t.size()) {
        size_t nl = t.find(L'\n', pos);
        std::wstring line = t.substr(pos, (nl == std::wstring::npos ? t.size() : nl) - pos);
        if (!line.empty()) {
            lines++;
            if (line.size() > 1 && (line[0] == L' ' || line[0] == L'\t')) indented++;
        }
        if (nl == std::wstring::npos) break;
        pos = nl + 1;
    }
    if (lines >= 3 && indented >= 2) score += 3;

    return score >= 4;
}

inline bool LooksLikeCommand(const std::wstring& raw) {
    std::wstring t = TrimWS(raw);
    if (t.empty() || t.size() > 4000) return false;

    // 终端提示符
    if (t.size() > 2 && (t[0] == L'$' || t[0] == L'>' || t[0] == L'%') && (t[1] == L' ' || t[1] == L'\t'))
        return true;
    if (t.size() > 4 && t.compare(0, 4, L"PS> ") == 0) return true;

    // 取第一行第一条命令的第一个词
    std::wstring firstLine = t;
    size_t nl = firstLine.find(L'\n');
    if (nl != std::wstring::npos) firstLine = firstLine.substr(0, nl);
    firstLine = TrimWS(firstLine);

    static const wchar_t* tokens[] = {
        L"cd", L"ls", L"dir", L"pwd", L"sudo", L"su", L"apt", L"apt-get", L"yum", L"dnf",
        L"brew", L"pacman", L"npm", L"npx", L"yarn", L"pnpm", L"node", L"python", L"python3",
        L"pip", L"pip3", L"conda", L"git", L"svn", L"docker", L"docker-compose", L"kubectl",
        L"curl", L"wget", L"ssh", L"scp", L"rsync", L"ping", L"ipconfig", L"ifconfig",
        L"netsh", L"netstat", L"systemctl", L"service", L"chmod", L"chown", L"mkdir", L"rmdir",
        L"rm", L"cp", L"mv", L"touch", L"cat", L"less", L"more", L"head", L"tail", L"grep",
        L"find", L"tar", L"zip", L"unzip", L"gzip", L"7z", L"kill", L"killall", L"ps", L"top",
        L"export", L"source", L"alias", L"echo", L"set", L"setx", L"where", L"which", L"taskkill",
        L"tasklist", L"reg", L"sc", L"shutdown", L"start", L"explorer", L"powershell",
        L"pwsh", L"cmd", L"bash", L"sh", L"zsh", L"ffmpeg", L"vlc", L"adb", L"java", L"javac",
        L"go", L"cargo", L"dotnet", L"mvn", L"gradle", L"make", L"cmake", L"gcc", L"g++",
        L"clang", L"clang++", L"cmake", L"ninja", L"vagrant", L"terraform", L"ansible",
        L"heroku", L"firebase", L"vercel", L"netlify", L"aws", L"gcloud", L"az", L"gh",
        L"winget", L"choco", L"scoop", L"nvm", L"n", L"corepack", L"tsc", L"vite", L"webpack",
        L"eslint", L"prettier", L"jest", L"pytest", L"mocha", L"./", L".\\"
    };

    std::wstring first = firstLine;
    size_t sp = first.find_first_of(L" \t");
    if (sp != std::wstring::npos) first = first.substr(0, sp);
    for (auto tok : tokens) {
        if (first == tok) return true;
        // ./script.sh、C:\xxx\run.bat 之类
        if (first.size() > 2 && first.compare(0, 2, L"./") == 0) return true;
        if (first.size() > 3 && first.find(L".exe") != std::wstring::npos) return true;
    }

    // 带管道的单行命令
    if (firstLine.find(L" | ") != std::wstring::npos || firstLine.find(L" && ") != std::wstring::npos ||
        firstLine.find(L" || ") != std::wstring::npos)
        return true;

    return false;
}

inline std::wstring ClassifyClipboardText(const std::wstring& text) {
    std::wstring t = TrimWS(text);
    if (t.empty()) return L"text";
    if (LooksLikeUrl(t)) return L"url";
    if (LooksLikeCode(text)) return L"code";
    if (LooksLikeCommand(t)) return L"command";
    return L"text";
}
