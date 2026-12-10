#include "localization.h"
#include <windows.h>
#include <stdbool.h>
#include <strsafe.h>

/* Keep the two tables in the same order as LocId. */
static const wchar_t *const STRINGS_EN[LOC_COUNT] = {
    L"Total Blocked: %I32u events",
    L"Enable",
    L"Left (%dms)",
    L"Right (%dms)",
    L"Middle (%dms)",
    L"Side 1 (%dms)",
    L"Side 2 (%dms)",
    L"Wheel (%dms)",
    L"Custom...",
    L"Disable All",
    L"Enable All",
    L"Smart Drag Protection",
    L"Reset Statistics",
    L"Default (50ms)",
    L"Office Mode (60ms)",
    L"Strict Mode (40ms)",
    L"Presets",
    L"About",
    L"Exit",
    L"Set Threshold",
    L"Enter threshold for %s (%d-%dms):",
    L"OK",
    L"Cancel",
    L"MouseFix is already running",
    L"MouseFix is already running. Click the tray icon to configure it.",
    L"Could not install the mouse hook. Error code: %lu",
    L"Initialization failed. Error code: %lu",
    L"Threshold must be between %d and %d ms.",
    L"The mutex could not be created. Error code: %lu",
    L"The window class could not be registered. Error code: %lu",
    L"The window could not be created. Error code: %lu",
    L"An unexpected error has occurred. Error code: %lu",
    L"MouseFix - click to configure",
    L"MouseFix is running",
    L"All buttons are on. The icon is in the notification area, possibly under ^. Click it to switch buttons and set thresholds. It starts with Windows; turn that off in Settings > Apps > Startup.",
    L"MouseFix is running in the notification area. Click the icon to configure it. Start it from your startup folder to run at login.",
    L"Left",
    L"Right",
    L"Middle",
    L"Side 1",
    L"Side 2",
    L"Wheel",
    L"Filters double clicks, reversed wheel steps and dropped drags",
    L"No telemetry. Mouse data stays on this PC.",
    L"Microsoft Store page",
    L"© 2026 CodingTech",
    L"Report an issue",
    L"Email the developer",
    L"Could not open the link.",
    L"Trial: %d days left · Buy full version",
    L"Trial ended · Buy full version",
    L"MouseFix trial ended",
    L"Your trial has ended. Buy in the Microsoft Store, then restart MouseFix to resume filtering.",
    L"Has MouseFix helped?",
    L"If it has stopped the false clicks, would you leave a Store review?",
    L"Rate now",
    L"No thanks",
    L"Couldn't save your settings. Your change works for now, but it may be lost when you restart MouseFix. Error: %lu",
    L"Some settings couldn't be read",
    L"MouseFix started with defaults for this session.",
    L"Restart MouseFix after buying",
    L"Filtering paused - trial ended",
    L"MouseFix - trial ended, click to buy",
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
    L"Open Store",
    L"Diagnostics copied to clipboard",
    L"Copy failed. Try again.",
    L"Total blocked: %s…",
    L"What MouseFix blocked",
    L"Mis-clicks blocked this session",
    L"%s in total",
    L"What was blocked",
    L"Double-click bounce",
    L"One click reported as two",
    L"Drag misfire",
    L"An early release was caught",
    L"Wheel jitter",
    L"A reversed wheel step was corrected",
    L"By button",
    L"Reset this session",
    L"Totals are kept",
    L"No data yet",
    L"Trial: 1 day left · Buy full version",
};

static const wchar_t *const STRINGS_ZH[LOC_COUNT] = {
    L"已拦截 %I32u 次",
    L"启用",
    L"左键 (%dms)",
    L"右键 (%dms)",
    L"中键 (%dms)",
    L"侧键 1 (%dms)",
    L"侧键 2 (%dms)",
    L"滚轮 (%dms)",
    L"自定义…",
    L"全部停用",
    L"全部启用",
    L"拖拽保护",
    L"清零统计",
    L"默认 (50ms)",
    L"办公模式 (60ms)",
    L"严格模式 (40ms)",
    L"预设",
    L"关于",
    L"退出",
    L"设置阈值",
    L"输入%s的阈值（%d-%d 毫秒）：",
    L"确定",
    L"取消",
    L"MouseFix 已在运行",
    L"MouseFix 已经在运行，点一下托盘图标查看设置。",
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
    L"过滤鼠标老化后的连击、滚轮倒跳和误拖拽",
    L"没有遥测，鼠标数据不会离开这台电脑",
    L"Microsoft Store 页面",
    L"© 2026 CodingTech",
    L"反馈问题",
    L"发邮件给作者",
    L"链接没有打开。",
    L"试用还剩 %d 天 · 购买完整版",
    L"试用已结束 · 购买完整版",
    L"MouseFix 试用已结束",
    L"试用期到了。在 Microsoft Store 购买后，重启 MouseFix 即可恢复过滤。",
    L"MouseFix 帮上忙了吗？",
    L"如果它帮你挡住了误双击，愿意在商店留个评价吗？",
    L"去评价",
    L"不用了，谢谢",
    L"设置没存上。这次调整现在有效，但重启后可能丢。错误码：%lu",
    L"有些设置没读出来",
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
    L"打开商店",
    L"诊断信息已复制到剪贴板",
    L"复制失败，请重试",
    L"累计拦截 %s 次…",
    L"拦截统计",
    L"本次运行拦截的误操作",
    L"累计 %s 次",
    L"为什么被拦下",
    L"误双击",
    L"一次点击被识别成两次",
    L"拖拽误触",
    L"拖拽中意外松开，被自动接住",
    L"滚轮倒跳",
    L"滚轮回跳一格，被自动修正",
    L"按键来源",
    L"重置本次统计",
    L"累计数字不受影响",
    L"暂无数据",
    L"试用还剩 1 天 · 购买完整版",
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
        id = LOC_TOTAL_BLOCKED;

    return use_chinese() ? STRINGS_ZH[id] : STRINGS_EN[id];
}

/* The only pluralized UI copy: exactly one remaining day gets the singular
   English label, every other count reuses the plural. Chinese supplies the same
   text for both entries, so the choice is language-independent. */
bool loc_format_trial_text(wchar_t *out, size_t cap, int days)
{
    if (!out || cap == 0)
        return false;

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
