# MouseFix Optimization Design（优化方案）

**Status:** 待批准。批准后进入 `superpowers:writing-plans`，产出逐任务可执行计划，再进入实施。
**Date:** 2026-12-09
**Baseline:** git HEAD `41e374d`（分支 `release/1.0.11`，ahead 5）**+ 工作区未提交改动**（`MouseFix/main.c`、`CHANGELOG.md`、未跟踪的 `docs/superpowers/`）。
**Inputs:** 2026-12-09 全面评审（5 个只读 reviewer + Lead 复验：真编译、真跑测试、/W4 扫描、git 时间线取证）。

---

## 1. 已确定的决策

| # | 决策 | 来源 |
|---|------|------|
| D1 | **许可证只在启动时查询一次**，运行期不再复查（不随菜单打开、不随定时器） | 用户 2026-12-09 明确要求 |
| D2 | 用户可见文案必须明确 **"购买后需重启 MouseFix 生效"** | 用户 2026-12-09 明确要求 |
| D3 | 运行期复查相关的机器（节流、6h 重查、购买完成检测）整体移除，不留半死代码 | 本方案推导（D1 的必然结果） |
| D4 | 核心输入修复采取 **最小增补**，不做状态机重构 | 本方案建议（发布风险） |
| D5 | 测试沿用现有自研 CHECK 工具，不引入新框架 | 本方案建议（YAGNI） |
| D6 | **1.0.12 已提交商店 → 本次全部落 1.0.13**；单版本发布（不分两版）；全仓 /W4+/WX + x86 移出默认构建 | 用户 2026-12-09 确认 |

### 1.1 许可证方案的取舍（记录，避免以后重新讨论）

| 方案 | 优点 | 缺点 | 结论 |
|---|---|---|---|
| A. 每次打开菜单复查（1.0.11 行为） | 买完不重启即生效 | 每次开菜单都要碰 Store/WinRT，正是 0xC0000005 的暴露面；每次起短命线程 | 否（用户已否） |
| B. 常驻许可证线程 + 稀疏复查 | 兼顾 | 多一条常驻线程与一套消息协议，收益只有"免重启" | 否（复杂度不划算） |
| **C. 仅启动查一次 + 明示重启** | 实现最简；Store 调用面最小；崩溃复现路径彻底消失 | 购买转化多一步重启 | **采用** |

## 2. 目标 / 非目标 / 成功标准

**目标**
1. 把 1.0.13 做成"可解释、可复现、可审计"的发布：许可证行为与文案一致，仓库与商店包一致，tag/README/CHANGELOG/证据齐备（1.0.12 已提交，不再动它的行为；只补一个追溯 tag）。
2. 修掉评审确认的 2 个真实输入时序缺陷（延迟释放倒序、UP 丢失无恢复），且用可失败的测试钉住。
3. 修掉 3 个用户可见缺陷（试用到期提示丢失、英文试用菜单截断、评价弹窗抢焦点）与 1 个生命周期缺陷（退出卡 5s）。
4. 建立最小质量闸：/W4 + /WX、Debug 构建进 CI、版本一致性校验、发布防脏树。

**非目标**（见 §11）：横向滚轮、钩子看门狗、持久化许可证状态、状态机重构、遥测、应用内重启按钮。

**成功标准（发布门）**
- 单元测试在正常 Windows 账户下 `Result: N/N checks passed in M tests` 全绿，退出码 0，且连续 20 次运行无 flake。
- Debug|x64、Release|x64、Release|ARM64 在 /W4 /WX 下零警告；Release|x64 与 ARM64 打包 + verify 通过。
- 已安装的开发包（Developer Mode 侧载，`Add-AppxPackage -AllowUnsigned`；见 G4）或 Store 包的人工冒烟通过（清单见 §13）；预提交无法验证的真实购买/试用到期项，明确列入 "Not Verified"（与 1.0.11 测试计划先例一致）。
- `git status` 干净、有 `v1.0.13` tag（并在 `41e374d` 补 `v1.0.12` 追溯 tag）、README/CHANGELOG/PE/MSIX 版本一致。
- 发布证据落档：包 SHA256、WACK 结果、冒烟记录。

---

## 3. 方案总览（单版本发布 1.0.13，4 个阶段）

| 阶段 | 内容 | 目的 | 预估 |
|---|---|---|---|
| **Wave 0** | A 许可证一次性化 + E 测试基建（假时钟/注入点/覆盖） | 行为与测试底座 | ~4 人日 |
| **Wave 1** | B 生命周期（退出/会话/单实例）+ D 托盘与提示 UX | 修用户可见缺陷 | ~4 人日 |
| **Wave 2** | C 核心输入健壮性（TDD） | 修真实时序缺陷 | ~2.5 人日 |
| **Wave 3** | F 构建/CI 闸 + G 发布文档与证据 + 最终验证 | 可审计地发 1.0.13 | ~3 人日 |

