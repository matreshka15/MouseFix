# Changelog

MouseFix ships through the Microsoft Store. This file records what changed in the source.

## 1.0.15 — 2026-12-11

- The tray menu's About entry now opens a compact native About window instead of a submenu. The window shows the version and channel (Microsoft Store or portable) plus the copyright, and offers Copy diagnostics and Email feedback, with Buy in store while the license is trial or expired.
- The tray menu's cumulative blocked count is now a clickable entry that opens the Blocking statistics window: Blocked this session and Cumulative blocked, a breakdown per block type (Accidental double-click, Drag/long-press protection, Wheel reversal) with percentages, and a buttons-and-wheel breakdown. Reset session stats clears only this session and keeps the cumulative total; an empty session has its own layout.
- Smart Drag releases that are caught are now counted as drag blocks. Since 1.0.15 the cumulative blocked count includes drag/long-press protection, so it can grow faster after an upgrade; until now only accidental double-clicks and wheel reversals were counted.
- Wording pass in both languages: menu commands and buttons use sentence case, milliseconds are written with a space (50 ms / 50 毫秒), and the statistics copy uses Cumulative blocked, Blocked this session and Reset session stats.
- The interface is English and Simplified Chinese and follows the Windows display language; other display languages, including Traditional Chinese, fall back to English.
- Copyright now reads CodingTech. The executable's Company metadata was already CodingTech and is unchanged.
- The About window's footer divider, buttons and copyright now share one footer block, removing 20px of empty space.
- Email feedback now opens a mail compose page addressed to matreshka999@icloud.com instead of the GitHub Issues page.
- Both statistics breakdown headings are scoped with "This session", so session counts cannot be read as totals.
- About and Blocking statistics are tool windows, so they no longer appear in the taskbar or Alt+Tab, and resetting from the tray refreshes an open statistics window.

中文

- 托盘菜单的「关于」改为打开一个紧凑的原生关于窗口，不再展开二级菜单。窗口显示版本、渠道（Microsoft Store 版 / 便携版）与版权，并提供「复制诊断信息」与「邮件反馈」；试用中或试用过期时还会出现「前往购买」。
- 托盘菜单的累计拦截数改为可点击项，点击打开「拦截统计」窗口：本次运行被拦截的事件与累计拦截、按拦截类型（误双击 / 拖拽/长按保护 / 滚轮反向）的占比、以及按键与滚轮的分布。「重置本次统计」只清本次、保留累计；本次无数据时使用单独的空态布局。
- 被 Smart Drag 接住的松开现在计入拖拽类型。从 1.0.15 起，累计拦截也包含拖拽/长按保护，升级后累计数字可能比之前涨得更快；此前只统计误双击与滚轮反向。
- 中英文案统一收口：菜单命令与按钮改为 sentence case，毫秒前加空格（50 ms / 50 毫秒），统计文案统一为累计拦截、本次运行被拦截的事件、重置本次统计。
- 界面为 English 与简体中文，跟随 Windows 显示语言；其他显示语言（包括繁体中文）回退到 English。
- 版权信息改为 CodingTech。可执行文件的公司元数据本来就是 CodingTech，保持不变。
- 关于窗口的页脚分隔线、按钮与版权收进同一块页脚区域，去掉多余的 20px 空白。
- 「邮件反馈」改为打开邮件写信页，收件人为 matreshka999@icloud.com，不再跳转 GitHub Issues。
- 统计窗口两个分类标题都加上「本次运行」限定，避免本次数字被读成累计。
- 关于与统计窗口改为工具窗口，不再出现在任务栏和 Alt+Tab 中；从托盘重置统计会刷新已经打开的统计窗口。

## 1.0.14 — 2026-12-10

