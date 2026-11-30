## 🇺🇸 English

### What's Fixed

Smart Drag (Hybrid Heuristic) was causing the exact problem it was supposed to solve — dragging would randomly release mid-motion on mice with worn-out switches.

**Root causes:**
- Confirm timeout (50ms) was shorter than typical bounce intervals, so the "fix" injected mouse-up events during active drags
- Bounce down events during confirm didn't update `downTime`, causing hold time to accumulate indefinitely and trigger false Smart Drag on every subsequent up
- Implicit state tracking via boolean flags (`isBlocked`, `isDeferringRelease`) made state transitions hard to reason about

### What Changed

- Replaced boolean flags with explicit 5-state machine: `IDLE → PRESSED → DRAGGING → CONFIRMING → BLOCKED`
- Increased confirm timeout from 50ms to 150ms
- Upgraded timing precision from `GetTickCount64` (~15ms) to `QueryPerformanceCounter` (~1μs)
- Bounce down during confirm now properly resets drag state and updates timestamps

### Download

| File | Description |
|:---|:---|
| [MouseFix-x64.exe](https://github.com/matreshka15/MouseFix/releases/latest/download/MouseFix-x64.exe) | 64-bit (recommended) |
| [MouseFix-x86.exe](https://github.com/matreshka15/MouseFix/releases/latest/download/MouseFix-x86.exe) | 32-bit |

---

## 🇨🇳 中文

### 修复了什么

Smart Drag（智能拖拽保护）之前反而导致了它本该解决的问题 —— 在微动老化的鼠标上，拖拽过程中会随机松开。

**根本原因：**
- 确认超时（50ms）比典型的 bounce 间隔还短，导致"修复"反而在拖拽中途注入了松开事件
- bounce down 事件在确认期间没有更新 `downTime`，导致按住时间无限累加，后续每次 up 都误触发 Smart Drag
- 用布尔标记（`isBlocked`、`isDeferringRelease`）隐式追踪状态，状态转换难以推理

### 改动内容

- 用显式 5 状态状态机替代布尔标记：`IDLE → PRESSED → DRAGGING → CONFIRMING → BLOCKED`
- 确认超时从 50ms 延长到 150ms
- 计时精度从 `GetTickCount64`（~15ms）升级到 `QueryPerformanceCounter`（~1μs）
- bounce down 在确认期间现在能正确重置拖拽状态并更新时间戳

### 下载

| 文件 | 说明 |
|:---|:---|
| [MouseFix-x64.exe](https://github.com/matreshka15/MouseFix/releases/latest/download/MouseFix-x64.exe) | 64位（推荐） |
| [MouseFix-x86.exe](https://github.com/matreshka15/MouseFix/releases/latest/download/MouseFix-x86.exe) | 32位 |

---

*Tested on a mouse that double-clicks on single-clicks and drops files mid-drag. It now only does the double-click part.*

*在一只单击变双击、拖拽中途掉文件的鼠标上测试通过。现在只剩双击问题了。*
