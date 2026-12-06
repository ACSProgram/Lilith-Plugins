// LutGrade：CSP 滤镜插件，加载 .cube LUT 并应用到当前栅格图层。
// 依赖官方 TriglavPlugInSDK；面板由 CSP 按 property 自动生成。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <new>
#include <string>
#include <vector>

#include "TriglavPlugInSDK/TriglavPlugInSDK.h"
#include "lut_cube.h"

static const char* kModuleID = "7E2A5B1C-9D34-47F8-B6A0-3C8E5D2F1A97";

static HINSTANCE g_hinst = nullptr;

enum UiMode {
    kUiFull = 0,      // 字符串路径 + 选择按钮 + 强度
    kUiButton = 1,    // 选择按钮 + 强度（不建字符串控件）
    kUiCheckbox = 2,  // 勾选框触发文件框 + 强度
    kUiSafe = 3       // 只有强度，路径从 LutGrade.lastpath 读
};

struct PluginState {
    std::wstring dllDir;
    int hostVersion = 0;
    std::wstring lastError;

    TriglavPlugInStringService* ss = nullptr;
    TriglavPlugInPropertyService* ps = nullptr;
    TriglavPlugInPropertyService2* ps2 = nullptr;

    bool dialogOpen = false;
    bool showErrorDialog = false;
    bool preview = false;
    long long maxPixels = 64000000LL;
    int uiMode = kUiFull;
    bool hasStringProp = false;
    bool browseIsBoolean = false;

    std::wstring lutPath;
    std::string lutKey;  // path + mtime + size，用来判断缓存是否失效
    std::string failKey;  // 上次失败的同一份文件，避免预览反复解析
    std::wstring failMsg;
    std::wstring lastSavedPath;
    lutgrade::CubeLut cube;
    lutgrade::LutApplier applier;
    bool lutReady = false;

    std::vector<uint8_t> buf;

    ULONGLONG lastErrorTick = 0;
    std::string lastErrorText;
};

static PluginState* g_state = nullptr;

// property 的 itemKey
enum {
    kPropLutPath = 1,
    kPropBrowse,
    kPropStrength,
    kPropCount
};

// string 资源 ID
enum {
    kStrCategory = 101,
    kStrName = 102,
    kStrLutPath = 103,
    kStrBrowse = 104,
    kStrStrength = 105
};

// -----------------------------------------------------------------------------
// 日志与编码
// -----------------------------------------------------------------------------

static std::wstring LogPath() {
    if (g_state) {
        std::wstring p = g_state->dllDir;
        // 配置里可覆盖，暂不实现复杂路径解析
        (void)p;
    }
    wchar_t local[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return std::wstring(local) + L"\\Lilith-LutGrade.log";
    if (g_state && !g_state->dllDir.empty()) return g_state->dllDir + L"\\LutGrade.log";
    return L"LutGrade.log";
}

static void LogLine(const char* fmt, ...) {
    std::wstring path = LogPath();
    FILE* f = _wfopen(path.c_str(), L"a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), n, nullptr, nullptr);
    return out;
}

static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), n);
    return out;
}

static std::wstring GetDllDir() {
    wchar_t path[MAX_PATH] = {};
    if (!g_hinst) return std::wstring();
    if (!GetModuleFileNameW(g_hinst, path, MAX_PATH)) return std::wstring();
    std::wstring p = path;
    size_t pos = p.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return std::wstring();
    return p.substr(0, pos);
}

// -----------------------------------------------------------------------------
// 简单配置：LutGrade.json 同目录，只解析顶层标量
// -----------------------------------------------------------------------------

static std::string ReadWholeFile(const std::wstring& path) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return std::string();
    std::string out;
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), f)) > 0) out.append(tmp, n);
    fclose(f);
    return out;
}

static bool JsonFindValue(const std::string& text, const std::string& key, std::string* raw) {
    std::string needle = "\"" + key + "\"";
    size_t p = text.find(needle);
    if (p == std::string::npos) return false;
    p = text.find(':', p + needle.size());
    if (p == std::string::npos) return false;
    p++;
    while (p < text.size() && (text[p] == ' ' || text[p] == '\t' || text[p] == '\n' || text[p] == '\r')) p++;
    size_t e = p;
    if (e < text.size() && text[e] == '"') {
        e++;
        while (e < text.size() && text[e] != '"') {
            if (text[e] == '\\') e++;
            e++;
        }
        if (e >= text.size()) return false;
        e++;
    } else {
        while (e < text.size() && text[e] != ',' && text[e] != '}' && text[e] != '\n') e++;
    }
    if (raw) *raw = text.substr(p, e - p);
    return true;
}

static bool JsonString(const std::string& text, const std::string& key, std::wstring* out) {
    std::string raw;
    if (!JsonFindValue(text, key, &raw)) return false;
    if (raw.size() < 2 || raw.front() != '"' || raw.back() != '"') return false;
    std::string s = raw.substr(1, raw.size() - 2);
    // 反转义引号和反斜杠
    std::string un;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            i++;
            un.push_back(s[i]);
        } else {
            un.push_back(s[i]);
        }
    }
    *out = Utf8ToWide(un);
    return true;
}

static bool JsonBool(const std::string& text, const std::string& key, bool* out) {
    std::string raw;
    if (!JsonFindValue(text, key, &raw)) return false;
    std::string v;
    for (char c : raw) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        v.push_back((char)((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c));
    }
    if (v == "true") { *out = true; return true; }
    if (v == "false") { *out = false; return true; }
    return false;
}

static bool JsonInt(const std::string& text, const std::string& key, long long* out) {
    std::string raw;
    if (!JsonFindValue(text, key, &raw)) return false;
    long long v = 0;
    bool neg = false;
    size_t i = 0;
    while (i < raw.size() && (raw[i] == ' ' || raw[i] == '\t')) i++;
    if (i < raw.size() && (raw[i] == '-' || raw[i] == '+')) { neg = raw[i] == '-'; i++; }
    if (i >= raw.size()) return false;
    for (; i < raw.size(); i++) {
        char c = raw[i];
        if (c < '0' || c > '9') break;
        v = v * 10 + (c - '0');
        if (v > 1000000000LL) break;
    }
    *out = neg ? -v : v;
    return true;
}