依赖关系：C 必须在 E 之后（先有可失败的测试，再改核心）；G 的发布动作在最后；所有阶段并入同一个 1.0.13 发布，中途不出包。

---

## 4. 工作流 A：许可证一次性化（P0）

### A1 行为定义
1. 进程启动 → 初始化 → 创建托盘图标 → **发起唯一一次许可证查询**（工作线程）→ 结果回主线程。
2. 运行期不再查询：菜单打开、托盘点击、窗口激活都不触发 Store 调用。
3. 购买/试用到期在本次会话内**不反映**：状态保持启动时的值（TRIAL 到期后继续过滤、EXPIRED 买完仍不过滤），必须重启 MouseFix。这是 startup-only 的已知代价，接受。
4. 查询失败（离线/无包身份/超时）→ `UNKNOWN` = fail-open 全功能；本会话不再重试。
5. 启动查询 15 秒未返回 → 放弃等待（`license_pending=false`，状态保持 `UNKNOWN`），避免永久堵住评价提示；迟到的结果仍可更新状态。

### A2 代码改动
| 文件 | 改动 |
|---|---|
| `MouseFix/main.c` | `RequestLicenseQuery()`（:1123）去掉节流分支与 `store_license_should_query` 调用；只保留"一次查询 + 超时放弃"；启动仍由 :254 调用；`ShowContextMenu`（:1113）保持不调用（工作区现状）；注释改为"只在启动查一次" |
| `MouseFix/main.c` | 删除 `g_app.license_last_query_ms`（:69 附近）；复用 `license_query_started_ms` 作为超时基准；删除 `STORE_LICENSE_FULL_RECHECK_MS`（:103）；`LICENSE_QUERY_TIMEOUT_MS` 改名 `LICENSE_STARTUP_QUERY_TIMEOUT_MS`（15000）；发起查询时 `SetTimer(hWnd, 3, 15000, NULL)`，`WM_MOUSEFIX_LICENSE` 与退出时 KillTimer(3)；WM_TIMER 3：若仍 pending → `license_pending=false`（状态保持 UNKNOWN，迟到结果仍可更新） |
| `MouseFix/main.c` | `WM_MOUSEFIX_LICENSE`（:907）删除 `store_license_purchase_completed` 分支与 `LOC_PURCHASE_CONFIRMED_*` 气球；保留句柄回收；EXPIRED 分支改为"试用到期提示"（见 D2） |
| `MouseFix/src/utils/store_license.h` | 删除 `store_license_should_query`（:55-63）、`store_license_purchase_completed`；保留 `store_license_map/resolve`；新增纯函数 `store_license_startup_query_expired(now_ms, started_ms, timeout_ms)` 供单测 |
| `MouseFix/src/utils/store_license.cpp` | 保留 MTA pin（单次查询也需要它兜住 WinRT 退出期；注释改为"进程级兜底"）；删除"每次查询"相关注释 |
| `MouseFix/src/utils/localization.h/.c` | 改 `LOC_TRIAL_EXPIRED_TEXT`（EN :58 / ZH :122）为"购买后重启"；删除 `LOC_PURCHASE_CONFIRMED_TITLE/TEXT`（:63-64 区）与 `LOC_COUNT` 同步；新增 `LOC_TRIAL_RESTART_HINT`（灰度菜单项，见 D4） |
| `MouseFix/tests/test_smart_drag.c` | 删除"License query is throttled once FULL"组；新增 startup-timeout 纯函数组；更新期望断言数 |

**基线说明**：工作区已包含 A2 的一部分（`ShowContextMenu` 已不再调用 `RequestLicenseQuery`、`CHANGELOG.md` 1.0.12 段已部分改写）——任务在其上继续，不要重复应用。

### A3 文案（EN / ZH）
- 试用到期气球：
  - EN: `Your trial has ended. Buy in the Microsoft Store, then restart MouseFix to resume filtering.`
  - ZH: `试用期到了。在 Microsoft Store 购买后，重启 MouseFix 即可恢复过滤。`
- 托盘菜单试用区（灰度、不可点）：EN `Restart MouseFix after buying` / ZH `购买后重启 MouseFix 生效`
- README 隐私段：改为"启动时调用一次 Windows Store API 查询许可证；购买后需重启生效"。
- `docs/index.html`（隐私正文实际在此；`docs/privacy.html` 只是 meta-refresh 跳转）§6 同步；§3 补一句"瞬时读取目标窗口/进程完整性级别用于判断能否注入，不记录、不上传"。

