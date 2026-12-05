#pragma once
// 热键字符串解析。纯函数，不接触 CSP，便于离线测试。
// 写法与常见快捷键字符串一致："S"、"F11"、"Ctrl+Alt+P"、"CommandOrControl+Shift+K"。
// CommandOrControl 在 Windows 上按 Ctrl 处理。

#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include <ctype.h>

enum HotkeyModifier : uint32_t {
    HOTKEY_MOD_CTRL = 1u << 0,
    HOTKEY_MOD_SHIFT = 1u << 1,
    HOTKEY_MOD_ALT = 1u << 2,
    HOTKEY_MOD_WIN = 1u << 3,
};

struct ParsedHotkey {
    uint32_t vk;
    uint32_t mods;
};

enum HotkeyParseResult {
    HOTKEY_PARSE_OK = 0,
    HOTKEY_PARSE_EMPTY,
    HOTKEY_PARSE_UNKNOWN_TOKEN,
    HOTKEY_PARSE_MULTIPLE_KEYS,
    HOTKEY_PARSE_MODIFIER_ONLY,
};

inline const char* HotkeyParseErrorText(HotkeyParseResult result) {
    switch (result) {
    case HOTKEY_PARSE_OK: return "ok";
    case HOTKEY_PARSE_EMPTY: return "empty hotkey";
    case HOTKEY_PARSE_UNKNOWN_TOKEN: return "unsupported key";
    case HOTKEY_PARSE_MULTIPLE_KEYS: return "only one key allowed";
    case HOTKEY_PARSE_MODIFIER_ONLY: return "modifier without key";
    default: return "invalid hotkey";
    }
}

namespace hotkey_parse_detail {

inline bool IsSpace(char c) { return c == ' ' || c == '\t'; }

inline char ToLower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

inline bool EqualsToken(const char* begin, const char* end, const char* word) {
    size_t length = static_cast<size_t>(end - begin);
    size_t index = 0;
    for (; index < length; ++index) {
        if (!word[index] || ToLower(begin[index]) != word[index]) return false;
    }
    return word[index] == 0;
}

struct NamedKey {
    const char* name;
    uint32_t vk;
};

inline const NamedKey* NamedKeys(size_t* count) {
    static const NamedKey keys[] = {
        {"space", VK_SPACE},
        {"esc", VK_ESCAPE}, {"escape", VK_ESCAPE},
        {"enter", VK_RETURN}, {"return", VK_RETURN},
        {"tab", VK_TAB},
        {"backspace", VK_BACK}, {"back", VK_BACK},
        {"delete", VK_DELETE}, {"del", VK_DELETE},
        {"insert", VK_INSERT}, {"ins", VK_INSERT},
        {"home", VK_HOME}, {"end", VK_END},
        {"pageup", VK_PRIOR}, {"pgup", VK_PRIOR},
        {"pagedown", VK_NEXT}, {"pgdn", VK_NEXT},
        {"up", VK_UP}, {"down", VK_DOWN}, {"left", VK_LEFT}, {"right", VK_RIGHT},
        {"printscreen", VK_SNAPSHOT}, {"prtsc", VK_SNAPSHOT},
        {"pause", VK_PAUSE}, {"break", VK_PAUSE},
        {"capslock", VK_CAPITAL}, {"numlock", VK_NUMLOCK}, {"scrolllock", VK_SCROLL},
        {"minus", VK_OEM_MINUS}, {"equal", VK_OEM_PLUS},
        {"comma", VK_OEM_COMMA}, {"period", VK_OEM_PERIOD},
        {"slash", VK_OEM_2}, {"backslash", VK_OEM_5},
        {"semicolon", VK_OEM_1}, {"quote", VK_OEM_7}, {"grave", VK_OEM_3},
        {"lbracket", VK_OEM_4}, {"rbracket", VK_OEM_6},
    };
    *count = sizeof(keys) / sizeof(keys[0]);
    return keys;
}

// 修饰键名字。CommandOrControl 必须在 command 之前匹配。
inline bool TryModifier(const char* begin, const char* end, uint32_t* mods) {
    if (EqualsToken(begin, end, "ctrl") || EqualsToken(begin, end, "control") ||
        EqualsToken(begin, end, "commandorcontrol") || EqualsToken(begin, end, "cmdorctrl")) {
        *mods |= HOTKEY_MOD_CTRL;
        return true;
    }
    if (EqualsToken(begin, end, "shift")) {
        *mods |= HOTKEY_MOD_SHIFT;
        return true;
    }
    if (EqualsToken(begin, end, "alt") || EqualsToken(begin, end, "option") ||
        EqualsToken(begin, end, "opt")) {
        *mods |= HOTKEY_MOD_ALT;
        return true;
    }
    if (EqualsToken(begin, end, "win") || EqualsToken(begin, end, "super") ||
        EqualsToken(begin, end, "meta") || EqualsToken(begin, end, "cmd") ||
        EqualsToken(begin, end, "command") || EqualsToken(begin, end, "windows")) {
        *mods |= HOTKEY_MOD_WIN;
        return true;
    }
    return false;
}

// F1..F24
inline bool TryFunctionKey(const char* begin, const char* end, uint32_t* vk) {
    if (end - begin < 2 || end - begin > 3) return false;
    if (ToLower(begin[0]) != 'f') return false;
    int value = 0;
    for (const char* cursor = begin + 1; cursor < end; ++cursor) {
        if (cursor[0] < '0' || cursor[0] > '9') return false;
        value = value * 10 + (cursor[0] - '0');
    }
    if (value < 1 || value > 24) return false;
    *vk = static_cast<uint32_t>(VK_F1 + value - 1);
    return true;
}

inline bool TryNamedKey(const char* begin, const char* end, uint32_t* vk) {
    size_t count = 0;
    const NamedKey* keys = NamedKeys(&count);
    for (size_t index = 0; index < count; ++index) {
        if (EqualsToken(begin, end, keys[index].name)) {
            *vk = keys[index].vk;
            return true;
        }
    }
    return false;
}

inline bool TrySingleCharacter(const char* begin, const char* end, uint32_t* vk) {
    if (end - begin != 1) return false;
    char c = ToLower(begin[0]);
    if (c >= 'a' && c <= 'z') {
        *vk = static_cast<uint32_t>(c - 'a' + 'A');
        return true;
    }
    if (c >= '0' && c <= '9') {
        *vk = static_cast<uint32_t>(c);
        return true;
    }
    return false;
}

}  // namespace hotkey_parse_detail