static void LoadConfig(PluginState* st) {
    if (!st || st->dllDir.empty()) return;
    std::string text = ReadWholeFile(st->dllDir + L"\\LutGrade.json");
    if (text.empty()) return;
    bool b = st->showErrorDialog;
    if (JsonBool(text, "showErrorDialog", &b)) st->showErrorDialog = b;
    bool pv = st->preview;
    if (JsonBool(text, "preview", &pv)) st->preview = pv;
    long long n = st->maxPixels;
    if (JsonInt(text, "maxPixels", &n) && n >= 1000000LL && n <= 400000000LL) st->maxPixels = n;
    std::wstring mode;
    if (JsonString(text, "uiMode", &mode)) {
        if (mode == L"button") st->uiMode = kUiButton;
        else if (mode == L"checkbox") st->uiMode = kUiCheckbox;
        else if (mode == L"safe") st->uiMode = kUiSafe;
        else st->uiMode = kUiFull;
    }
    LogLine("config: uiMode=%d showErrorDialog=%d preview=%d maxPixels=%lld", st->uiMode, st->showErrorDialog ? 1 : 0, st->preview ? 1 : 0, st->maxPixels);
}

// 上次使用的 LUT 路径，存在 DLL 同目录的纯文本里
static std::wstring LastPathFile() {
    return (g_state && !g_state->dllDir.empty()) ? g_state->dllDir + L"\\LutGrade.lastpath" : L"LutGrade.lastpath";
}

static std::wstring LoadLastPath() {
    std::string text = ReadWholeFile(LastPathFile());
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    return Utf8ToWide(text);
}

static void SaveLastPath(const std::wstring& path) {
    std::wstring file = LastPathFile();
    FILE* f = _wfopen(file.c_str(), L"wb");
    if (!f) return;
    std::string u = WideToUtf8(path);
    fwrite(u.data(), 1, u.size(), f);
    fclose(f);
}

// -----------------------------------------------------------------------------
// Rect 工具
// -----------------------------------------------------------------------------

struct RectI { int l, t, r, b; };
static bool Empty(const RectI& r) { return r.r <= r.l || r.b <= r.t; }
static RectI FromSdk(const TriglavPlugInRect& r) { return { (int)r.left, (int)r.top, (int)r.right, (int)r.bottom }; }
static TriglavPlugInRect ToSdk(const RectI& r) {
    TriglavPlugInRect o{};
    o.left = r.l; o.top = r.t; o.right = r.r; o.bottom = r.b;
    return o;
}
static RectI Intersect(const RectI& a, const RectI& b) {
    return { (std::max)(a.l, b.l), (std::max)(a.t, b.t), (std::min)(a.r, b.r), (std::min)(a.b, b.b) };
}

static bool CollectBlocks(TriglavPlugInOffscreenObject obj, TriglavPlugInOffscreenService* os,
                          const RectI& bounds, std::vector<RectI>& out) {
    out.clear();
    if (!obj || !os || !os->getBlockRectCountProc || !os->getBlockRectProc || Empty(bounds)) return false;
    TriglavPlugInRect b = ToSdk(bounds);
    TriglavPlugInInt count = 0;
    if (os->getBlockRectCountProc(&count, obj, &b) != kTriglavPlugInAPIResultSuccess) return false;
    if (count <= 0 || count > 4000000) return false;
    out.reserve((size_t)count);
    for (TriglavPlugInInt i = 0; i < count; i++) {
        TriglavPlugInRect br = {};
        if (os->getBlockRectProc(&br, i, obj, &b) != kTriglavPlugInAPIResultSuccess) return false;
        RectI r = Intersect(FromSdk(br), bounds);
        if (!Empty(r)) out.push_back(r);
    }
    return !out.empty();
}

// -----------------------------------------------------------------------------
// 属性
// -----------------------------------------------------------------------------

static float GetDecimal(TriglavPlugInPropertyService* ps, TriglavPlugInPropertyObject prop,
                        int key, float def) {
    if (!ps || !prop || !ps->getDecimalValueProc) return def;
    TriglavPlugInDouble v = def;
    if (ps->getDecimalValueProc(&v, prop, key) != kTriglavPlugInAPIResultSuccess) return def;
    return (float)v;
}

static std::wstring GetString(TriglavPlugInStringService* ss, TriglavPlugInPropertyService2* ps2,
                              TriglavPlugInPropertyObject prop, int key) {
    if (!ss || !ps2 || !prop || !ps2->getStringValueProc) return std::wstring();
    if (!g_state || !g_state->hasStringProp) return std::wstring();
    TriglavPlugInStringObject so = nullptr;
    if (ps2->getStringValueProc(&so, prop, key) != kTriglavPlugInAPIResultSuccess || !so) return std::wstring();
    const TriglavPlugInUniChar* chars = nullptr;
    TriglavPlugInInt len = 0;
    std::wstring out;
    if (ss->getUnicodeCharsProc && ss->getUnicodeLengthProc &&
        ss->getUnicodeCharsProc(&chars, so) == kTriglavPlugInAPIResultSuccess &&
        ss->getUnicodeLengthProc(&len, so) == kTriglavPlugInAPIResultSuccess &&
        chars && len > 0) {
        out.assign(reinterpret_cast<const wchar_t*>(chars), (size_t)len);
    }
    if (ss->releaseProc) ss->releaseProc(so);
    return out;
}