### A4 文档与测试计划
- `CHANGELOG.md`：**恢复 1.0.12 段为 HEAD 版本**（已发布历史不重写）；在发布任务里新增 1.0.13 段，把崩溃修复、许可证行为变更（入 1.0.13）、输入健壮性、UX 修复分开写；明确"购买后需重启"；断言数以最终测试为准。
- `docs/mousefix-1.0.12-test-plan.md` §4.5 改为："运行中购买 → 重启 MouseFix → 过滤恢复、菜单状态更新"；新增"启动查询超时/离线 → 全功能、不阻塞评价"。
- `README.md` / `README.zh-CN.md`：版本号、许可证描述、购买后重启说明（Supporting/FAQ 各一句）。

### A5 验收
- 代码里不再存在运行期 Store 调用点；除了启动线程外无任何 `StoreContext` 调用路径。
- 已安装的开发包（Developer Mode 侧载）上：重复开关托盘菜单 20 次，无崩溃、无新 dump、无新线程累积；Process Monitor 观察菜单路径无 Store/WinRT 访问。
- 离线启动 → 全功能；15s 超时 → `license_pending` 清零、评价提示可正常触发。
- 真实购买/试用到期的状态迁移**本地无法验证**（需要 Store 身份/flight）：写进证据文件 "Not Verified"，作为下次 Store flight 的复核项（与 1.0.11 测试计划先例一致）。原 0xC0000005 崩溃在侧载包中同样无法复现（菜单已不调用 Store）；其修复验证 = 代码评审 + 20 次菜单打开 + Store flight 观察无新 dump。

### A6 风险
- 转化率下降：用文案把"重启"说清楚（气球 + 菜单灰项 + README/FAQ）；这是已接受的取舍。
- 启动查询超时后迟到结果仍更新状态：与 D1 不冲突（同一次启动查询的迟到结果），但需在注释里写明。

---

## 5. 工作流 B：生命周期（退出 / 会话 / 单实例）

### B1 退出顺序（P0）
**问题**：`ShutdownApp` 先 `WaitForSingleObject(license_thread, 5000)`，之后才拆托盘/钩子（`main.c:325-335` → `:338/:348/:354`）。查询在飞时退出会卡 5s，且钩子挂在不泵消息的线程上。
**方案**：新顺序 = KillTimer(1/2/3/4) → `tray_icon_remove` → `mouse_hook_uninstall` → `SaveSettings`（仅 initialized）→ `context_menu_destroy` → 许可证线程最多等 **1s**（等不到就留句柄给进程退出）→ `debounce_stop(2000)` → 成功则 `debounce_flush_all_ups` → cleanup。定时器 id 分配：1=释放 timer，2=托盘重试，3=启动查询超时，4=评价弹窗延迟重试。
**测试**：无法单测时序；用侧载安装包冒烟（启动后立即退出 < 1s 内返回）。
**风险**：低；不改变任何输入路径。

### B2 注销 / 关机 / 锁屏 / 休眠（P1）
**问题**：全仓库无 `WM_QUERYENDSESSION` / `WM_ENDSESSION` / 会话通知；注销不保存设置、不补发 up；锁屏/UAC 安全桌面丢 UP 无恢复。
**方案**
1. `WM_QUERYENDSESSION` → 返回 TRUE。
2. `WM_ENDSESSION(TRUE)` → 调用 `ShutdownApp(SHUTDOWN_SESSION)` 变体：KillTimer、SaveSettings、tray/钩子卸载、`debounce_stop(500)` + flush ups（总预算 <1s），不做 5s 等待。
3. `WTSRegisterSessionNotification(hWnd, NOTIFY_FOR_THIS_SESSION)`（`Wtsapi32.lib` 用 `#pragma comment(lib, "Wtsapi32.lib")` 引入，与 `main.c` 顶部 comctl32/Winmm 同风格，不改 vcxproj）；`WM_WTSSESSION_CHANGE` 的 `WTS_SESSION_UNLOCK` 与 `WM_POWERBROADCAST` 的 resume 消息 → `debounce_recover_from_lost_input()`。
4. **新增** `void debounce_recover_from_lost_input(DebounceManager*)`：对状态非 IDLE 或 `upGated`/`replayInflight` 的按钮，向注入队列补一个 UP（不直接 SendInput，遵守"只有 worker 发注入"约束），并把该按钮复位 IDLE、清 inflight/gated 标志。
**范围界定**：UAC 安全桌面与 Ctrl+Alt+Del 不发送会话/电源通知，本期不做自动恢复（发生概率低，且没有可靠通知源）；`GetAsyncKeyState` 对账列为 H8 评估项。§13 里的 "UAC 提权窗口前台" 指**管理员窗口在前台**（由 `input_target` 门控负责），不是安全桌面。
**测试**：`debounce_recover_from_lost_input` 单测（PRESSED → 队列出现 UP、状态 IDLE、blocks 不变；upGated 同理；IDLE 按钮不产生事件）。
**风险**：多一个系统库依赖；恢复时补的 UP 对未按下的按钮是 no-op（幂等）。