// 精确匹配：修饰键必须完全一致。绑定 "S"（无修饰）不会被 Ctrl+S / Shift+S / Alt+S 触发，
// 绑定 "Ctrl+S" 也不会被 Ctrl+Shift+S 触发。这是不做焦点判断时的基础防误触。
inline bool HotkeyMatches(const ParsedHotkey& binding, uint32_t pressed_vk, uint32_t pressed_mods) {
    return binding.vk == pressed_vk && binding.mods == pressed_mods;
}

// 解析失败时 result 给出原因；成功时 out 填 vk 与修饰键集合。
inline HotkeyParseResult ParseHotkey(const char* text, ParsedHotkey* out) {
    using namespace hotkey_parse_detail;
    if (!text) return HOTKEY_PARSE_EMPTY;
    out->vk = 0;
    out->mods = 0;

    uint32_t mods = 0;
    uint32_t vk = 0;
    bool saw_modifier = false;
    bool saw_key = false;

    const char* cursor = text;
    bool done = false;
    while (!done) {
        while (IsSpace(*cursor)) ++cursor;
        const char* begin = cursor;
        while (*cursor && *cursor != '+') ++cursor;
        const char* end = cursor;
        while (end > begin && IsSpace(end[-1])) --end;
        if (end == begin) return HOTKEY_PARSE_EMPTY;

        uint32_t token_mods = 0;
        uint32_t token_vk = 0;
        if (TryModifier(begin, end, &token_mods)) {
            mods |= token_mods;
            saw_modifier = true;
        } else if (TryFunctionKey(begin, end, &token_vk) || TryNamedKey(begin, end, &token_vk) ||
                   TrySingleCharacter(begin, end, &token_vk)) {
            if (saw_key) return HOTKEY_PARSE_MULTIPLE_KEYS;
            vk = token_vk;
            saw_key = true;
        } else {
            return HOTKEY_PARSE_UNKNOWN_TOKEN;
        }

        if (*cursor == '+') {
            ++cursor;
            if (!*cursor) return HOTKEY_PARSE_UNKNOWN_TOKEN;
        } else {
            done = true;
        }
    }

    if (!saw_key) return saw_modifier ? HOTKEY_PARSE_MODIFIER_ONLY : HOTKEY_PARSE_EMPTY;
    out->vk = vk;
    out->mods = mods;
    return HOTKEY_PARSE_OK;
}
