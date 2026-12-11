#include "localization.h"
#include "contact_info.h"
#include <windows.h>
#include <stdbool.h>
#include <strsafe.h>

/* Keep the two tables in the same order as LocId. */
static const wchar_t *const STRINGS_EN[LOC_COUNT] = {
    L"Enable",
    L"Left (%d ms)",
    L"Right (%d ms)",
    L"Middle (%d ms)",
    L"Side 1 (%d ms)",
    L"Side 2 (%d ms)",
    L"Wheel (%d ms)",
    L"Custom…",
    L"Disable all",
    L"Enable all",
    L"Smart Drag protection",
    L"Reset session stats",
    L"Default (50 ms)",
    L"Office mode (60 ms)",
    L"Strict mode (40 ms)",
    L"Presets",
    L"Exit",
    L"Set threshold",
    L"Enter threshold for %s (%d–%d ms):",
    L"OK",
    L"Cancel",
    L"MouseFix is already running",
    L"MouseFix is already running. Click the tray icon to open its menu.",
    L"Could not install the mouse hook. Error code: %lu",
    L"Initialization failed. Error code: %lu",
    L"Threshold must be between %d and %d ms.",
    L"The mutex could not be created. Error code: %lu",
    L"The window class could not be registered. Error code: %lu",
    L"The window could not be created. Error code: %lu",
    L"An unexpected error has occurred. Error code: %lu",
    L"MouseFix — click to configure",
    L"MouseFix is running",
    L"All buttons are on. The icon is in the notification area, possibly under ^. Click it to switch buttons and set thresholds. It starts with Windows; turn that off in Settings > Apps > Startup.",
    L"MouseFix is running in the notification area. Click the icon to configure it. Start it from your startup folder to run at login.",
    L"Left",
    L"Right",
    L"Middle",
    L"Side 1",
    L"Side 2",
    L"Wheel",
    L"© 2026 CodingTech · " MOUSEFIX_SUPPORT_EMAIL,
    L"Email feedback",
    L"Could not open the link.",
    L"Trial: %d days left · Buy full version",
    L"Trial ended · Buy full version",
    L"MouseFix trial ended",
    L"Your trial has ended. Buy in the Microsoft Store, then restart MouseFix to resume filtering.",
    L"Has MouseFix helped?",
    L"If it has caught the accidental double-clicks, would you leave a Store review?",
    L"Rate now",
    L"No thanks",
    L"Couldn't save your settings. Your change works for now, but it may be lost when you restart MouseFix. Error code: %lu",
    L"Some settings couldn't be read",
    L"MouseFix started with defaults for this session.",
    L"Restart MouseFix after buying",
    L"Filtering paused — trial ended",
    L"MouseFix — trial ended, click to buy",
    L"MouseFix is already running as administrator. Quit that copy first.",
    L"Another MouseFix is still shutting down. Try again in a few seconds.",
    /* About and statistics UI (1.0.15, design spec section 10). Same order as
       LocId: keep this list and the Chinese one in lockstep. */
    L"About MouseFix…",
    L"About MouseFix",
    L"Version %s · %s",
    L"Microsoft Store",
    L"Portable",
    L"Copy diagnostics",
    L"Buy in store",
    L"Diagnostics copied to clipboard.",
    L"Copy failed. Try again.",
    L"Cumulative blocked: %s…",
    L"Blocking statistics",
    L"Blocked this session",
    L"Cumulative blocked: %s",
    L"This session · why blocked",
    L"Accidental double-click",
    L"One click reported as two",
    L"Drag/long-press protection",
    L"A held press or drag delays the release",
    L"Wheel reversal",
    L"A reversed wheel step was corrected",
    L"This session · buttons and wheel",
    L"Reset session stats",
    L"Cumulative total is kept",
    L"No data yet",
    L"Trial: 1 day left · Buy full version",
    /* 1.0.15 copy pass (design spec section 3). Same order as LocId. */
    L"Trial ends today · Buy full version",
    L"%d ms",
    L"Error",
    L"Failed to initialize logger",
};

