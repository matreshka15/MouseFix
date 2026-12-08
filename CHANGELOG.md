# Changelog

MouseFix ships through the Microsoft Store. This file records what changed in the source.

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
