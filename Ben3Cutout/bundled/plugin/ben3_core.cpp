#include "ben3_core.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <new>

#pragma comment(lib, "winhttp.lib")

// -----------------------------------------------------------------------------
// 基础工具
// -----------------------------------------------------------------------------

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &out[0], n);
    return out;
}

const wchar_t* Ben3StatusText(Ben3Status s) {
    switch (s) {
        case Ben3Status::Ok: return L"成功";
        case Ben3Status::NotLoaded: return L"BEN3 模型未加载";
        case Ben3Status::PortUnavailable: return L"端口不可用或服务未启动";
        case Ben3Status::Timeout: return L"请求超时";
        case Ben3Status::HttpError: return L"HTTP 请求失败";
        case Ben3Status::BadResponse: return L"服务返回格式不符合预期";
        case Ben3Status::ModelError: return L"模型加载失败（路径错误或文件损坏）";
        case Ben3Status::BadInput: return L"输入不合法";
        case Ben3Status::OutOfMemory: return L"内存不足";
        default: return L"未知错误";
    }
}

bool IsAbsolutePath(const std::wstring& p) {
    if (p.size() >= 3 && p[1] == L':' && (p[2] == L'\\' || p[2] == L'/')) return true;
    if (p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\') return true;
    return false;
}

std::wstring JoinPath(const std::wstring& a, const std::wstring& b) {
    if (b.empty()) return a;
    if (a.empty() || IsAbsolutePath(b)) return b;
    std::wstring out = a;
    if (out.back() != L'\\' && out.back() != L'/') out.push_back(L'\\');
    out += b;
    return out;
}

std::wstring ResolveModelPath(const std::wstring& dllDir, const Ben3Config& cfg) {
    if (cfg.modelPath.empty()) return std::wstring();
    if (cfg.modelPathBase == L"server") return cfg.modelPath;
    if (IsAbsolutePath(cfg.modelPath)) return cfg.modelPath;
    std::wstring base = cfg.modelBaseDir.empty() ? dllDir : JoinPath(dllDir, cfg.modelBaseDir);
    return JoinPath(base, cfg.modelPath);
}

// -----------------------------------------------------------------------------
// 日志（所有日志失败都静默，不影响滤镜）
// -----------------------------------------------------------------------------

static std::mutex g_logMutex;
static FILE* g_log = nullptr;

static void EnsureParentDir(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos || pos == 0) return;
    std::wstring dir = path.substr(0, pos);
    CreateDirectoryW(dir.c_str(), nullptr);
}

void SetLogPath(const std::wstring& path) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_log) {
        fclose(g_log);
        g_log = nullptr;
    }
    if (path.empty()) return;
    EnsureParentDir(path);
    g_log = nullptr;
    if (_wfopen_s(&g_log, path.c_str(), L"ab") != 0) g_log = nullptr;
    if (g_log) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(g_log, "\r\n[%04d-%02d-%02d %02d:%02d:%02d] ---- BEN3 Cutout log opened ----\r\n",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        fflush(g_log);
    }
}

void LogLine(const char* fmt, ...) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (!g_log) return;

    SYSTEMTIME st;
    GetLocalTime(&st);
    char buf[2048];
    int n = snprintf(buf, sizeof(buf), "[%04d-%02d-%02d %02d:%02d:%02d] ",
                     st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    if (n < 0 || n >= (int)sizeof(buf)) return;

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf + n, sizeof(buf) - (size_t)n, fmt, ap);
    va_end(ap);

    fputs(buf, g_log);
    fputs("\r\n", g_log);
    fflush(g_log);
}

void CloseLog() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_log) {
        fclose(g_log);
        g_log = nullptr;
    }
}

// -----------------------------------------------------------------------------
// 极简 JSON（只支持扁平对象；嵌套值跳过）
// -----------------------------------------------------------------------------

struct JsonValue {
    enum Type { Str, Num, Bool, Null, Other } type = Null;
    std::string s;
    double n = 0.0;
    bool b = false;
};