### B3 单实例退出竞态（P2）
**问题**：`main.c:1295-1311` — 第二实例 `FindWindow` 落空时静默 `EXIT_SUCCESS`；`CreateMutexW` 返回 NULL + `ERROR_ACCESS_DENIED` 时误报"无法创建互斥量"。
**方案**：`FindWindow` 重试 3×200ms；`!mutex && ERROR_ACCESS_DENIED` 按"已在运行"处理。
**测试**：手工（退出瞬间双击图标 10 次）。

### B4 `cs_ready` 守卫（P2）
`debounce_check_deferred_releases`（`debouncer.c:704`）只有 `!manager` 检查；补 `!manager->cs_ready` 早退，与其它入口一致。

---

## 6. 工作流 C：核心输入健壮性（P1，Wave 2）

### C1 延迟释放的"在途"门控
**问题**：`debounce_check_deferred_releases` 把 UP 入队后立刻 `complete_pending_release_locked`（`debouncer.c:747-757`、`:168-173`）把状态清回 IDLE；那条已入队未发送的 UP 没有任何 inflight 标记。若同一按钮的新 DOWN 在 worker `SendInput` 前到达（间隔 > 阈值），DOWN 被放行 → 目标端看到"新 DOWN → 旧 UP"，新拖拽/长按被旧 UP 结束。
**方案对比**
- A（推荐）**释放挂起标记 + worker 确认**：CONFIRMING 的释放入队后**不**回 IDLE，置 `releaseQueued`；`InjectEntry` 增加 `kind`（`PENDING_RELEASE`），worker 发送完成后按 kind 清状态（成功 → IDLE；失败 → 见 C3）。期间新 DOWN 走现有 CONFIRMING 分支被吞/重放，天然排在释放之后。
- B timer 里等 worker 完成（WaitForSingleObject ≤5ms）：实现小，但阻塞 UI/钩子线程，引入输入抖动，否。
- C 不改：保留极低概率缺陷，否。
**改动点**：`debouncer.h`（`releaseQueued`、`DebounceInjectKind`、`debounce_complete_injection()` 供 worker 与单测调用）、`debouncer.c`（timer 分支、worker 完成分支、`has_pending_releases`、`flush_all_ups`、`reset_statistics`、`set_monitored/smart_drag` 的清理路径都要识别 `releaseQueued`）。
**watchdog 与不变量**：`releaseQueued` 超过 1s 未被 worker 确认 → 补发一次 UP 并复位（worker 异常兜底）。不变量：`releaseQueued` 只与 `CONFIRMING` 同时出现；任何强制复位路径（reset_statistics / 关闭按钮 / 关 Smart Drag / shutdown flush）必须先补发或取消这条释放，绝不能只清状态。
**测试**：timer 只入队一次；inflight 期间新 DOWN 被吞且重放批次排在释放之后；worker 完成 → IDLE；`debounce_stop` 后 flush 只补一个 UP；失败路径不重复发 UP。
**风险**：中。改的是核心状态机，必须先有 E 的注入点与假时钟，逐条 TDD。

### C2 UP 丢失恢复
并入 B2 的 `debounce_recover_from_lost_input`；另外在钩子回调记录 `last_activity_tick`（包括被过滤的 WM_MOUSEMOVE），供 Wave 3 的诊断（不自动重装钩子）。

### C3 注入失败补偿（P1，低优先）
**问题**：`debounce_inject_events` 失败时清状态、不补发被吞的物理 UP（`debouncer.c:257-273`），UIPI 在门控后焦点切到提权窗口时可能"按钮粘住"。
**方案**：失败批次涉及的按钮标记 `compensationPending` + 时间戳；timer 在 1s 内最多重试 3 次（重新入队补偿 UP，UP 幂等）；超时后复位。与 C1 的 worker 完成路径合并实现。
**测试**：失败一次 → 1s 内出现补偿 UP；再失败 3 次 → 状态复位不再重试。
**风险**：中低；真实触发窗口很窄，但实现可 TDD。