static bool SetString(TriglavPlugInStringService* ss, TriglavPlugInPropertyService2* ps2,
                      TriglavPlugInPropertyObject prop, int key, const std::wstring& value) {
    if (!ss || !ps2 || !prop || !ps2->setStringValueProc || !ss->createWithUnicodeStringProc) return false;
    if (!g_state || !g_state->hasStringProp) return false;
    TriglavPlugInStringObject so = nullptr;
    if (ss->createWithUnicodeStringProc(&so, reinterpret_cast<const TriglavPlugInUniChar*>(value.c_str()),
                                        (TriglavPlugInInt)value.size()) != kTriglavPlugInAPIResultSuccess || !so)
        return false;
    bool ok = ps2->setStringValueProc(prop, key, so) == kTriglavPlugInAPIResultSuccess;
    if (ss->releaseProc) ss->releaseProc(so);
    return ok;
}

// -----------------------------------------------------------------------------
// 文件对话框
// -----------------------------------------------------------------------------

static std::wstring BrowseLutFile(HWND owner, const std::wstring& initial) {
    wchar_t file[MAX_PATH * 2] = {};
    if (!initial.empty() && initial.size() < MAX_PATH * 2) {
        wcsncpy(file, initial.c_str(), MAX_PATH * 2 - 1);
    }
    static const wchar_t filter[] =
        L"LUT 文件 (*.cube)\0*.cube\0所有文件 (*.*)\0*.*\0\0";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH * 2;
    ofn.lpstrTitle = L"选择 LUT 文件";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&ofn)) return std::wstring();
    return std::wstring(file);
}

// -----------------------------------------------------------------------------
// 错误提示（同一条错误短时间内只弹一次）
// -----------------------------------------------------------------------------

static void Fail(PluginState* st, const std::wstring& msg) {
    if (!st) return;
    st->lastError = msg;
    LogLine("ERROR: %s", WideToUtf8(msg).c_str());

    if (!st->showErrorDialog) return;
    ULONGLONG now = GetTickCount64();
    if (now - st->lastErrorTick < 3000 && st->lastErrorText == WideToUtf8(msg)) return;
    st->lastErrorTick = now;
    st->lastErrorText = WideToUtf8(msg);

    HWND owner = GetActiveWindow();
    if (!owner) owner = GetForegroundWindow();
    MessageBoxW(owner, msg.c_str(), L"LUT 调色", MB_OK | MB_ICONERROR);
}

// -----------------------------------------------------------------------------
// LUT 缓存
// -----------------------------------------------------------------------------

static std::string FileKey(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    std::string key = WideToUtf8(path);
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        key += "|";
        key += std::to_string((unsigned long long)fad.ftLastWriteTime.dwHighDateTime << 32 |
                              fad.ftLastWriteTime.dwLowDateTime);
        key += "|";
        key += std::to_string((unsigned long long)fad.nFileSizeHigh << 32 | fad.nFileSizeLow);
    }
    return key;
}

static bool EnsureLut(PluginState* st, const std::wstring& path, std::wstring* err) {
    std::string key = FileKey(path);
    if (st->lutReady && st->lutPath == path && st->lutKey == key) return true;
    if (!st->failKey.empty() && st->failKey == key) {
        *err = st->failMsg;
        return false;
    }

    st->lutReady = false;
    st->lutPath.clear();
    st->lutKey.clear();
    st->failKey.clear();
    st->failMsg.clear();

    std::string uerr;
    lutgrade::CubeLut cube;
    if (!cube.LoadFile(path, &uerr)) {
        *err = L"LUT 加载失败：" + Utf8ToWide(uerr) + L"\n" + path;
        st->failKey = key;
        st->failMsg = *err;
        return false;
    }
    lutgrade::LutApplier ap;
    if (!ap.Prepare(cube, &uerr)) {
        *err = L"LUT 预处理失败：" + Utf8ToWide(uerr);
        st->failKey = key;
        st->failMsg = *err;
        return false;
    }
    st->cube = std::move(cube);
    st->applier = std::move(ap);
    st->lutPath = path;
    st->lutKey = key;
    st->lutReady = true;
    LogLine("lut loaded: %s (%s)", WideToUtf8(path).c_str(), st->applier.summary().c_str());
    return true;
}

// -----------------------------------------------------------------------------
// 执行
// -----------------------------------------------------------------------------