static void AppendUtf8(std::string& out, unsigned cp) {
    if (cp <= 0x7F) {
        out.push_back((char)cp);
    } else if (cp <= 0x7FF) {
        out.push_back((char)(0xC0 | (cp >> 6)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back((char)(0xE0 | (cp >> 12)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else {
        out.push_back((char)(0xF0 | (cp >> 18)));
        out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    }
}

class FlatJsonParser {
public:
    explicit FlatJsonParser(const std::string& t) : text(t) {}

    bool Parse(std::map<std::string, JsonValue>& out, std::string& err) {
        SkipWs();
        if (!Eat('{')) { err = "顶层必须是对象"; return false; }
        SkipWs();
        if (Eat('}')) return true;

        for (;;) {
            std::string key;
            if (!ParseString(key)) { err = "键解析失败"; return false; }
            SkipWs();
            if (!Eat(':')) { err = "缺少冒号"; return false; }
            SkipWs();

            JsonValue v;
            if (!ParseValue(v)) { err = "值解析失败"; return false; }
            out[key] = v;

            SkipWs();
            if (Eat(',')) { SkipWs(); continue; }
            if (Eat('}')) break;
            err = "对象缺少逗号或右括号";
            return false;
        }
        return true;
    }

private:
    const std::string& text;
    size_t pos = 0;

    void SkipWs() {
        while (pos < text.size()) {
            char c = text[pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') pos++;
            else break;
        }
    }

    bool Eat(char c) {
        if (pos < text.size() && text[pos] == c) { pos++; return true; }
        return false;
    }

    bool ParseString(std::string& out) {
        if (!Eat('"')) return false;
        out.clear();
        while (pos < text.size()) {
            char c = text[pos++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos >= text.size()) return false;
                char e = text[pos++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        if (pos + 4 > text.size()) return false;
                        unsigned cp = 0;
                        for (int i = 0; i < 4; i++) {
                            char h = text[pos++];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= (unsigned)(h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= (unsigned)(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') cp |= (unsigned)(h - 'A' + 10);
                            else return false;
                        }
                        AppendUtf8(out, cp);
                        break;
                    }
                    default: return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool ParseNumber(double& out) {
        size_t start = pos;
        if (pos < text.size() && text[pos] == '-') pos++;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') pos++;
        if (pos < text.size() && text[pos] == '.') {
            pos++;
            while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') pos++;
        }
        if (pos < text.size() && (text[pos] == 'e' || text[pos] == 'E')) {
            pos++;
            if (pos < text.size() && (text[pos] == '+' || text[pos] == '-')) pos++;
            while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') pos++;
        }
        if (pos == start) return false;
        std::string s = text.substr(start, pos - start);
        char* endp = nullptr;
        out = strtod(s.c_str(), &endp);
        return endp && *endp == '\0';
    }

    bool SkipNested() {
        int depth = 0;
        char open = text[pos - 1];
        char close = (open == '{') ? '}' : ']';
        depth = 1;
        while (pos < text.size() && depth > 0) {
            char c = text[pos++];
            if (c == '"') {
                // 跳过字符串
                while (pos < text.size()) {
                    char x = text[pos++];
                    if (x == '\\') { if (pos < text.size()) pos++; continue; }
                    if (x == '"') break;
                }
            } else if (c == open) {
                depth++;
                if (depth > 32) return false;
            } else if (c == close) {
                depth--;
            }
        }
        return depth == 0;
    }

    bool ParseValue(JsonValue& v) {
        SkipWs();
        if (pos >= text.size()) return false;
        char c = text[pos];
        if (c == '"') {
            v.type = JsonValue::Str;
            return ParseString(v.s);
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            v.type = JsonValue::Num;
            return ParseNumber(v.n);
        }
        if (c == 't' && text.compare(pos, 4, "true") == 0) {
            pos += 4; v.type = JsonValue::Bool; v.b = true; return true;
        }
        if (c == 'f' && text.compare(pos, 5, "false") == 0) {
            pos += 5; v.type = JsonValue::Bool; v.b = false; return true;
        }
        if (c == 'n' && text.compare(pos, 4, "null") == 0) {
            pos += 4; v.type = JsonValue::Null; return true;
        }
        if (c == '{' || c == '[') {
            pos++;
            if (!SkipNested()) return false;
            v.type = JsonValue::Other;
            return true;
        }
        return false;
    }
};

static std::string JStr(const std::map<std::string, JsonValue>& m, const std::string& k, const std::string& d = "") {
    auto it = m.find(k);
    if (it == m.end() || it->second.type != JsonValue::Str) return d;
    return it->second.s;
}

static long long JInt(const std::map<std::string, JsonValue>& m, const std::string& k, long long d) {
    auto it = m.find(k);
    if (it == m.end() || it->second.type != JsonValue::Num) return d;
    return (long long)it->second.n;
}

static bool JBool(const std::map<std::string, JsonValue>& m, const std::string& k, bool d) {
    auto it = m.find(k);
    if (it == m.end() || it->second.type != JsonValue::Bool) return d;
    return it->second.b;
}

bool LoadConfigFile(const std::wstring& path, Ben3Config& cfg, std::wstring& err) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) {
        err = L"配置文件不存在，使用默认配置: " + path;
        return false;
    }

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > 1024 * 1024) {
        fclose(f);
        err = L"配置文件为空或过大（>1MB）";
        return false;
    }

    std::string text((size_t)size, '\0');
    size_t got = fread(&text[0], 1, (size_t)size, f);
    fclose(f);
    text.resize(got);
    if (got != (size_t)size) {
        err = L"读取配置文件不完整";
        return false;
    }

    // 去 UTF-8 BOM
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) {
        text.erase(0, 3);
    }

    std::map<std::string, JsonValue> m;
    std::string perr;
    FlatJsonParser parser(text);
    if (!parser.Parse(m, perr)) {
        err = L"配置文件 JSON 解析失败: " + Utf8ToWide(perr);
        return false;
    }

    std::string host = JStr(m, "host");
    if (!host.empty()) cfg.host = Utf8ToWide(host);

    long long port = JInt(m, "port", cfg.port);
    cfg.port = (port >= 1 && port <= 65535) ? (int)port : 18766;

    std::string modelPath = JStr(m, "modelPath");
    cfg.modelPath = Utf8ToWide(modelPath);

    std::string base = JStr(m, "modelPathBase", "server");
    for (char& c : base) c = (char)tolower((unsigned char)c);
    cfg.modelPathBase = (base == "plugin") ? L"plugin" : L"server";

    cfg.modelBaseDir = Utf8ToWide(JStr(m, "modelBaseDir"));

    cfg.autoLoad = JBool(m, "autoLoad", cfg.autoLoad);

    long long timeout = JInt(m, "timeoutMs", cfg.timeoutMs);
    cfg.timeoutMs = (timeout >= 1000 && timeout <= 120000) ? (int)timeout : 20000;

    long long loadTimeout = JInt(m, "loadTimeoutMs", cfg.loadTimeoutMs);
    cfg.loadTimeoutMs = (loadTimeout >= 5000 && loadTimeout <= 600000) ? (int)loadTimeout : 120000;

    long long maxSide = JInt(m, "maxSide", cfg.maxSide);
    if (maxSide < 256) maxSide = 256;
    if (maxSide > 1024) maxSide = 1024;
    cfg.maxSide = (int)maxSide;

    long long feather = JInt(m, "feather", cfg.feather);
    if (feather < 0) feather = 0;
    if (feather > 100) feather = 100;
    cfg.feather = (int)feather;

    long long idleUnloadMs = JInt(m, "idleUnloadMs", cfg.idleUnloadMs);
    if (idleUnloadMs < 0) idleUnloadMs = 0;
    if (idleUnloadMs > 24LL * 60 * 60 * 1000) idleUnloadMs = 24LL * 60 * 60 * 1000;
    cfg.idleUnloadMs = idleUnloadMs;

    cfg.logPath = Utf8ToWide(JStr(m, "logPath"));

    return true;
}

// -----------------------------------------------------------------------------
// HTTP（WinHTTP，全部同步、有超时、响应大小上限）
// -----------------------------------------------------------------------------

static std::wstring FormatWin32(const wchar_t* what, DWORD code) {
    wchar_t buf[512];
    swprintf_s(buf, L"%s (err=%lu)", what, code);
    return buf;
}

static bool HttpRequest(const Ben3Config& cfg,
                        const wchar_t* method,
                        const wchar_t* path,
                        const std::string* body,
                        const wchar_t* contentType,
                        int timeoutMs,
                        std::vector<uint8_t>& resp,
                        int& statusCode,
                        std::wstring& err,
                        bool& timedOut) {
    resp.clear();
    statusCode = 0;
    timedOut = false;

    std::wstring host = cfg.host;
    // 允许写 http://host，但不支持 https
    if (host.rfind(L"http://", 0) == 0) host = host.substr(7);
    else if (host.rfind(L"https://", 0) == 0) {
        err = L"当前只支持 http://，不支持 https";
        return false;
    }
    if (host.empty() || host.find(L'/') != std::wstring::npos) {
        err = L"host 配置不合法，只填主机名或 IP，不要带端口/路径";
        return false;
    }

    HINTERNET session = WinHttpOpen(L"Lilith-Ben3Cutout/1.0",
                                    WINHTTP_ACCESS_TYPE_NO_PROXY,
                                    WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS,
                                    0);
    if (!session) {
        err = FormatWin32(L"WinHttpOpen 失败", GetLastError());
        return false;
    }

    WinHttpSetTimeouts(session, 3000, 3000, timeoutMs, timeoutMs);

    HINTERNET connect = WinHttpConnect(session, host.c_str(), (INTERNET_PORT)cfg.port, 0);
    if (!connect) {
        DWORD e = GetLastError();
        if (e == ERROR_WINHTTP_TIMEOUT) timedOut = true;
        err = L"无法连接 " + host + L":" + std::to_wstring(cfg.port) + L"（服务未启动或端口不对）";
        WinHttpCloseHandle(session);
        return false;
    }

    HINTERNET request = WinHttpOpenRequest(connect, method, path, nullptr,
                                           WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           0);
    if (!request) {
        err = FormatWin32(L"WinHttpOpenRequest 失败", GetLastError());
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return false;
    }

    if (contentType && *contentType) {
        std::wstring headers = L"Content-Type: ";
        headers += contentType;
        headers += L"\r\nAccept: */*\r\n";
        WinHttpAddRequestHeaders(request, headers.c_str(), (DWORD)-1L,
                                WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    BOOL sent = FALSE;
    if (body && !body->empty()) {
        sent = WinHttpSendRequest(request,
                                  WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                  (LPVOID)body->data(), (DWORD)body->size(),
                                  (DWORD)body->size(), 0);
    } else {
        sent = WinHttpSendRequest(request,
                                  WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                  WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    }
    if (!sent) {
        DWORD e = GetLastError();
        if (e == ERROR_WINHTTP_TIMEOUT) timedOut = true;
        err = FormatWin32(L"发送请求失败", e);
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return false;
    }

    if (!WinHttpReceiveResponse(request, nullptr)) {
        DWORD e = GetLastError();
        if (e == ERROR_WINHTTP_TIMEOUT) timedOut = true;
        err = FormatWin32(L"等待响应失败", e);
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return false;
    }

    DWORD code = 0;
    DWORD codeSize = sizeof(code);
    if (!WinHttpQueryHeaders(request,
                             WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX,
                             &code, &codeSize, WINHTTP_NO_HEADER_INDEX)) {
        err = FormatWin32(L"读取 HTTP 状态码失败", GetLastError());
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return false;
    }
    statusCode = (int)code;

    const size_t kMaxResponse = 64u * 1024u * 1024u;
    bool readOk = true;
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(request, &avail)) {
            DWORD e = GetLastError();
            if (e == ERROR_WINHTTP_TIMEOUT) timedOut = true;
            err = FormatWin32(L"读取响应长度失败", e);
            readOk = false;
            break;
        }
        if (avail == 0) break;
        if (resp.size() + avail > kMaxResponse) {
            err = L"响应过大（超过 64MB），已拒绝";
            readOk = false;
            break;
        }

        size_t old = resp.size();
        resp.resize(old + avail);
        DWORD read = 0;
        if (!WinHttpReadData(request, resp.data() + old, avail, &read)) {
            DWORD e = GetLastError();
            if (e == ERROR_WINHTTP_TIMEOUT) timedOut = true;
            err = FormatWin32(L"读取响应失败", e);
            readOk = false;
            break;
        }
        resp.resize(old + read);
    }

    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return readOk;
}

// -----------------------------------------------------------------------------
// MessagePack
// -----------------------------------------------------------------------------

class MpReader {
public:
    explicit MpReader(const std::vector<uint8_t>& b) : data(b) {}

    bool Good() const { return ok && pos <= data.size(); }

    bool Peek(uint8_t& out) {
        if (pos >= data.size()) { ok = false; return false; }
        out = data[pos];
        return true;
    }

    bool U8(uint8_t& out) {
        if (pos >= data.size()) { ok = false; return false; }
        out = data[pos++];
        return true;
    }

    bool U16(uint16_t& out) {
        if (pos + 2 > data.size()) { ok = false; return false; }
        out = (uint16_t)((data[pos] << 8) | data[pos + 1]);
        pos += 2;
        return true;
    }

    bool U32(uint32_t& out) {
        if (pos + 4 > data.size()) { ok = false; return false; }
        out = ((uint32_t)data[pos] << 24) | ((uint32_t)data[pos + 1] << 16) |
              ((uint32_t)data[pos + 2] << 8) | (uint32_t)data[pos + 3];
        pos += 4;
        return true;
    }

    bool U64(uint64_t& out) {
        if (pos + 8 > data.size()) { ok = false; return false; }
        uint64_t v = 0;
        for (int i = 0; i < 8; i++) v = (v << 8) | data[pos + i];
        pos += 8;
        out = v;
        return true;
    }

    bool ReadMapSize(int& n) {
        uint8_t t = 0;
        if (!U8(t)) return false;
        if ((t & 0xF0) == 0x80) { n = t & 0x0F; return true; }
        if (t == 0xDE) { uint16_t v; if (!U16(v)) return false; n = v; return true; }
        if (t == 0xDF) { uint32_t v; if (!U32(v)) return false; n = (int)v; return true; }
        ok = false;
        return false;
    }

    bool ReadStr(std::string& out) {
        uint8_t t = 0;
        if (!U8(t)) return false;
        uint32_t len = 0;
        if ((t & 0xE0) == 0xA0) len = t & 0x1F;
        else if (t == 0xD9) { uint8_t v; if (!U8(v)) return false; len = v; }
        else if (t == 0xDA) { uint16_t v; if (!U16(v)) return false; len = v; }
        else if (t == 0xDB) { if (!U32(len)) return false; }
        else { ok = false; return false; }

        if (len > data.size() - pos) { ok = false; return false; }
        out.assign((const char*)data.data() + pos, len);
        pos += len;
        return true;
    }

    bool ReadBin(std::vector<uint8_t>& out) {
        uint8_t t = 0;
        if (!U8(t)) return false;
        uint32_t len = 0;
        if (t == 0xC4) { uint8_t v; if (!U8(v)) return false; len = v; }
        else if (t == 0xC5) { uint16_t v; if (!U16(v)) return false; len = v; }
        else if (t == 0xC6) { if (!U32(len)) return false; }
        else { ok = false; return false; }

        if (len > data.size() - pos) { ok = false; return false; }
        out.assign(data.begin() + pos, data.begin() + pos + len);
        pos += len;
        return true;
    }

    bool ReadInt(long long& out) {
        uint8_t t = 0;
        if (!U8(t)) return false;
        if (t <= 0x7F) { out = t; return true; }
        if (t >= 0xE0) { out = (long long)(int8_t)t; return true; }
        switch (t) {
            case 0xCC: { uint8_t v; if (!U8(v)) return false; out = v; return true; }
            case 0xCD: { uint16_t v; if (!U16(v)) return false; out = v; return true; }
            case 0xCE: { uint32_t v; if (!U32(v)) return false; out = v; return true; }
            case 0xCF: { uint64_t v; if (!U64(v)) return false; out = (long long)v; return true; }
            case 0xD0: { uint8_t v; if (!U8(v)) return false; out = (int8_t)v; return true; }
            case 0xD1: { uint16_t v; if (!U16(v)) return false; out = (int16_t)v; return true; }
            case 0xD2: { uint32_t v; if (!U32(v)) return false; out = (int32_t)v; return true; }
            case 0xD3: { uint64_t v; if (!U64(v)) return false; out = (long long)v; return true; }
            default: ok = false; return false;
        }
    }

    bool SkipValue(int depth = 0) {
        if (depth > 32) { ok = false; return false; }
        uint8_t t = 0;
        if (!U8(t)) return false;

        if (t <= 0x7F || t >= 0xE0) return true; // fixint
        if ((t & 0xF0) == 0x80 || (t & 0xF0) == 0x90) { // fixmap / fixarray
            int n = t & 0x0F;
            bool isMap = (t & 0xF0) == 0x80;
            for (int i = 0; i < n; i++) {
                if (isMap && !SkipValue(depth + 1)) return false;
                if (!SkipValue(depth + 1)) return false;
            }
            return true;
        }
        if ((t & 0xE0) == 0xA0) { // fixstr
            size_t len = t & 0x1F;
            if (len > data.size() - pos) { ok = false; return false; }
            pos += len;
            return true;
        }
        switch (t) {
            case 0xC0: case 0xC2: case 0xC3: return true;
            case 0xC4: { uint8_t n; if (!U8(n)) return false; if (n > data.size() - pos) { ok = false; return false; } pos += n; return true; }
            case 0xC5: { uint16_t n; if (!U16(n)) return false; if (n > data.size() - pos) { ok = false; return false; } pos += n; return true; }
            case 0xC6: { uint32_t n; if (!U32(n)) return false; if (n > data.size() - pos) { ok = false; return false; } pos += n; return true; }
            case 0xCA: { uint32_t v; return U32(v); }
            case 0xCB: { uint64_t v; return U64(v); }
            case 0xCC: case 0xD0: { uint8_t v; return U8(v); }
            case 0xCD: case 0xD1: { uint16_t v; return U16(v); }
            case 0xCE: case 0xD2: { uint32_t v; return U32(v); }
            case 0xCF: case 0xD3: { uint64_t v; return U64(v); }
            case 0xD9: { uint8_t n; if (!U8(n)) return false; if (n > data.size() - pos) { ok = false; return false; } pos += n; return true; }
            case 0xDA: { uint16_t n; if (!U16(n)) return false; if (n > data.size() - pos) { ok = false; return false; } pos += n; return true; }
            case 0xDB: { uint32_t n; if (!U32(n)) return false; if (n > data.size() - pos) { ok = false; return false; } pos += n; return true; }
            case 0xDC: { uint16_t n; if (!U16(n)) return false; for (int i = 0; i < n; i++) if (!SkipValue(depth + 1)) return false; return true; }
            case 0xDD: { uint32_t n; if (!U32(n)) return false; for (uint32_t i = 0; i < n; i++) if (!SkipValue(depth + 1)) return false; return true; }
            case 0xDE: { uint16_t n; if (!U16(n)) return false; for (int i = 0; i < n; i++) { if (!SkipValue(depth + 1)) return false; if (!SkipValue(depth + 1)) return false; } return true; }
            case 0xDF: { uint32_t n; if (!U32(n)) return false; for (uint32_t i = 0; i < n; i++) { if (!SkipValue(depth + 1)) return false; if (!SkipValue(depth + 1)) return false; } return true; }
            case 0xD4: { if (pos + 2 > data.size()) { ok = false; return false; } pos += 2; return true; }
            case 0xD5: { if (pos + 3 > data.size()) { ok = false; return false; } pos += 3; return true; }
            case 0xD6: { if (pos + 5 > data.size()) { ok = false; return false; } pos += 5; return true; }
            case 0xD7: { if (pos + 9 > data.size()) { ok = false; return false; } pos += 9; return true; }
            case 0xD8: { if (pos + 17 > data.size()) { ok = false; return false; } pos += 17; return true; }
            default: ok = false; return false;
        }
    }

private:
    const std::vector<uint8_t>& data;
    size_t pos = 0;
    bool ok = true;
};

static std::wstring ExtractJsonMessage(const std::vector<uint8_t>& body) {
    std::string s((const char*)body.data(), body.size());
    size_t p = s.find("\"message\"");
    if (p == std::string::npos) p = s.find("\"error\"");
    if (p == std::string::npos) return Utf8ToWide(s.substr(0, 300));

    p = s.find(':', p);
    if (p == std::string::npos) return Utf8ToWide(s.substr(0, 300));
    p = s.find('"', p);
    if (p == std::string::npos) return Utf8ToWide(s.substr(0, 300));

    std::string out;
    for (size_t i = p + 1; i < s.size(); i++) {
        if (s[i] == '\\' && i + 1 < s.size()) { out.push_back(s[i + 1]); i++; continue; }
        if (s[i] == '"') break;
        out.push_back(s[i]);
    }
    return Utf8ToWide(out);
}

static Ben3Status ParseBen3Response(const std::vector<uint8_t>& data, Ben3Result& out, std::wstring& err) {
    if (data.empty()) { err = L"响应为空"; return Ben3Status::BadResponse; }
    if (data[0] == '{') {
        err = L"服务返回错误: " + ExtractJsonMessage(data);
        return Ben3Status::ModelError;
    }

    MpReader r(data);
    int mapSize = 0;
    if (!r.ReadMapSize(mapSize) || mapSize <= 0) {
        err = L"响应不是 MessagePack map";
        return Ben3Status::BadResponse;
    }

    std::string status;
    std::vector<uint8_t> alphaBin;
    std::wstring message;

    for (int i = 0; i < mapSize; i++) {
        std::string key;
        if (!r.ReadStr(key)) { err = L"响应 key 解析失败"; return Ben3Status::BadResponse; }

        if (key == "status") {
            if (!r.ReadStr(status)) { err = L"status 字段类型不对"; return Ben3Status::BadResponse; }
        } else if (key == "alpha") {
            if (!r.ReadBin(alphaBin)) { err = L"alpha 字段类型不对"; return Ben3Status::BadResponse; }
        } else if (key == "message" || key == "error") {
            std::string m;
            if (r.ReadStr(m)) message = Utf8ToWide(m);
            else if (!r.SkipValue()) { err = L"message 字段解析失败"; return Ben3Status::BadResponse; }
        } else {
            if (!r.SkipValue()) { err = L"响应含无法解析的字段"; return Ben3Status::BadResponse; }
        }
    }

    if (!r.Good()) { err = L"响应截断或格式错误"; return Ben3Status::BadResponse; }

    if (status != "success" && status != "ok") {
        err = message.empty() ? (L"服务返回失败: " + Utf8ToWide(status)) : message;
        return Ben3Status::ModelError;
    }

    const size_t kAlphaBytes = 1024u * 1024u * sizeof(float);
    if (alphaBin.size() != kAlphaBytes) {
        wchar_t buf[128];
        swprintf_s(buf, L"alpha 大小不对: %zu 字节，应为 %zu", alphaBin.size(), kAlphaBytes);
        err = buf;
        return Ben3Status::BadResponse;
    }

    out.width = 1024;
    out.height = 1024;
    out.alpha.resize(1024u * 1024u);

    std::memcpy(out.alpha.data(), alphaBin.data(), kAlphaBytes);

    int bad = 0;
    for (size_t i = 0; i < out.alpha.size(); i++) {
        float v = out.alpha[i];
        if (!std::isfinite(v)) { out.alpha[i] = 0.0f; bad++; continue; }
        if (v < 0.0f) out.alpha[i] = 0.0f;
        else if (v > 1.0f) out.alpha[i] = 1.0f;
    }
    if (bad > 0) LogLine("response alpha had %d non-finite values, clamped to 0", bad);

    return Ben3Status::Ok;
}

// -----------------------------------------------------------------------------
// BMP 编码（24bpp，BGR，自底向上；服务端 WIC 可解）
// -----------------------------------------------------------------------------

static void Put16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back((uint8_t)(v & 0xFF));
    b.push_back((uint8_t)(v >> 8));
}

static void Put32(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back((uint8_t)(v & 0xFF));
    b.push_back((uint8_t)((v >> 8) & 0xFF));
    b.push_back((uint8_t)((v >> 16) & 0xFF));
    b.push_back((uint8_t)((v >> 24) & 0xFF));
}

std::vector<uint8_t> EncodeBmp24(const uint8_t* rgb, int w, int h) {
    if (!rgb || w <= 0 || h <= 0) return std::vector<uint8_t>();
    if ((long long)w * h > 400000000LL) return std::vector<uint8_t>();

    size_t rowSize = (((size_t)w * 3 + 3) / 4) * 4;
    size_t imageSize = rowSize * (size_t)h;
    size_t fileSize = 54 + imageSize;
    if (fileSize > 0x7FFFFFFF) return std::vector<uint8_t>();

    std::vector<uint8_t> bmp;
    bmp.reserve(fileSize);

    // BITMAPFILEHEADER
    Put16(bmp, 0x4D42);
    Put32(bmp, (uint32_t)fileSize);
    Put16(bmp, 0);
    Put16(bmp, 0);
    Put32(bmp, 54);

    // BITMAPINFOHEADER
    Put32(bmp, 40);
    Put32(bmp, (uint32_t)w);
    Put32(bmp, (uint32_t)h);
    Put16(bmp, 1);
    Put16(bmp, 24);
    Put32(bmp, 0);
    Put32(bmp, (uint32_t)imageSize);
    Put32(bmp, 2835);
    Put32(bmp, 2835);
    Put32(bmp, 0);
    Put32(bmp, 0);

    uint8_t pad[3] = {0, 0, 0};
    for (int y = h - 1; y >= 0; y--) {
        const uint8_t* row = rgb + (size_t)y * (size_t)w * 3;
        for (int x = 0; x < w; x++) {
            bmp.push_back(row[(size_t)x * 3 + 2]); // B
            bmp.push_back(row[(size_t)x * 3 + 1]); // G
            bmp.push_back(row[(size_t)x * 3 + 0]); // R
        }
        size_t padBytes = rowSize - (size_t)w * 3;
        if (padBytes) bmp.insert(bmp.end(), pad, pad + padBytes);
    }
    return bmp;
}

// -----------------------------------------------------------------------------
// BEN3 调用
// -----------------------------------------------------------------------------

static bool g_modelLoaded = false;

void ResetBen3LoadedFlag() {
    g_modelLoaded = false;
}

bool EnsureBen3Loaded(const Ben3Config& cfg, const std::wstring& dllDir,
                      Ben3Status& st, std::wstring& err) {
    st = Ben3Status::Internal;
    err.clear();

    if (g_modelLoaded) { st = Ben3Status::Ok; return true; }
    if (!cfg.autoLoad) { st = Ben3Status::Ok; return true; }

    std::vector<uint8_t> health;
    int code = 0;
    bool timedOut = false;
    if (!HttpRequest(cfg, L"GET", L"/health", nullptr, nullptr, 5000, health, code, err, timedOut)) {
        st = timedOut ? Ben3Status::Timeout : Ben3Status::PortUnavailable;
        err = L"无法连接 BEN3 服务 " + cfg.host + L":" + std::to_wstring(cfg.port) +
              L"（请确认服务已启动、端口正确）\n" + err;
        LogLine("health failed: %s", WideToUtf8(err).c_str());
        return false;
    }
    // 注意：/health 的 models 只表示“最近一次加载选中的 EP”，模型 /unload 后
    // 仍然会列着 BEN3，不能据此判断当前已加载。这里只拿它确认服务可达，
    // 真正是否可用交给 /load（幂等：没加载就加载，已加载会替换）和 /infer 的 422 兜底。

    if (cfg.modelPath.empty()) {
        st = Ben3Status::ModelError;
        err = L"BEN3 未加载，且配置里 modelPath 为空";
        LogLine("model not loaded and modelPath empty");
        return false;
    }

    std::wstring resolved = ResolveModelPath(dllDir, cfg);
    if (resolved.empty()) {
        st = Ben3Status::ModelError;
        err = L"模型路径为空";
        return false;
    }

    // plugin 模式在本地能直接查文件；server 模式只能交给服务端判断
    if (cfg.modelPathBase == L"plugin" && IsAbsolutePath(resolved)) {
        if (GetFileAttributesW(resolved.c_str()) == INVALID_FILE_ATTRIBUTES) {
            st = Ben3Status::ModelError;
            err = L"模型文件不存在: " + resolved;
            LogLine("model file missing: %s", WideToUtf8(resolved).c_str());
            return false;
        }
    }

    std::string pathUtf8 = WideToUtf8(resolved);
    std::replace(pathUtf8.begin(), pathUtf8.end(), '\\', '/');

    std::string escaped;
    escaped.reserve(pathUtf8.size() + 8);
    for (char c : pathUtf8) {
        if (c == '\\' || c == '"') { escaped.push_back('\\'); escaped.push_back(c); }
        else if ((unsigned char)c < 0x20) { /* 忽略控制字符 */ }
        else escaped.push_back(c);
    }

    std::string loadBody = "{\"name\":\"BEN3\",\"path\":\"" + escaped + "\"}";
    LogLine("loading BEN3: %s", pathUtf8.c_str());

    std::vector<uint8_t> resp;
    int code2 = 0;
    bool timedOut2 = false;
    if (!HttpRequest(cfg, L"POST", L"/load", &loadBody, L"application/json; charset=utf-8",
                     cfg.loadTimeoutMs, resp, code2, err, timedOut2)) {
        st = timedOut2 ? Ben3Status::Timeout : Ben3Status::PortUnavailable;
        err = L"加载 BEN3 失败: " + err;
        LogLine("load request failed: %s", WideToUtf8(err).c_str());
        return false;
    }

    if (code2 == 200) {
        g_modelLoaded = true;
        st = Ben3Status::Ok;
        LogLine("BEN3 loaded ok");
        return true;
    }

    std::wstring msg = resp.empty() ? L"" : ExtractJsonMessage(resp);
    if (msg.empty()) msg = L"HTTP " + std::to_wstring(code2);
    st = Ben3Status::ModelError;
    err = L"模型加载失败（路径不存在、文件损坏或显存不足）: " + msg;
    LogLine("load failed, http=%d, msg=%s", code2, WideToUtf8(msg).c_str());
    return false;
}

bool Ben3Health(const Ben3Config& cfg, int timeoutMs, std::wstring& err) {
    err.clear();
    std::vector<uint8_t> resp;
    int code = 0;
    bool timedOut = false;
    if (!HttpRequest(cfg, L"GET", L"/health", nullptr, nullptr, timeoutMs, resp, code, err, timedOut)) {
        err = timedOut ? L"健康检查超时" : (L"健康检查连接失败: " + err);
        return false;
    }
    if (code != 200) {
        err = L"健康检查返回 HTTP " + std::to_wstring(code);
        return false;
    }
    return true;
}

bool UnloadBen3(const Ben3Config& cfg, std::wstring& err, int timeoutMs) {
    err.clear();
    const std::string body = "{\"name\":\"BEN3\"}";
    std::vector<uint8_t> resp;
    int code = 0;
    bool timedOut = false;
    if (!HttpRequest(cfg, L"POST", L"/unload", &body, L"application/json; charset=utf-8",
                     timeoutMs, resp, code, err, timedOut)) {
        err = timedOut ? L"卸载超时" : (L"卸载连接失败: " + err);
        LogLine("unload request failed: %s", WideToUtf8(err).c_str());
        return false;
    }
    if (code == 200) {
        g_modelLoaded = false;
        LogLine("unload: BEN3 unloaded");
        return true;
    }
    std::wstring msg = resp.empty() ? L"" : ExtractJsonMessage(resp);
    if (msg.empty()) msg = L"HTTP " + std::to_wstring(code);
    err = L"卸载失败: " + msg;
    LogLine("unload failed, http=%d, msg=%s", code, WideToUtf8(msg).c_str());
    return false;
}

// MessagePack 的头部是裸字节。直接写 (char)0xD9 会在 /W4 下被当成常量截断，
// 统一走这里，语义就是「取低 8 位」。
static void PushRawByte(std::string& out, unsigned v) {
    out.push_back((char)(v & 0xFFu));
}

static std::string AppendFixStr(const std::string& s) {
    std::string out;
    if (s.size() <= 31) {
        PushRawByte(out, 0xA0u | (unsigned)s.size());
        out += s;
    } else {
        PushRawByte(out, 0xD9u);
        PushRawByte(out, (unsigned)s.size());
        out += s;
    }
    return out;
}

static void AppendBin32(std::string& out, const std::vector<uint8_t>& bin) {
    PushRawByte(out, 0xC6u);
    uint32_t n = (uint32_t)bin.size();
    PushRawByte(out, (n >> 24) & 0xFF);
    PushRawByte(out, (n >> 16) & 0xFF);
    PushRawByte(out, (n >> 8) & 0xFF);
    PushRawByte(out, n & 0xFF);
    out.append((const char*)bin.data(), bin.size());
}

Ben3Status Ben3Infer(const Ben3Config& cfg, const std::vector<uint8_t>& imageBytes,
                     Ben3Result& out, std::wstring& err) {
    out = Ben3Result();
    err.clear();

    if (imageBytes.empty()) {
        err = L"待发送图片为空";
        return Ben3Status::BadInput;
    }

    std::string body;
    body.reserve(imageBytes.size() + 64);
    PushRawByte(body, 0x82u); // fixmap 2
    body += AppendFixStr("name");
    body += AppendFixStr("BEN3");
    body += AppendFixStr("image");
    AppendBin32(body, imageBytes);

    std::vector<uint8_t> resp;
    int code = 0;
    bool timedOut = false;
    DWORD start = GetTickCount();

    if (!HttpRequest(cfg, L"POST", L"/infer", &body, L"application/msgpack",
                     cfg.timeoutMs, resp, code, err, timedOut)) {
        out.httpMs = (long long)(GetTickCount() - start);
        if (timedOut) {
            err = L"BEN3 推理超时（服务端可能还在跑 CPU 模型）";
            return Ben3Status::Timeout;
        }
        err = L"推理请求失败: " + err;
        return Ben3Status::PortUnavailable;
    }

    out.httpMs = (long long)(GetTickCount() - start);

    if (code == 200) {
        return ParseBen3Response(resp, out, err);
    }

    std::wstring msg = resp.empty() ? L"" : ExtractJsonMessage(resp);
    if (msg.empty()) msg = L"HTTP " + std::to_wstring(code);

    if (code == 422 && (msg.find(L"not loaded") != std::wstring::npos ||
                        msg.find(L"未加载") != std::wstring::npos ||
                        msg.find(L"model") != std::wstring::npos)) {
        err = L"BEN3 模型未加载: " + msg;
        return Ben3Status::NotLoaded;
    }

    err = L"BEN3 返回 HTTP " + std::to_wstring(code) + L": " + msg;
    return (code >= 500) ? Ben3Status::ModelError : Ben3Status::HttpError;
}