- The tray icon and shell calls now run on a background worker. The thread that installs the global mouse hook no longer makes Shell calls, so a slow Explorer or a hung Store query cannot freeze input; initialization installs the hook last, and the "never block the hook thread" rule is written down next to the hook.
- Once the trial has ended, the tray menu greys out the filtering controls and says filtering is paused, and the tooltip agrees; a threshold can no longer look changeable while nothing filters.
- Starting a second instance retries a copy that is still shutting down instead of reporting it as running, and still reports a failed hand-off (an elevated instance, or a process that cannot exit in time) instead of closing silently.
- After an unlock or resume from sleep, a recovery release that hits a full injection queue is retried instead of dropped, so the first real click is not swallowed.
- A press that arrives after a queued drag release is replayed instead of being swallowed.
- A reversed wheel notch is blocked once per reversal instead of eating the whole notch.
- On exit, a button still held gets its release flushed even when the injector stops late.
- The first-run and trial-ended balloons record "shown" only after the notification succeeds, so an Explorer restart does not lose them.
- The review prompt defaults to "No thanks" and closes with Esc.
- The hook path caches the target window's integrity level instead of querying it for every event.
- Removed dead code and the duplicated time and threshold sources; the debouncer and the quick-threshold menu each read one source.
- Engineering: test and harness builds are /W4 /WX, `run_tests.ps1` gates on the exact test and check counts and fails on a mismatch, `package.ps1` rebuilds before packaging and writes `sha256.txt`, `verify.ps1 -ExpectedSha256` pins the bundle hash, and CI publishes the bundle, its hash and the source commit with the tag run. The version still comes from a single macro; x86 configurations stay for manual builds but the default release is still x64 + ARM64.
- 108 test groups, 606 assertions, all passing in a normal account; restricted accounts run 582 checks with 6 skips. Release evidence: [docs/releases/1.0.14-verification.md](docs/releases/1.0.14-verification.md).

中文

- 托盘图标和 Shell 调用移到后台 worker 线程。安装全局鼠标钩子的线程不再调用 Shell 接口，资源管理器变慢或商店查询卡死都不会冻结输入；初始化把装钩子放到最后，并把「钩子线程不得阻塞」这条不变量写在钩子模块旁。
- 试用结束后，托盘菜单把过滤相关项置灰、标明过滤已暂停，tooltip 与之一致；不会再出现「阈值看起来能改，但其实没有过滤」。
- 启动第二个实例时，旧实例还在退出就重试交接，不再当成「正在运行」；交接失败（已有提权实例，或旧进程来不及退出）仍然明确提示，不再静默退出。
- 解锁或从休眠恢复后，补发松开时遇到注入队列满会重试而不是丢弃，恢复后的第一次真实点击不会被吞掉。
- 拖拽松开已排队后又到来的按下会被重放，不再被吞掉。
- 滚轮反向只拦截一次，不会把整格都吃掉。
- 退出时即使注入线程停得晚，仍会补发仍按着的按键。
- 首启和试用到期气球只有在通知真正发出后才记录「已显示」，资源管理器重启后不会再丢。
- 评价弹窗默认按钮是「不用了，谢谢」，Esc 可关闭。
- 钩子路径缓存目标窗口的完整性级别，不再每个事件都查询。
- 清掉死代码，并把时间源和阈值表合并到唯一来源：debouncer 与快捷阈值菜单不再各存一份。
- 工程改动：测试和 harness 构建启用 /W4 /WX，`run_tests.ps1` 对测试组数和断言数做门禁、不符即失败；`package.ps1` 打包前先重建并写 `sha256.txt`，`verify.ps1 -ExpectedSha256` 固定 bundle 哈希，CI 随 tag 发布 bundle、哈希与源码 commit。版本号仍由同一个宏派生；x86 配置保留给手动构建，默认发布仍是 x64 + ARM64。
- 108 组、606 项断言，正常账户全部通过；受限账户跑 582 项、跳过 6 项。发布证据见 [docs/releases/1.0.14-verification.md](docs/releases/1.0.14-verification.md)。

## 1.0.13 — 2026-12-09