### C4 不改的行为（记录理由）
- 拖拽释放后 150ms 内的新按下被吞（`debouncer.c:567-576`）：这是磨损鼠标防抖的核心取舍；改成"按位移/间隔区分"缺少真实数据，且会削弱防抖。保留，写进 README FAQ。
- 横向滚轮（`WM_MOUSEHWHEEL`）不过滤：引入会扩按钮模型与阈值 UI，收益低；列为非目标。

---

## 7. 工作流 D：托盘 / 菜单 / 提示 UX（P1）

### D1 英文试用菜单截断
`context_menu.c:9` 的 `THRESHOLD_TEXT_BUFFER_SIZE=32` 装不下 37 字符的 `Trial: %d days left · Buy full version`。
**方案**：新增 `MENU_TEXT_BUFFER_SIZE 64`；试用文案单独用 64；检查 `StringCchPrintf` 返回值；把文案格式化抽成 `context_menu_format_trial_text(wchar_t *out, size_t cap, int days)`，单测 EN/中文两语言均成功（需 `loc_set_language` 测试钩子）。

### D2 试用到期提示不丢失
`main.c:920-931` 不检查 `tray_icon_show_balloon` 返回值就置 `trial_expired_notified=true` 并保存；登录时通知区未就绪 → 提示永久丢失。
**方案**：`trial_expired_pending` 标志 + `MaybeShowTrialExpiredHint()`；`EnsureTrayIcon` 成功后重试（与 first-run hint 同模式）；只有 balloon 成功才置 notified 并保存。

### D3 评价弹窗时机
累计到 200 次的瞬间弹 TaskDialog 抢焦点（`main.c:1267-1274`）。
**方案**：拆成"标记 due"与"尝试展示"；`review_gate.h` 增加纯函数输入（`modal_open`、`any_button_down`、`any_pending_release`）；不满足时用一次性 timer 4（1s）重试。新增 `bool debounce_any_button_active(manager)`（任一按钮 state != IDLE）供 main 与单测使用。`g_app.modal_depth` 在 `context_menu_show` / `InputBox` / `ShowReviewPrompt` / `ShowErrorMessageBox` 周围加减。

### D4 菜单内"重启生效"提示
试用/过期状态下，在 `IDM_TRIAL_BUY` 下插入一条 **灰色不可点** 提示项（`LOC_TRIAL_RESTART_HINT`），让"购买后需重启"出现在用户点购买的地方。

### D5 首次运行/开机启动文案
`LOC_FIRST_RUN_TEXT`（`localization.c:41`）对源码/便携版不真实（只有 MSIX StartupTask 才开机自启）。
**方案**：把 `store_license.cpp:24` 的 `static has_package_identity()` 暴露为 `store_license_has_package_identity()`（头文件声明、单测可桩），按它分支文案；或改中性表述。单测纯函数选择文案。

---

## 8. 工作流 E：测试可测性与去 flaky（P1，Wave 2 前置）

### E1 测试构建纳入更多模块
`build_test.bat:16` 增加 `time_manager.c`、`mouse_hook.c`、`context_menu.c`、`localization.c`。`main.c` 仍不进（`wWinMain`/对话框太重），其决策逻辑抽纯函数（E2）。

### E2 纯函数抽取（沿用仓库既有风格）
- `store_license.h`：`store_license_startup_query_expired(now, started, timeout)`。
- `review_prompt.h` 扩展 `ReviewDecisionInput`（`modal_open`、`any_button_down`、`any_pending_release`；该结构定义在 `review_prompt.h`）；`review_gate.h` 增加 `review_gate_can_show()` 纯函数。
- `localization.h`：`loc_set_language()` 测试钩子；`loc_pick_language(ui_lang)` 纯函数。

### E3 注入点
- 时间：`DebounceManager` 增加 `uint64_t test_time_us; bool use_test_time;`，`debounce_get_timestamp` 优先返回它 → 149/150ms 边界测试变确定性。
- worker 完成：抽出 `debounce_complete_injection(manager, batch, count, ok)`，worker 与单测共用。
- 注册表 fixture：`RegCreateKeyExW` 失败（如沙箱 HKCU 被拒）时打印 `SKIP` 并跳过该组，不记为 FAIL；正常环境行为不变。

