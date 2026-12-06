// 热键字符串解析的离线测试。不需要 CSP，直接运行。
// 构建：bridge\build\compile_test.bat

#include "../plugin/hotkey_parse.h"
#include <stdio.h>
#include <string.h>

static int g_failures = 0;

static void Expect(const char* text, HotkeyParseResult expected_result, uint32_t expected_vk,
                   uint32_t expected_mods) {
    ParsedHotkey parsed = {};
    HotkeyParseResult result = ParseHotkey(text, &parsed);
    bool ok = (result == expected_result);
    if (ok && result == HOTKEY_PARSE_OK) {
        ok = parsed.vk == expected_vk && parsed.mods == expected_mods;
    }
    if (!ok) {
        ++g_failures;
        printf("FAIL  %-35s result=%d vk=0x%X mods=0x%X (expected result=%d vk=0x%X mods=0x%X)\n",
               text ? text : "(null)", static_cast<int>(result), parsed.vk, parsed.mods,
               static_cast<int>(expected_result), expected_vk, expected_mods);
    }
}

int main() {
    Expect("S", HOTKEY_PARSE_OK, 'S', 0);
    Expect("s", HOTKEY_PARSE_OK, 'S', 0);
    Expect("F11", HOTKEY_PARSE_OK, VK_F11, 0);
    Expect("f24", HOTKEY_PARSE_OK, VK_F1 + 23, 0);
    Expect("f25", HOTKEY_PARSE_UNKNOWN_TOKEN, 0, 0);
    Expect("Ctrl+Alt+P", HOTKEY_PARSE_OK, 'P', HOTKEY_MOD_CTRL | HOTKEY_MOD_ALT);
    Expect("CommandOrControl+Shift+K", HOTKEY_PARSE_OK, 'K',
           HOTKEY_MOD_CTRL | HOTKEY_MOD_SHIFT);
    Expect("ctrl + alt + s", HOTKEY_PARSE_OK, 'S', HOTKEY_MOD_CTRL | HOTKEY_MOD_ALT);
    Expect("Space", HOTKEY_PARSE_OK, VK_SPACE, 0);
    Expect("Ctrl+Space", HOTKEY_PARSE_OK, VK_SPACE, HOTKEY_MOD_CTRL);
    Expect("Win+E", HOTKEY_PARSE_OK, 'E', HOTKEY_MOD_WIN);
    Expect("", HOTKEY_PARSE_EMPTY, 0, 0);
    Expect("   ", HOTKEY_PARSE_EMPTY, 0, 0);
    Expect("Ctrl", HOTKEY_PARSE_MODIFIER_ONLY, 0, 0);
    Expect("Ctrl+UnknownKey", HOTKEY_PARSE_UNKNOWN_TOKEN, 0, 0);
    Expect("Ctrl+S+T", HOTKEY_PARSE_MULTIPLE_KEYS, 0, 0);
    Expect("Ctrl+", HOTKEY_PARSE_UNKNOWN_TOKEN, 0, 0);

    // 基础防误触：绑定 S 只认"没有修饰键的 S"。
    ParsedHotkey binding = {};
    ParseHotkey("S", &binding);
    if (!HotkeyMatches(binding, 'S', 0)) {
        ++g_failures;
        printf("FAIL  binding S should match plain S\n");
    }
    if (HotkeyMatches(binding, 'S', HOTKEY_MOD_CTRL)) {
        ++g_failures;
        printf("FAIL  binding S must not match Ctrl+S\n");
    }
    if (HotkeyMatches(binding, 'S', HOTKEY_MOD_SHIFT)) {
        ++g_failures;
        printf("FAIL  binding S must not match Shift+S\n");
    }
    if (HotkeyMatches(binding, 'S', HOTKEY_MOD_ALT)) {
        ++g_failures;
        printf("FAIL  binding S must not match Alt+S\n");
    }
    if (HotkeyMatches(binding, 'T', 0)) {
        ++g_failures;
        printf("FAIL  binding S must not match T\n");
    }

    ParsedHotkey ctrl_s = {};
    ParseHotkey("Ctrl+S", &ctrl_s);
    if (!HotkeyMatches(ctrl_s, 'S', HOTKEY_MOD_CTRL)) {
        ++g_failures;
        printf("FAIL  binding Ctrl+S should match Ctrl+S\n");
    }
    if (HotkeyMatches(ctrl_s, 'S', HOTKEY_MOD_CTRL | HOTKEY_MOD_SHIFT)) {
        ++g_failures;
        printf("FAIL  binding Ctrl+S must not match Ctrl+Shift+S\n");
    }

    if (g_failures == 0) {
        printf("hotkey parse: all checks passed\n");
        return 0;
    }
    printf("hotkey parse: %d failure(s)\n", g_failures);
    return 1;
}