- Read the Store license once at startup. Opening the tray menu no longer re-queries it; after buying in the Store, restart MouseFix to resume filtering, and the menu and the trial-ended hint say so.
- A Store query that never answers now gives up after 15 seconds instead of blocking the UI, and quitting waits at most a second for the license thread.
- Fix the event order after a slow click or a drag: the injected release is confirmed before the next press is queued, so a target no longer sees a new button-down before the matching button-up.
- When an injected batch fails, release the affected buttons instead of leaving them held down.
- After an unlock or a resume from sleep, re-send the release for any button still held, so the first real click is not swallowed.
- A trial-ended balloon now waits until the tray is ready instead of being lost, and the English trial menu entry is no longer truncated.
- Ask for a review only while the app is idle; the dialog no longer appears in the middle of a drag or while a menu is open.
- Starting a new instance while the old one exits no longer races, so a restart is reliable.
- Engineering: the build is /W4 /WX on every configuration, Debug builds are in the test matrix, the version string is derived from a single macro, and x86 is out of the default release build (64-bit x64 and ARM64 only).
- 89 test groups, 499 assertions, all passing. Restricted accounts skip 6 registry fixtures instead of failing.

中文

- 商店许可证只在启动时读一次，打开托盘菜单不再重新查询；在商店购买后需要重启 MouseFix 才能恢复过滤，菜单和试用到期提示都会写明这一点。
- 商店查询一直不返回时，15 秒后放弃等待，不再堵住界面；退出时最多等许可证线程一秒。
- 修复慢点击或拖拽松开后的事件顺序：注入的松开发完并确认后，才放出下一次按下，目标窗口不会再看到「新按下」先于「旧松开」。
- 注入批次失败时，给受影响的按键补发松开，不再让目标窗口以为按键一直按着。
- 解锁或从休眠恢复后，给仍按着的按键补发松开，恢复后的第一次真实点击不会被吞掉。
- 试用到期气球通知会等托盘就绪再显示，不再丢失；英文界面的试用菜单项不再被截断。
- 评价弹窗只在空闲时出现，拖拽中途或菜单打开时不再弹出。
- 新实例在旧实例退出时启动不再有竞态，重启是可靠的。
- 工程改动：所有配置启用 /W4 /WX，Debug 构建纳入测试矩阵，版本号由同一个宏派生，x86 移出默认发布构建（只保留 64 位 x64 和 ARM64）。
- 89 组、499 项单测全部通过；受限账户会跳过 6 个注册表夹具，而不是报错。

## 1.0.12 — 2026-12-08

- Stop the crash (0xC0000005) when the tray menu is opened: pin the process MTA so the short-lived Store query threads cannot tear it down.
- A balloon notification no longer writes `uTimeout`, which shares storage with `uVersion`; the tray icon can be restored again after an Explorer restart.
- Query the Store once at startup; after a FULL license, re-check only every 6 hours. UNKNOWN, TRIAL and EXPIRED still re-check on each menu open.
- Close the license worker handle as soon as it exits, and let a query that never returns stop blocking new ones.
- 68 test groups, 311 assertions, all passing.

中文

- 修复打开托盘菜单时的崩溃（0xC0000005）：把进程的 MTA 钉住，短命的许可证查询线程退出时不会再把它拆掉。
- 气泡通知不再写 `uTimeout`（它和 `uVersion` 共用存储），资源管理器重启后托盘图标能正常恢复。
- 商店许可证只在启动时查一次；已经是完整版就最多每 6 小时复查一次。未知、试用、试用过期仍会在每次打开菜单时复查。
- 许可证线程退出后马上关掉句柄；查询卡死时不再永久挡住新的查询。
- 68 组、311 项单测全部通过。

## 1.0.11 — 2026-11-30

- Let drag releases pass through when the target runs at a higher integrity level, so an administrator window cannot be left holding the button.
- Keep injection resources alive when the worker times out, and retry releases that could not enter a full queue.
- Retry the tray icon after an Explorer restart or a failed `NIM_SETVERSION` instead of reporting success.
- Re-check the Store license when the tray menu opens; trial users can buy before expiry, and a completed purchase resumes filtering without a restart.
- Keep the legacy Smart Drag value when settings cannot be saved, and show the user that the save failed.
- Ask for a review only after 200 filtered clicks; “No thanks” now means no more prompts.
- Open the Store review page directly instead of calling the native rate-and-review API.
- Size the threshold box with the DPI of the monitor under the cursor.
- Replace the startup script's recursive file search with an explicit architecture-aware path.