static const wchar_t *const STRINGS_ZH[LOC_COUNT] = {
    L"启用",
    L"左键（%d 毫秒）",
    L"右键（%d 毫秒）",
    L"中键（%d 毫秒）",
    L"侧键 1（%d 毫秒）",
    L"侧键 2（%d 毫秒）",
    L"滚轮（%d 毫秒）",
    L"自定义…",
    L"全部停用",
    L"全部启用",
    L"拖拽/长按保护",
    L"重置本次统计",
    L"默认（50 毫秒）",
    L"办公模式（60 毫秒）",
    L"严格模式（40 毫秒）",
    L"预设",
    L"退出",
    L"设置阈值",
    L"输入%s的阈值（%d–%d 毫秒）：",
    L"确定",
    L"取消",
    L"MouseFix 已在运行",
    L"MouseFix 已经在运行，点一下托盘图标打开菜单。",
    L"无法安装鼠标钩子，错误码：%lu",
    L"初始化失败，错误码：%lu",
    L"阈值需要在 %d 到 %d 毫秒之间。",
    L"无法创建互斥量，错误码：%lu",
    L"无法注册窗口类，错误码：%lu",
    L"无法创建窗口，错误码：%lu",
    L"发生意外错误，错误码：%lu",
    L"MouseFix — 点一下查看设置",
    L"MouseFix 已启动",
    L"已全部启用。图标在任务栏的通知区域，可能收进 ^ 里。点一下图标可以开关按键、调整阈值。它默认随 Windows 启动；不想自启，在 设置 > 应用 > 启动 里关掉。",
    L"MouseFix 已在通知区域运行，点一下图标可以设置。想开机自启，请把它放进启动文件夹。",
    L"左键",
    L"右键",
    L"中键",
    L"侧键 1",
    L"侧键 2",
    L"滚轮",
    L"© 2026 CodingTech · " MOUSEFIX_SUPPORT_EMAIL,
    L"邮件反馈",
    L"无法打开链接。",
    L"试用还剩 %d 天 · 购买完整版",
    L"试用已结束 · 购买完整版",
    L"MouseFix 试用已结束",
    L"试用已结束。在 Microsoft Store 购买后，重启 MouseFix 即可恢复过滤。",
    L"MouseFix 帮上忙了吗？",
    L"如果它帮你拦截了误双击，愿意在商店留个评价吗？",
    L"去评价",
    L"不用了，谢谢",
    L"设置未能保存。本次调整现在生效，但重启 MouseFix 后可能丢失。错误码：%lu",
    L"部分设置无法读取",
    L"这次先按默认值运行。",
    L"购买后重启 MouseFix 生效",
    L"试用已过期，过滤已暂停",
    L"MouseFix — 试用已结束，点击购买",
    L"MouseFix 正在以管理员身份运行，请先退出那个实例。",
    L"另一个 MouseFix 正在退出，请几秒后重试。",
    /* 关于与统计界面（1.0.15，设计规范第 10 节）。与英文表同序同长度。 */
    L"关于 MouseFix…",
    L"关于 MouseFix",
    L"版本 %s · %s",
    L"Microsoft Store 版",
    L"便携版",
    L"复制诊断信息",
    L"前往购买",
    L"诊断信息已复制到剪贴板。",
    L"复制失败，请重试。",
    L"累计拦截 %s 次…",
    L"拦截统计",
    L"本次运行被拦截的事件",
    L"累计拦截 %s 次",
    L"本次运行 · 拦截原因",
    L"误双击",
    L"一次点击被识别成两次",
    L"拖拽/长按保护",
    L"长按或拖动会延迟松手",
    L"滚轮反向",
    L"滚轮反向一格，已被自动修正",
    L"本次运行 · 按键与滚轮",
    L"重置本次统计",
    L"累计数字不受影响",
    L"暂无数据",
    L"试用还剩 1 天 · 购买完整版",
    /* 1.0.15 文案收口（设计规范第 3 节）。与英文表同序同长度。 */
    L"试用今天结束 · 购买完整版",
    L"%d 毫秒",
    L"错误",
    L"日志记录器初始化失败",
};

/* Compile-time check that both tables cover every LocId. */
typedef char strings_en_count_check[(sizeof(STRINGS_EN) / sizeof(STRINGS_EN[0]) == LOC_COUNT) ? 1 : -1];
typedef char strings_zh_count_check[(sizeof(STRINGS_ZH) / sizeof(STRINGS_ZH[0]) == LOC_COUNT) ? 1 : -1];

/* -1 = not checked yet, 0 = English, 1 = Simplified Chinese. */
static int language = -1;

static bool use_chinese(void)
{
    if (language < 0)
    {
        LANGID lang = GetUserDefaultUILanguage();
        bool zh = PRIMARYLANGID(lang) == LANG_CHINESE &&
                  (SUBLANGID(lang) == SUBLANG_CHINESE_SIMPLIFIED ||
                   SUBLANGID(lang) == SUBLANG_CHINESE_SINGAPORE);
        language = zh ? 1 : 0;
    }
    return language == 1;
}

const wchar_t *loc_str(LocId id)
{
    if (id < 0 || id >= LOC_COUNT)
        id = LOC_ENABLE;

    return use_chinese() ? STRINGS_ZH[id] : STRINGS_EN[id];
}

/* The only pluralized UI copy: days <= 0 gets the "ends today" label (which
   takes no placeholder, so no vararg is passed), exactly one remaining day gets
   the singular English label, every other count reuses the plural. Chinese
   supplies the same text for both positive entries. */
bool loc_format_trial_text(wchar_t *out, size_t cap, int days)
{
    if (!out || cap == 0)
        return false;

    if (days <= 0)
        return SUCCEEDED(StringCchCopyW(out, cap, loc_str(LOC_TRIAL_ENDS_TODAY)));

    LocId id = (days == 1) ? LOC_TRIAL_DAY_LEFT_ONE : LOC_TRIAL_DAYS_LEFT;
    return SUCCEEDED(StringCchPrintfW(out, cap, loc_str(id), days));
}

/* Test hook so a unit test can pin both languages on any machine. */
void loc_set_language(int value)
{
    language = value;
}

const wchar_t *loc_button_name(int button)
{
    switch (button)
    {
    case 0: return loc_str(LOC_BTN_LEFT);
    case 1: return loc_str(LOC_BTN_RIGHT);
    case 2: return loc_str(LOC_BTN_MIDDLE);
    case 3: return loc_str(LOC_BTN_X1);
    case 4: return loc_str(LOC_BTN_X2);
    case 5: return loc_str(LOC_BTN_WHEEL);
    default: return loc_str(LOC_BTN_LEFT);
    }
}