static void RunFilter(PluginState* st, TriglavPlugInServer* server, TriglavPlugInInt* result) {
    *result = kTriglavPlugInCallResultFailed;

    TriglavPlugInHostObject host = server->hostObject;
    TriglavPlugInFilterRunRecord* frr = server->recordSuite.filterRunRecord;
    TriglavPlugInOffscreenService* os = server->serviceSuite.offscreenService;
    LogLine("run: enter st=%p frr=%p os=%p", (void*)st, (void*)frr, (void*)os);
    if (!st || !frr || !os || !frr->getSourceOffscreenProc || !frr->getDestinationOffscreenProc) {
        Fail(st, L"宿主滤镜接口不完整");
        return;
    }

    TriglavPlugInBool maskSelected = kTriglavPlugInBoolFalse;
    if (frr->isLayerMaskSelectedProc) frr->isLayerMaskSelectedProc(&maskSelected, host);
    if (maskSelected) {
        Fail(st, L"当前选中的是图层蒙版，请选中图像图层");
        return;
    }

    TriglavPlugInInt state = kTriglavPlugInFilterRunProcessResultContinue;
    if (frr->processProc) {
        frr->processProc(&state, host, kTriglavPlugInFilterRunProcessStateStart);
        LogLine("run: process start -> %d", (int)state);
        if (state == kTriglavPlugInFilterRunProcessResultExit) {
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }
    }

    // 读取参数：宿主服务每次从 server 取，不依赖缓存的 state
    TriglavPlugInStringService* ss = server->serviceSuite.stringService;
    TriglavPlugInPropertyService* ps = server->serviceSuite.propertyService;
    TriglavPlugInPropertyService2* ps2 = server->serviceSuite.propertyService2;
    LogLine("run: services ss=%p ps=%p ps2=%p", (void*)ss, (void*)ps, (void*)ps2);

    TriglavPlugInPropertyObject prop = nullptr;
    std::wstring path;
    float strength = 100.f;
    if (frr->getPropertyProc && frr->getPropertyProc(&prop, host) == kTriglavPlugInAPIResultSuccess && prop) {
        path = GetString(ss, ps2, prop, kPropLutPath);
        strength = GetDecimal(ps, prop, kPropStrength, 100.f);
    }
    LogLine("run: prop=%p strength=%.2f", (void*)prop, strength);
    if (path.empty()) path = st->lutPath.empty() ? LoadLastPath() : st->lutPath;
    if (path.empty()) {
        Fail(st, L"还没有选择 LUT 文件。请在面板里点“选择文件…”指定一个 .cube。");
        return;
    }
    if (strength < 0.f) strength = 0.f;
    if (strength > 100.f) strength = 100.f;

    // 先确认 LUT 可用，避免读了大图层才发现
    std::wstring lutErr;
    LogLine("run: ensure lut %s", WideToUtf8(path).c_str());
    if (!EnsureLut(st, path, &lutErr)) {
        Fail(st, lutErr);
        return;
    }
    LogLine("run: lut ready");

    // 图层
    TriglavPlugInOffscreenObject src = nullptr;
    TriglavPlugInOffscreenObject dst = nullptr;
    if (frr->getSourceOffscreenProc(&src, host) != kTriglavPlugInAPIResultSuccess || !src ||
        frr->getDestinationOffscreenProc(&dst, host) != kTriglavPlugInAPIResultSuccess || !dst) {
        Fail(st, L"读取图层失败");
        return;
    }

    TriglavPlugInInt w = 0, h = 0;
    if (!os->getWidthProc || !os->getHeightProc ||
        os->getWidthProc(&w, src) != kTriglavPlugInAPIResultSuccess ||
        os->getHeightProc(&h, src) != kTriglavPlugInAPIResultSuccess || w <= 0 || h <= 0) {
        Fail(st, L"图层尺寸读取失败");
        return;
    }
    if ((long long)w * h > st->maxPixels) {
        Fail(st, L"图层过大，已拒绝处理（可在 LutGrade.json 调 maxPixels）");
        return;
    }

    TriglavPlugInRect rc = {};
    RectI rect = { 0, 0, (int)w, (int)h };
    if (os->getRectProc && os->getRectProc(&rc, src) == kTriglavPlugInAPIResultSuccess) {
        RectI r = FromSdk(rc);
        if (!Empty(r) && (r.r - r.l) == (int)w && (r.b - r.t) == (int)h) rect = r;
    }

    TriglavPlugInInt order = 0;
    if (!os->getChannelOrderProc ||
        os->getChannelOrderProc(&order, src) != kTriglavPlugInAPIResultSuccess) {
        Fail(st, L"读取通道类型失败");
        return;
    }
    bool gray = false;
    if (order == kTriglavPlugInOffscreenChannelOrderGrayAlpha) gray = true;
    else if (order == kTriglavPlugInOffscreenChannelOrderRGBAlpha) gray = false;
    else {
        Fail(st, L"只支持彩色（RGB）或灰度栅格图层");
        return;
    }

    TriglavPlugInInt cr = 0, cg = 1, cb = 2;
    if (!gray && (!os->getRGBChannelIndexProc ||
        os->getRGBChannelIndexProc(&cr, &cg, &cb, src) != kTriglavPlugInAPIResultSuccess)) {
        Fail(st, L"读取 RGB 通道索引失败");
        return;
    }
    if (gray) { cr = cg = cb = 0; }

    // 选区
    bool hasSelection = false;
    RectI selRect = rect;
    TriglavPlugInBool hasSel = kTriglavPlugInBoolFalse;
    if (frr->hasSelectAreaOffscreenProc) frr->hasSelectAreaOffscreenProc(&hasSel, host);
    TriglavPlugInOffscreenObject selObj = nullptr;
    if (hasSel) {
        if (!frr->getSelectAreaOffscreenProc || !frr->getSelectAreaRectProc ||
            frr->getSelectAreaOffscreenProc(&selObj, host) != kTriglavPlugInAPIResultSuccess || !selObj) {
            Fail(st, L"读取选区失败");
            return;
        }
        TriglavPlugInRect sr = {};
        if (frr->getSelectAreaRectProc(&sr, host) != kTriglavPlugInAPIResultSuccess) {
            Fail(st, L"读取选区范围失败");
            return;
        }
        RectI rr = Intersect(FromSdk(sr), rect);
        if (Empty(rr)) {
            Fail(st, L"选区为空");
            return;
        }
        selRect = rr;
        hasSelection = true;
    }

    // 源 -> RGBA 连续缓冲（alpha 原样拷贝，不参与计算）
    const size_t W = (size_t)w, H = (size_t)h;
    try {
        st->buf.assign(W * H * 4, 255);
    } catch (const std::exception&) {
        Fail(st, L"内存不足，无法创建图层缓冲");
        return;
    }

    std::vector<RectI> srcBlocks;
    if (!CollectBlocks(src, os, rect, srcBlocks)) {
        Fail(st, L"源图层分块读取失败");
        return;
    }
    LogLine("run: buf=%zu srcblocks=%zu", st->buf.size(), srcBlocks.size());

    for (const RectI& blk : srcBlocks) {
        TriglavPlugInPoint pos = { blk.l, blk.t };
        void* addr = nullptr;
        TriglavPlugInInt rowBytes = 0, pixelBytes = 0;
        TriglavPlugInRect imgRect = {};
        if (!os->getBlockImageProc ||
            os->getBlockImageProc(&addr, &rowBytes, &pixelBytes, &imgRect, src, &pos) != kTriglavPlugInAPIResultSuccess) continue;
        if (!addr || rowBytes <= 0 || pixelBytes <= 0) continue;

        void* aaddr = nullptr;
        TriglavPlugInInt aRow = 0, aPixel = 0;
        TriglavPlugInRect aRect = {};
        bool alphaOk = false;
        if (os->getBlockAlphaProc &&
            os->getBlockAlphaProc(&aaddr, &aRow, &aPixel, &aRect, src, &pos) == kTriglavPlugInAPIResultSuccess &&
            aaddr && aRow > 0 && aPixel > 0) {
            alphaOk = true;
        }

        RectI ir = Intersect(FromSdk(imgRect), blk);
        if (Empty(ir)) continue;
        if ((int)(std::max)({ (int)cr, (int)cg, (int)cb }) >= (int)pixelBytes) continue;
        if ((long long)(ir.r - blk.l - 1) * pixelBytes + (int)(std::max)({ (int)cr, (int)cg, (int)cb }) >= (long long)rowBytes) continue;

        for (int y = ir.t; y < ir.b; y++) {
            const uint8_t* row = (const uint8_t*)addr + (size_t)(y - blk.t) * (size_t)rowBytes;
            const uint8_t* arow = alphaOk ? ((const uint8_t*)aaddr + (size_t)(y - blk.t) * (size_t)aRow) : nullptr;
            uint8_t* drow = st->buf.data() + ((size_t)(y - rect.t) * W + (size_t)(ir.l - rect.l)) * 4;

            for (int x = ir.l; x < ir.r; x++) {
                const uint8_t* px = row + (size_t)(x - blk.l) * (size_t)pixelBytes;
                uint8_t* dp = drow + (size_t)(x - ir.l) * 4;
                if (gray) {
                    dp[0] = dp[1] = dp[2] = px[cr];
                } else {
                    dp[0] = px[cr];
                    dp[1] = px[cg];
                    dp[2] = px[cb];
                }
                if (arow) {
                    int ax = x - blk.l;
                    int ay = y - blk.t;
                    if (ax >= 0 && ay >= 0 && ax < (int)(aRect.right - aRect.left) && ay < (int)(aRect.bottom - aRect.top))
                        dp[3] = arow[(size_t)ay * aRow + (size_t)ax * aPixel];
                }
            }
        }
    }

    st->applier.ApplyRgba8(st->buf.data(), (int)w, (int)h, (int)(W * 4), strength / 100.f, gray);
    LogLine("run: applied %dx%d", (int)w, (int)h);

    if (frr->processProc) {
        TriglavPlugInInt pr = kTriglavPlugInFilterRunProcessResultContinue;
        frr->processProc(&pr, host, kTriglavPlugInFilterRunProcessStateContinue);
        if (pr == kTriglavPlugInFilterRunProcessResultExit ||
            pr == kTriglavPlugInFilterRunProcessResultRestart) {
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }
    }

    // 写回（只写选区内）
    RectI writeRect = hasSelection ? Intersect(rect, selRect) : rect;
    if (Empty(writeRect)) {
        if (frr->processProc) {
            TriglavPlugInInt pe = kTriglavPlugInFilterRunProcessResultContinue;
            frr->processProc(&pe, host, kTriglavPlugInFilterRunProcessStateEnd);
        }
        *result = kTriglavPlugInCallResultSuccess;
        return;
    }

    TriglavPlugInInt dcr = cr, dcg = cg, dcb = cb;
    if (!gray && (!os->getRGBChannelIndexProc ||
        os->getRGBChannelIndexProc(&dcr, &dcg, &dcb, dst) != kTriglavPlugInAPIResultSuccess)) {
        Fail(st, L"读取目标通道索引失败");
        return;
    }
    if (gray) { dcr = dcg = dcb = 0; }

    std::vector<RectI> dstBlocks;
    if (!CollectBlocks(dst, os, writeRect, dstBlocks)) {
        Fail(st, L"目标图层分块读取失败");
        return;
    }
    LogLine("run: dstblocks=%zu", dstBlocks.size());

    if (frr->setProgressTotalProc) frr->setProgressTotalProc(host, (TriglavPlugInInt)dstBlocks.size());
    int done = 0;

    for (const RectI& blk : dstBlocks) {
        if ((done & 7) == 0 && frr->processProc) {
            TriglavPlugInInt pr = kTriglavPlugInFilterRunProcessResultContinue;
            frr->processProc(&pr, host, kTriglavPlugInFilterRunProcessStateContinue);
            if (pr == kTriglavPlugInFilterRunProcessResultExit ||
                pr == kTriglavPlugInFilterRunProcessResultRestart) break;
        }

        TriglavPlugInPoint pos = { blk.l, blk.t };
        void* addr = nullptr;
        TriglavPlugInInt rowBytes = 0, pixelBytes = 0;
        TriglavPlugInRect imgRect = {};
        if (!os->getBlockImageProc ||
            os->getBlockImageProc(&addr, &rowBytes, &pixelBytes, &imgRect, dst, &pos) != kTriglavPlugInAPIResultSuccess) continue;
        if (!addr || rowBytes <= 0 || pixelBytes <= 0) continue;

        void* saddr = nullptr;
        TriglavPlugInInt sRow = 0, sPixel = 0;
        TriglavPlugInRect sRect = {};
        bool selOk = false;
        if (hasSelection && selObj && os->getBlockSelectAreaProc &&
            os->getBlockSelectAreaProc(&saddr, &sRow, &sPixel, &sRect, selObj, &pos) == kTriglavPlugInAPIResultSuccess &&
            saddr && sRow > 0 && sPixel > 0) {
            selOk = true;
        }

        RectI ir = Intersect(FromSdk(imgRect), blk);
        if (Empty(ir)) continue;
        if ((int)(std::max)({ (int)dcr, (int)dcg, (int)dcb }) >= (int)pixelBytes) continue;

        for (int y = ir.t; y < ir.b; y++) {
            uint8_t* row = (uint8_t*)addr + (size_t)(y - blk.t) * (size_t)rowBytes;
            const uint8_t* srow = selOk ? ((const uint8_t*)saddr + (size_t)(y - blk.t) * (size_t)sRow) : nullptr;
            const uint8_t* brow = st->buf.data() + ((size_t)(y - rect.t) * W + (size_t)(ir.l - rect.l)) * 4;

            for (int x = ir.l; x < ir.r; x++) {
                uint8_t* px = row + (size_t)(x - blk.l) * (size_t)pixelBytes;
                const uint8_t* bp = brow + (size_t)(x - ir.l) * 4;

                if (hasSelection) {
                    int ax = x - blk.l, ay = y - blk.t;
                    int s = 0;
                    if (srow && ax >= 0 && ay >= 0 &&
                        ax < (int)(sRect.right - sRect.left) && ay < (int)(sRect.bottom - sRect.top))
                        s = srow[(size_t)ay * sRow + (size_t)ax * sPixel];
                    if (s <= 0) continue;
                    if (s < 255) {
                        if (gray) {
                            px[dcr] = (uint8_t)(((int)bp[0] * s + (int)px[dcr] * (255 - s)) / 255);
                        } else {
                            px[dcr] = (uint8_t)(((int)bp[0] * s + (int)px[dcr] * (255 - s)) / 255);
                            px[dcg] = (uint8_t)(((int)bp[1] * s + (int)px[dcg] * (255 - s)) / 255);
                            px[dcb] = (uint8_t)(((int)bp[2] * s + (int)px[dcb] * (255 - s)) / 255);
                        }
                        continue;
                    }
                }

                if (gray) {
                    px[dcr] = bp[0];
                } else {
                    px[dcr] = bp[0];
                    px[dcg] = bp[1];
                    px[dcb] = bp[2];
                }
            }
        }

        if (frr->updateDestinationOffscreenRectProc) {
            TriglavPlugInRect ur = ToSdk(blk);
            frr->updateDestinationOffscreenRectProc(host, &ur);
        }
        done++;
        if (frr->setProgressDoneProc) frr->setProgressDoneProc(host, (TriglavPlugInInt)done);
    }

    if (frr->processProc) {
        TriglavPlugInInt pe = kTriglavPlugInFilterRunProcessResultContinue;
        frr->processProc(&pe, host, kTriglavPlugInFilterRunProcessStateEnd);
    }

    if (st->lastSavedPath != path) {
        SaveLastPath(path);
        st->lastSavedPath = path;
    }
    *result = kTriglavPlugInCallResultSuccess;
    LogLine("done: %dx%d strength=%.0f lut=%s", (int)w, (int)h, strength, st->applier.summary().c_str());
}