中文

- 前台是管理员权限窗口时直接放行拖拽松开，不让窗口停在按键按下的状态。
- 注入线程超时后保留仍在使用的资源；队列满时不再丢掉待补发的松开。
- 资源管理器重启或 `NIM_SETVERSION` 失败后会继续重试托盘图标，不再假报成功。
- 打开托盘菜单时重新检查商店许可证；试用中也能购买，买完不用重启就能恢复过滤。
- 设置写不进去时保留旧迁移值，并明确告诉用户没有保存成功。
- 只有拦下 200 次误触后才询问评价；“不用了，谢谢”就是不再询问。
- 评价按钮直接打开商店评价页，不再调用原生评价接口。
- 阈值输入框按鼠标所在显示器的 DPI 布局。
- 开机启动脚本不再递归搜索目录，改为明确的架构和 exe 路径。

## 1.0.10 — 2026-11-26

- Fix a stuck-button race when a slow click's replay overlaps the next release: a physical up now waits behind the injected replay batch.
- Keep the review prompt retryable if the dialog cannot be shown; ignore a backwards system clock.
- Inject queued input in whole batches and count overflow instead of silently truncating.
- Release every button on exit so no target window is left thinking a button is held.
- Center the custom-threshold box on the monitor under the cursor.
- 53 test groups, 229 assertions, all passing.

中文

- 修复慢点击重放与下一次松开重叠时的卡键竞态：物理松开会等待注入的重放批次发完。
- 评价弹窗打不开时不再算作已提示；系统时钟回拨不再误触发弹窗。
- 注入队列按整批写入或整批丢弃，溢出计数不再静默截断。
- 退出时给每个按键补发一次松开，目标窗口不会停留在按住状态。
- 自定义阈值输入框改为在鼠标所在显示器居中。
- 53 组、229 项单测全部通过。

## 1.0.9 — 2026-11-24

- Smart Drag is a per-button setting now, and it starts on the left button only. An install coming from an older version keeps Smart Drag on the left button and turns it off everywhere else.
- A precision touchpad that reports the same button-down twice no longer swallows the real release (#6).
- One filtered press counts as one block, not two.
- The release timer no longer restarts on every incoming event.
- The version string lives in one file, `version_defs.h`.
- 42 test groups, 183 assertions, all passing.

中文

- Smart Drag 改成按按键单独开关，默认只开左键；从旧版本升级的，左键保持开启，其余关闭。
- 触摸板把一次按下报成两次时，不再吞掉真正的松开（#6）。
- 一次被过滤的按下只计一次，不再算两次。
- 松开定时器不再被每个新事件重置。
- 版本号统一放在 `version_defs.h`。
- 42 组、183 项单测全部通过。

## 1.0.6 — 2026-11-16

- The UI follows the Windows display language, English or Chinese.
- Per-button custom thresholds no longer write to the left button.
- Smart Drag uses one timebase for event and confirmation timestamps.
- One block per filtered press.
- The tray icon retries at logon and shows a first-run hint.
- The repository became source-only; new builds ship through the Store.

中文

- 界面跟随 Windows 显示语言，中英双语。
- 按键自定义阈值不再写错到左键。
- Smart Drag 的事件和确认时间戳统一时基。
- 每次过滤只计一次。
- 登录时重试托盘图标，并给首次运行一个提示。
- 仓库转为只放源码，新版本走商店。

## 1.0.4 — 2026-07-13

The last standalone build: a drag protection overhaul, x64 and x86 installers, still available under Releases.

中文

最后一个独立安装包：拖拽保护重做，x64 和 x86 两份，仍在 Releases 里。