### E4 覆盖补齐
- 滚轮：同向通过、阈值内反向被拦、阈值外反向通过、delta=0、边界值。
- X1/X2：抖动过滤、Smart Drag 默认关。
- 注入旁路：`is_injected=true` 不改状态、不计数。
- `mouse_hook` 映射：WM_LBUTTONDOWN/UP、WM_XBUTTON*（XBUTTON1/2）、WM_MOUSEWHEEL、WM_MOUSEMOVE。
- C1 的五个用例（见 C1 测试）。
- D 的纯函数：菜单文案长度、评价门控、许可证超时。

### E5 去 flaky
- `test_smart_drag.c:284-294` 真实时钟边界 → 假时钟。
- `:1153-1159` UP 时间戳早于 DOWN 10ms 的"假边界"用例 → 修正时间戳。
- `:1801-1824` 的 `Sleep(250)` → 用事件/WaitForSingleObject 等待 worker 退出。
- 连续跑 20 次无 flake 作为 Wave 2 验收。

### E6 断言数自校验
新建 `tests/run_tests.bat`（当前不存在；CI 现在内联跑 exe）：运行 exe，断言退出码 0、输出无 `FAIL`、组数符合常量；CI 改用它。CHANGELOG/测试计划里的数字由该脚本核对（可选）。

---

## 9. 工作流 F：构建与 CI 质量闸

### F1 /W4 + /WX（P2）
- 修掉 40 条 /W4 警告：`context_menu.c` 34×C4245（菜单标志 `(UINT)` 显式转换）、`debouncer.c` C4701（初始化 `up_flags/up_data/down_flags/down_data=0`）、C4456（内层 `data` 改名）、`main.c` 3×C4100（`UNREFERENCED_PARAMETER`）。
- `vcxproj` 全部 6 个 `ClCompile` 块：`Level3 → Level4`，`TreatWarningAsError=true`。
- 风险：以后 SDK 新增警告会红；单文件可加 `#pragma warning` 例外，但需在 PR 里说明。

### F2 构建矩阵（P2）
- CI 现状已通过 `build_release.bat` 默认参数构建 Release x86/x64/ARM64——**不需要新增 ARM64**；真正要加的是 `Debug|x64`（首次编译 12 处 `LOG_*` 路径）。
- x86：从 `build_release.bat` 默认平台里移除（改为 `x64 ARM64`），README 同步为"64 位"；sln 保留 x86 配置供手动构建。CI 可选保留 x86 编译门。

### F3 版本一致性校验（P2）
新增 `tools/check_versions.py`：解析 `version_defs.h` 的 `APP_VERSION_STRING`，与 README/README.zh-CN "Currently X"、CHANGELOG 顶部版本、`packaging/AppxManifest.template.xml` 比对；不等则退出非零。CI 与 `package.ps1` 都调用（windows-2022 runner 预装 Python；若不想加语言依赖，可用 PowerShell 重写）。

### F4 发布门禁（P1）
- `packaging/package.ps1` 开头检查 `git status --porcelain`，非空拒绝打包（`-AllowDirty` 可绕过，用于调试）；打印 `git rev-parse HEAD` 到 verify 报告。
- CI：`actions/checkout` 固定到 SHA；上传 SHA256 文本产物；release job 只在 tag 上跑。
- `packaging/verify.ps1` 结果 + SHA256 落到 `docs/releases/1.0.13-verification.md`；WACK 结果同文档记录（WACK 保持人工，不进 CI）。

### F5 诊断小项（P2）
- `droppedBatches` 在退出时写入 Debug 日志（NDEBUG 门控），否则永远看不见。
- README 的 "up to 150 ms" 改为 "150–165 ms"（15ms timer 粒度）。
- `qpc_to_us` 重复两份（`time_manager.c:6-11`、`debouncer.c:44-49`）→ 删一份。
- 版本字符串双来源（`version_defs.h:10` 与宏）→ 字符串化宏派生。
- 气球 `timeout` 死参 → 删除参数（5 个调用点）。

---

## 10. 工作流 G：发布与文档卫生