// -----------------------------------------------------------------------------
// 初始化
// -----------------------------------------------------------------------------

static void ModuleTerminate(PluginState** data) {
    if (data && *data) {
        delete *data;
        *data = nullptr;
    }
    g_state = nullptr;
}

static void ModuleInitialize(TriglavPlugInInt* result, TriglavPlugInPtr* data, TriglavPlugInServer* server) {
    *result = kTriglavPlugInCallResultFailed;
    if (!data) return;
    *data = nullptr;
    if (!server) return;

    TriglavPlugInModuleInitializeRecord* mir = server->recordSuite.moduleInitializeRecord;
    TriglavPlugInStringService* ss = server->serviceSuite.stringService;
    if (!mir || !ss || !mir->getHostVersionProc || !mir->setModuleIDProc || !mir->setModuleKindProc ||
        !ss->createWithAsciiStringProc || !ss->releaseProc) {
        LogLine("module init: records missing");
        return;
    }

    TriglavPlugInInt hostVersion = 0;
    if (mir->getHostVersionProc(&hostVersion, server->hostObject) != kTriglavPlugInAPIResultSuccess) return;
    LogLine("module init: host version=%ld", (long)hostVersion);
    if (hostVersion < 1) return;

    TriglavPlugInStringObject id = nullptr;
    if (ss->createWithAsciiStringProc(&id, kModuleID, (TriglavPlugInInt)strlen(kModuleID)) != kTriglavPlugInAPIResultSuccess || !id)
        return;
    mir->setModuleIDProc(server->hostObject, id);
    ss->releaseProc(id);

    if (mir->setModuleKindProc(server->hostObject, kTriglavPlugInModuleSwitchKindFilter) != kTriglavPlugInAPIResultSuccess)
        return;

    PluginState* st = new (std::nothrow) PluginState();
    if (!st) return;
    st->dllDir = GetDllDir();
    st->hostVersion = (int)hostVersion;
    st->ss = server->serviceSuite.stringService;
    st->ps = server->serviceSuite.propertyService;
    st->ps2 = server->serviceSuite.propertyService2;

    g_state = st;
    LoadConfig(st);
    st->lastSavedPath = LoadLastPath();

    *data = st;
    *result = kTriglavPlugInCallResultSuccess;
    LogLine("plugin init: dllDir=%s", WideToUtf8(st->dllDir).c_str());
}

// 属性回调：只处理“选择文件”按钮。
// 关键：回调里绝不回写属性值、也不返回 Modify，避免宿主在通知栈里重建控件而崩溃。
static void TRIGLAV_PLUGIN_CALLBACK PropertyCallBack(TriglavPlugInInt* result,
                                                     TriglavPlugInPropertyObject prop,
                                                     const TriglavPlugInInt itemKey,
                                                     const TriglavPlugInInt notify,
                                                     TriglavPlugInPtr data) {
    if (!result) return;
    *result = kTriglavPlugInPropertyCallBackResultNoModify;

    if (itemKey != kPropBrowse) return;
    if (notify == kTriglavPlugInPropertyCallBackNotifyValueCheck) return;

    PluginState* st = (PluginState*)data;
    if (!st || st->dialogOpen) return;

    bool pushed = notify == kTriglavPlugInPropertyCallBackNotifyButtonPushed;
    bool toggled = notify == kTriglavPlugInPropertyCallBackNotifyValueChanged;
    if (!pushed && !toggled) return;

    // 勾选框模式下只在被勾上时弹框
    if (toggled && !pushed) {
        TriglavPlugInBool on = kTriglavPlugInBoolFalse;
        if (!st->ps || !st->ps->getBooleanValueProc ||
            st->ps->getBooleanValueProc(&on, prop, kPropBrowse) != kTriglavPlugInAPIResultSuccess || !on) {
            return;
        }
    }

    st->dialogOpen = true;
    std::wstring picked = BrowseLutFile(GetActiveWindow(), st->lastSavedPath);
    st->dialogOpen = false;

    if (picked.empty()) {
        LogLine("browse: canceled");
        return;
    }
    st->lutPath = picked;
    st->lutReady = false;
    st->lutKey.clear();
    SaveLastPath(picked);
    st->lastSavedPath = picked;
    LogLine("browse: picked %s", WideToUtf8(picked).c_str());
}