| 项 | 内容 |
|---|---|
| G1 版本落点 | 1.0.12 已提交 → 在 `41e374d`（1.0.12 release commit）补追溯 tag `v1.0.12`，并在 tag annotation 记录"商店包构建于脏工作区、对应提交无法证明"；本次工作全部落 **1.0.13**，tag `v1.0.13` 打在最终发布提交上；合并 `release/1.0.11` → `main` |
| G2 CHANGELOG | 恢复 1.0.12 段为 HEAD 版本（不重写已发布历史）；新增 1.0.13 段：许可证一次性化 + 重启提示、输入健壮性、UX 修复、工程改动分开写；断言数按最终测试 |
| G3 README / 隐私页 / FAQ | 版本号、许可证描述、购买后重启、Troubleshooting（如何退出、Disable All、杀软拦截、管理员窗口、日志仅 Debug）、64-bit、`add_to_startup.ps1` 的 `-ExecutionPolicy Bypass`/`-Path` 说明、legacy 链接改固定 `releases/download/v1.0.4/...` |
| G4 发布证据 | `docs/releases/1.0.13-verification.md`：commit SHA、包 SHA256、verify 结果、WACK `OVERALL_RESULT`、人工冒烟记录、**Not Verified 清单**（真实购买/试用到期、Store flight 崩溃观察、打包进程内托盘退出）；补 `artifacts/1.0.13.0/verify` 与 `wack`（本地生成，gitignore 不入库）。新增 `packaging/install-dev.ps1` / `uninstall-dev.ps1`（`Add-AppxPackage -AllowUnsigned`，需 Developer Mode）作为侧载冒烟前置工具；**Store 提交/认证是人工步骤，不在本方案范围**（与 2026-12-08 spec 的 Non-goals 一致） |
| G5 LICENSE | 增加 `Copyright (c) 2026 Hank Li` 一行（保留 2017 Marvin Lehmann）；README 说明 matreshka15 = Hank Li |
| G6 仓库卫生 | 提交 `docs/superpowers/`（spec+plan）；修正旧 plan 的 `bin\Release\x64` 路径笔误；`tools/diagnose_drag.py` 的"需要管理员权限"错误归因；清理 `MouseFix/*.obj` 残留 |
| G7 中英同步 | README / CHANGELOG / 隐私页中英逐段对齐；统一术语（Smart Drag / 拖拽保护） |

---

## 11. 明确不做 / 非目标（含理由）

| 项 | 理由 |
|---|---|
| H1 横向滚轮 `WM_MOUSEHWHEEL` 过滤 | 要扩按钮模型/阈值 UI；产品承诺的"滚轮"是垂直滚轮；收益低 |
| H2 钩子看门狗（检测被系统摘钩并自动重装） | 误报与重装抖动风险 > 实际收益；本次只加 Debug 诊断，不改行为 |
| H3 持久化许可证状态（离线保持 EXPIRED/TRIAL） | 能堵离线白用，但会让"已购买且离线启动"的用户被误锁；对一个 $2.99 工具不划算。维持 fail-open，写进文档 |
| H4 状态机重构 / 事件队列重写 | 风险高、收益低；D4 决策：最小增补 |
| H5 遥测 / 崩溃上报 | 违反产品隐私承诺 |
| H6 应用内"重启"按钮 | MSIX 下自启会丢包身份，反而把状态变成 UNKNOWN；只在文案上引导重启 |
| H7 时间戳/钩子架构大改 | 无必要 |
| H8 `GetAsyncKeyState` 对账恢复（覆盖 UAC 安全桌面丢 UP） | 需要定时对账 + 连续采样去抖，误补 UP 风险与测试成本不低；本期用会话恢复覆盖锁屏/休眠，安全桌面列为已知限制。若 Store flight 后发现 UAC 场景高频，再立项 |

---

## 12. 实施顺序、工作量与里程碑

| 阶段 | 工作项 | 人日 | 依赖 |
|---|---|---|---|
| 0 | A 许可证一次性化 | 1.0 | — |
| 0 | E 测试基建（假时钟、注入完成点、模块纳入、去 flaky、registry skip） | 2.0 | — |
| 0 | E 覆盖补齐 + 测试 runner | 1.0 | E 基建 |
| 1 | B1 退出顺序、B3 单实例、B4 守卫 | 0.6 | — |
| 1 | B2 会话/电源恢复 + C2 恢复函数 | 0.8 | E 基建 |
| 1 | D1/D2/D4/D5 托盘文案与提示 | 1.2 | E 基建 |
| 1 | D3 评价弹窗时机 | 0.4 | E 基建 |
| 2 | C1 延迟释放门控（TDD） | 1.2 | E 基建 |
| 2 | C3 注入失败补偿（TDD） | 0.4 | C1 |
| 3 | F1/F2/F5 构建闸、x86 裁剪、小项 | 1.4 | — |
| 3 | F3/F4 版本校验、防脏树、CI 接线 | 0.6 | F1 |
| 3 | G 发布文档/证据/打包/追溯 tag | 2.2 | 全部 |
| 3 | 最终验证（20 次 flake、三配置构建、打包冒烟、tag） | 0.5 | G |
| **合计** | | **~13.3 人日** | |

**里程碑（单版本发布）**
- M1（Wave 0 完成）：测试底座就绪（假时钟、注入点、去 flaky、覆盖补齐）。
- M2（Wave 1/2 完成）：用户可见缺陷与核心时序缺陷全部修完，测试钉住。
- M3（Wave 3 完成）：/W4+/WX 全绿、发布证据齐备、`v1.0.13` tag + 候选包，可提交 Store。