struct PropDef {
    int key;
    int stringId;
    char accessKey;
    double def;
    double minV;
    double maxV;
};

static const PropDef kDecimalProps[] = {
    { kPropStrength, kStrStrength, 0, 100.0, 0.0, 100.0 },
};

static void FilterInitialize(TriglavPlugInInt* result, TriglavPlugInServer* server) {
    *result = kTriglavPlugInCallResultFailed;
    if (!server) return;

    TriglavPlugInFilterInitializeRecord* fir = server->recordSuite.filterInitializeRecord;
    TriglavPlugInStringService* ss = server->serviceSuite.stringService;
    TriglavPlugInPropertyService* ps = server->serviceSuite.propertyService;
    TriglavPlugInPropertyService2* ps2 = server->serviceSuite.propertyService2;
    if (!fir || !ss || !ps || !fir->setFilterCategoryNameProc || !fir->setFilterNameProc ||
        !fir->setTargetKindsProc || !ss->createWithStringIDProc || !ss->releaseProc ||
        !ps->createProc || !ps->releaseProc || !ps->addItemProc) {
        LogLine("filter init: records missing");
        return;
    }

    TriglavPlugInStringObject category = nullptr;
    TriglavPlugInStringObject name = nullptr;
    ss->createWithStringIDProc(&category, kStrCategory, server->hostObject);
    ss->createWithStringIDProc(&name, kStrName, server->hostObject);
    if (!category || !name) {
        if (category) ss->releaseProc(category);
        if (name) ss->releaseProc(name);
        LogLine("filter init: name strings missing");
        return;
    }

    fir->setFilterCategoryNameProc(server->hostObject, category, 'l');
    // 不设快捷键：accessKey 传 0
    fir->setFilterNameProc(server->hostObject, name, 0);
    // 预览由配置控制：默认关，确认稳定后再开
    if (fir->setCanPreviewProc)
        fir->setCanPreviewProc(server->hostObject,
                               (g_state && g_state->preview) ? kTriglavPlugInBoolTrue : kTriglavPlugInBoolFalse);

    TriglavPlugInInt kinds[2] = {
        kTriglavPlugInFilterTargetKindRasterLayerRGBAlpha,
        kTriglavPlugInFilterTargetKindRasterLayerGrayAlpha
    };
    fir->setTargetKindsProc(server->hostObject, kinds, 2);

    PluginState* st = g_state;
    if (!st) {
        LogLine("filter init: no module state");
        return;
    }
    int mode = st->uiMode;
    st->hasStringProp = false;
    st->browseIsBoolean = false;
    LogLine("filter init: begin mode=%d", mode);

    TriglavPlugInPropertyObject prop = nullptr;
    bool ok = false;
    if (ps->createProc(&prop) == kTriglavPlugInAPIResultSuccess && prop) {
        ok = true;

        std::wstring last = LoadLastPath();

        // 1) 路径字符串（仅 full 模式）
        if (ok && mode == kUiFull) {
            TriglavPlugInStringObject capPath = nullptr;
            ss->createWithStringIDProc(&capPath, kStrLutPath, server->hostObject);
            if (!capPath || ps->addItemProc(prop, kPropLutPath, kTriglavPlugInPropertyValueTypeString,
                                            kTriglavPlugInPropertyValueKindDefault,
                                            kTriglavPlugInPropertyInputKindDefault,
                                            capPath, 0) != kTriglavPlugInAPIResultSuccess) {
                LogLine("filter init: string item add failed");
                ok = false;
            } else {
                st->hasStringProp = true;
                TriglavPlugInStringObject init = nullptr;
                if (ss->createWithUnicodeStringProc &&
                    ss->createWithUnicodeStringProc(&init, reinterpret_cast<const TriglavPlugInUniChar*>(last.c_str()),
                                                    (TriglavPlugInInt)last.size()) == kTriglavPlugInAPIResultSuccess && init) {
                    if (ps2 && ps2->setStringDefaultValueProc)
                        ps2->setStringDefaultValueProc(prop, kPropLutPath, init);
                    if (ps2 && ps2->setStringValueProc)
                        ps2->setStringValueProc(prop, kPropLutPath, init);
                    ss->releaseProc(init);
                    LogLine("filter init: string value set (%d chars)", (int)last.size());
                } else {
                    LogLine("filter init: empty string create failed");
                }
            }
            if (capPath) ss->releaseProc(capPath);
        }

        // 2) 选择文件控件
        if (ok && mode != kUiSafe) {
            TriglavPlugInStringObject capBrowse = nullptr;
            ss->createWithStringIDProc(&capBrowse, kStrBrowse, server->hostObject);

            TriglavPlugInInt r = kTriglavPlugInAPIResultFailed;
            TriglavPlugInInt useType = 0;
            if (capBrowse) {
                if (mode == kUiCheckbox) {
                    r = ps->addItemProc(prop, kPropBrowse, kTriglavPlugInPropertyValueTypeBoolean,
                                        kTriglavPlugInPropertyValueKindDefault,
                                        kTriglavPlugInPropertyInputKindDefault, capBrowse, 0);
                    useType = kTriglavPlugInPropertyValueTypeBoolean;
                } else {
                    // 官方 Waveform 的按钮就是 Decimal + PushButton，照这个组合来
                    r = ps->addItemProc(prop, kPropBrowse, kTriglavPlugInPropertyValueTypeDecimal,
                                        kTriglavPlugInPropertyValueKindDefault,
                                        kTriglavPlugInPropertyInputKindPushButton, capBrowse, 0);
                    useType = kTriglavPlugInPropertyValueTypeDecimal;
                    if (r != kTriglavPlugInAPIResultSuccess) {
                        r = ps->addItemProc(prop, kPropBrowse, kTriglavPlugInPropertyValueTypeInteger,
                                            kTriglavPlugInPropertyValueKindDefault,
                                            kTriglavPlugInPropertyInputKindPushButton, capBrowse, 0);
                        useType = kTriglavPlugInPropertyValueTypeInteger;
                    }
                }
            }
            if (r == kTriglavPlugInAPIResultSuccess) {
                if (useType == kTriglavPlugInPropertyValueTypeDecimal) {
                    if (ps->setDecimalMinValueProc) ps->setDecimalMinValueProc(prop, kPropBrowse, 0.0);
                    if (ps->setDecimalMaxValueProc) ps->setDecimalMaxValueProc(prop, kPropBrowse, 1.0);
                    if (ps->setDecimalDefaultValueProc) ps->setDecimalDefaultValueProc(prop, kPropBrowse, 0.0);
                    if (ps->setDecimalValueProc) ps->setDecimalValueProc(prop, kPropBrowse, 0.0);
                } else if (useType == kTriglavPlugInPropertyValueTypeInteger) {
                    if (ps->setIntegerMinValueProc) ps->setIntegerMinValueProc(prop, kPropBrowse, 0);
                    if (ps->setIntegerMaxValueProc) ps->setIntegerMaxValueProc(prop, kPropBrowse, 1);
                    if (ps->setIntegerDefaultValueProc) ps->setIntegerDefaultValueProc(prop, kPropBrowse, 0);
                    if (ps->setIntegerValueProc) ps->setIntegerValueProc(prop, kPropBrowse, 0);
                } else {
                    st->browseIsBoolean = true;
                    if (ps->setBooleanDefaultValueProc) ps->setBooleanDefaultValueProc(prop, kPropBrowse, kTriglavPlugInBoolFalse);
                    if (ps->setBooleanValueProc) ps->setBooleanValueProc(prop, kPropBrowse, kTriglavPlugInBoolFalse);
                }
                LogLine("filter init: browse item added type=0x%x", (int)useType);
            } else {
                LogLine("filter init: browse item add failed");
            }
            if (capBrowse) ss->releaseProc(capBrowse);
        }

        // 3) 强度
        for (const PropDef& d : kDecimalProps) {
            TriglavPlugInStringObject cap = nullptr;
            ss->createWithStringIDProc(&cap, d.stringId, server->hostObject);
            if (!cap) { ok = false; break; }
            if (ps->addItemProc(prop, d.key, kTriglavPlugInPropertyValueTypeDecimal,
                                kTriglavPlugInPropertyValueKindDefault,
                                kTriglavPlugInPropertyInputKindDefault, cap, d.accessKey) != kTriglavPlugInAPIResultSuccess) {
                ok = false;
                ss->releaseProc(cap);
                break;
            }
            if (ps->setDecimalMinValueProc) ps->setDecimalMinValueProc(prop, d.key, d.minV);
            if (ps->setDecimalMaxValueProc) ps->setDecimalMaxValueProc(prop, d.key, d.maxV);
            if (ps->setDecimalDefaultValueProc) ps->setDecimalDefaultValueProc(prop, d.key, d.def);
            if (ps->setDecimalValueProc) ps->setDecimalValueProc(prop, d.key, d.def);
            ss->releaseProc(cap);
        }
        LogLine("filter init: strength added");

        if (ok && ps2 && ps2->setItemStoreValueProc) {
            if (st->hasStringProp) ps2->setItemStoreValueProc(prop, kPropLutPath, kTriglavPlugInBoolTrue);
            ps2->setItemStoreValueProc(prop, kPropStrength, kTriglavPlugInBoolTrue);
        }

        if (ok && st && st->hostVersion >= 2 && fir->setPropertyProc && fir->setPropertyCallBackProc) {
            LogLine("filter init: attach property + callback");
            fir->setPropertyProc(server->hostObject, prop);
            fir->setPropertyCallBackProc(server->hostObject, PropertyCallBack, st);
        } else if (ok) {
            LogLine("filter init: property callback unavailable, skip");
            ok = false;
        }

        ps->releaseProc(prop);
    }

    ss->releaseProc(category);
    ss->releaseProc(name);

    if (!ok) {
        LogLine("filter init: property setup failed");
        return;
    }
    *result = kTriglavPlugInCallResultSuccess;
    LogLine("filter registered");
}

// -----------------------------------------------------------------------------
// 入口
// -----------------------------------------------------------------------------

extern "C" __declspec(dllexport)
void TRIGLAV_PLUGIN_CALLBACK TriglavPluginCall(TriglavPlugInInt* result,
                                               TriglavPlugInPtr* data,
                                               const TriglavPlugInInt selector,
                                               TriglavPlugInServer* pluginServer,
                                               TriglavPlugInPtr) {
    if (!result) return;
    try {
        *result = kTriglavPlugInCallResultSuccess;
        switch (selector) {
            case kTriglavPlugInSelectorModuleInitialize:
                ModuleInitialize(result, data, pluginServer);
                break;
            case kTriglavPlugInSelectorModuleTerminate:
                ModuleTerminate((PluginState**)data);
                break;
            case kTriglavPlugInSelectorFilterInitialize:
                FilterInitialize(result, pluginServer);
                break;
            case kTriglavPlugInSelectorFilterRun:
                if (!pluginServer) { *result = kTriglavPlugInCallResultFailed; break; }
                RunFilter(g_state, pluginServer, result);
                break;
            case kTriglavPlugInSelectorFilterTerminate:
                break;
            default:
                break;
        }
    } catch (const std::bad_alloc&) {
        LogLine("exception: bad_alloc");
        *result = kTriglavPlugInCallResultFailed;
    } catch (...) {
        LogLine("exception: unknown");
        *result = kTriglavPlugInCallResultFailed;
    }
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hinst = hinst;
        DisableThreadLibraryCalls(hinst);
    }
    return TRUE;
}