> 本方案不分两次发版：所有工作并入 1.0.13，只有一个发布门（M3）。

---

## 13. 验收清单（每个发布前）

**自动**
- [ ] `build_test.bat` 编译 0 警告；测试 `Result: N/N passed`、退出码 0；连续 20 次无 flake。
- [ ] Debug|x64、Release|x64、Release|ARM64 在 /W4 /WX 下构建通过。
- [ ] `tools/check_versions.py` 通过；`git status --porcelain` 为空。
- [ ] CI 全部绿（单测、Debug/Release 构建、打包、verify）。

**打包版人工冒烟（Windows 10/11，WER LocalDumps 开）**
- [ ] 托盘菜单连续开关 20+ 次：无崩溃、无新 dump、图标在。
- [ ] 弹气球后重启 explorer.exe：图标恢复。
- [ ] 试用/过期：运行中购买 → 重启 → 过滤恢复、菜单状态正确；气球文案含"重启"。
- [ ] 启动后 1s 内点退出：进程 1s 内退出，无卡顿。
- [ ] 锁屏/解锁、管理员窗口前台（非 UAC 安全桌面）拖拽：不出现"按钮粘住"。
  - 备注：UAC 安全桌面/Ctrl+Alt+Del 内丢 UP 不在本期自动恢复范围（§11 H8），证据文件里注明。
- [ ] 管理员窗口前台：点击/滚轮过滤仍工作，拖拽释放被放行。
- [ ] 退出瞬间重新启动（10 次）：不出现"静默无反应"。
- [ ] 英文系统下试用菜单文案完整（无截断）。
- [ ] 注销/关机：设置已保存，下次启动状态正确。

**发布证据**
- [ ] `docs/releases/1.0.13-verification.md` 含 commit SHA、包 SHA256、verify、WACK、冒烟记录、Not Verified 清单。
- [ ] `v1.0.13` tag 指向发布提交（并在 `41e374d` 补 `v1.0.12` 追溯 tag）；README/CHANGELOG/MSIX 版本一致。

**提交前验证边界（Not Verified，必须记录而不是假装验证过）**
- 真实购买/试用到期的状态迁移（需要 Store 身份/flight）。
- 原 0xC0000005 崩溃在侧载包中不可复现；只能靠 Store flight 观察无新 dump。
- 打包进程内托盘退出（需要真实商店包身份；1.0.11 测试计划已记为未验证）。

---

## 14. 风险与回滚

| 风险 | 缓解 | 回滚 |
|---|---|---|
| C1 改核心状态机引入回归 | 先做 E 的假时钟/注入点；C1 单独任务、TDD；打包冒烟放在合并前 | 单任务 commit 回滚 |
| /WX 后 SDK 升级红 | 单文件 `#pragma warning` 例外并注释原因 | 临时关 /WX |
| 许可证一次性化后转化下降 | 气球+菜单灰项+README/FAQ 三处提示 | 不适用（产品决策已定） |
| 会话恢复补 UP 造成多余事件 | UP 幂等；只对非 IDLE 按钮补 | 关掉会话处理即可 |
| 重新打包遗漏 WACK/verify | F4 门禁 + §13 清单 | 重新打包 |
| 版本落点 | 1.0.12 已提交 → 只补追溯 tag；1.0.13 从当前工作区继续开发 | 发布任务核对版本一致性脚本 |

---

## 15. 已确认的决策（2026-12-09）

1. **版本落点**：1.0.12 已提交商店 → 本次全部落 **1.0.13**；1.0.12 只补追溯 tag。计划止于"已验证的本地包 + 证据 + tag"；Partner Center 提交与认证等待是人工步骤，不进计划。
2. **发布节奏**：**全部并入一版 1.0.13**，不设中期发布门。
3. **工程闸门范围**：**全仓 /W4+/WX**；**x86 移出默认构建**（sln 配置保留，README 改 64 位），CI 保留 x86 编译门可选。

## 16. 下一步

已批准，按 superpowers 流程进入 `superpowers:writing-plans`：
1. 产出 `docs/superpowers/plans/2026-12-09-mousefix-1.0.13.md`（逐任务 TDD、每任务独立提交、含 Review Focus）。
2. 选择执行方式：subagent-driven（每任务新 agent 实现 + 独立 review）或 native（本会话逐任务实现 + 最后统一 review）。

> 本文件是设计/方案，不是实施计划；批准前不改产品代码。
