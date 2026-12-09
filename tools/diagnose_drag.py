#!/usr/bin/env python3
"""
MouseFix 拖拽诊断工具
用法：先运行 MouseFix，再运行此脚本，然后用鼠标测试拖拽
"""
import ctypes
import ctypes.wintypes as wintypes
import time
import sys
from collections import deque

# Windows API
user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)

WH_MOUSE_LL = 14
HC_ACTION = 0
WM_LBUTTONDOWN = 0x0201
WM_LBUTTONUP = 0x0202
WM_MOUSEMOVE = 0x0200
LLMHF_INJECTED = 0x00000001

class MSLLHOOKSTRUCT(ctypes.Structure):
    _fields_ = [
        ("pt", wintypes.POINT),
        ("mouseData", wintypes.DWORD),
        ("flags", wintypes.DWORD),
        ("time", wintypes.DWORD),
        ("dwExtraInfo", ctypes.POINTER(ctypes.c_ulong)),
    ]

HOOKPROC = ctypes.CFUNCTYPE(ctypes.c_long, ctypes.c_int, wintypes.WPARAM, wintypes.LPARAM)

# 全局状态
events = deque(maxlen=100)
drag_state = {
    "down_time": None,
    "down_pos": None,
    "is_down": False,
    "last_up_time": None,
    "bounce_count": 0,
    "drag_started": False,
}
THRESHOLD = 50  # ms，与 MouseFix 默认一致

def get_tick_count64():
    return kernel32.GetTickCount64()

def low_level_mouse_proc(n_code, w_param, l_param):
    if n_code == HC_ACTION:
        pdata = ctypes.cast(l_param, ctypes.POINTER(MSLLHOOKSTRUCT)).contents
        is_injected = bool(pdata.flags & LLMHF_INJECTED)

        now = get_tick_count64()
        x, y = pdata.pt.x, pdata.pt.y

        event = {
            "time": now,
            "x": x,
            "y": y,
            "injected": is_injected,
            "type": None,
        }

        if w_param == WM_LBUTTONDOWN:
            event["type"] = "DOWN"
            elapsed = None
            if drag_state["last_up_time"]:
                elapsed = now - drag_state["last_up_time"]

            if elapsed is not None and elapsed <= THRESHOLD:
                drag_state["bounce_count"] += 1
                event["bounce"] = True
                event["elapsed_since_up"] = elapsed
                print(f"  ⚡ BOUNCE DOWN detected! elapsed={elapsed}ms (threshold={THRESHOLD}ms)")
            else:
                event["bounce"] = False

            drag_state["down_time"] = now
            drag_state["down_pos"] = (x, y)
            drag_state["is_down"] = True
            drag_state["drag_started"] = False

        elif w_param == WM_LBUTTONUP:
            event["type"] = "UP"
            hold_time = None
            dist = None

            if drag_state["down_time"]:
                hold_time = now - drag_state["down_time"]

            if drag_state["down_pos"]:
                dx = x - drag_state["down_pos"][0]
                dy = y - drag_state["down_pos"][1]
                dist = (dx*dx + dy*dy) ** 0.5

            event["hold_time"] = hold_time
            event["dist"] = dist

            # 检查是否会被 Smart Drag 延迟释放
            if hold_time and hold_time > 200:
                event["smart_drag_trigger"] = "holdTime > 200ms"
                print(f"  🎯 Smart Drag would trigger: holdTime={hold_time}ms > 200ms")
            elif dist and dist > 5:
                event["smart_drag_trigger"] = "dist > 5px"
                print(f"  🎯 Smart Drag would trigger: dist={dist:.1f}px > 5px")
            else:
                event["smart_drag_trigger"] = None

            drag_state["last_up_time"] = now
            drag_state["is_down"] = False

            # 检查是否是拖拽
            if hold_time and hold_time > 200 and not is_injected:
                drag_state["drag_started"] = True

        elif w_param == WM_MOUSEMOVE:
            if drag_state["is_down"] and drag_state["down_pos"]:
                dx = x - drag_state["down_pos"][0]
                dy = y - drag_state["down_pos"][1]
                dist = (dx*dx + dy*dy) ** 0.5
                if dist > 5 and not drag_state["drag_started"]:
                    drag_state["drag_started"] = True
                    hold = now - drag_state["down_time"] if drag_state["down_time"] else 0
                    print(f"  🖱️  Drag detected: dist={dist:.1f}px, hold={hold}ms")
            return user32.CallNextHookEx(None, n_code, w_param, l_param)
        else:
            return user32.CallNextHookEx(None, n_code, w_param, l_param)

        events.append(event)

        # 打印事件
        tag = "[INJ]" if is_injected else "[HW]"
        if event["type"] == "DOWN":
            bounce_tag = " ⚡BOUNCE" if event.get("bounce") else ""
            print(f"{tag} DOWN  ({x:4d},{y:4d}) t={now}{bounce_tag}")
        elif event["type"] == "UP":
            smart_tag = f" 🎯SMART_DRAG({event['smart_drag_trigger']})" if event.get("smart_drag_trigger") else ""
            inject_tag = " [WILL_INJECT_RELEASE]" if event.get("smart_drag_trigger") and not is_injected else ""
            print(f"{tag} UP    ({x:4d},{y:4d}) hold={event.get('hold_time','-')}ms dist={event.get('dist',0):.1f}px{smart_tag}{inject_tag}")

    return user32.CallNextHookEx(None, n_code, w_param, l_param)

def main():
    print("=" * 60)
    print("MouseFix 拖拽诊断工具")
    print("=" * 60)
    print(f"当前阈值: {THRESHOLD}ms (与 MouseFix 默认一致)")
    print(f"Smart Drag 条件: holdTime > 200ms 或 dist > 5px")
    print()
    print("请测试以下操作：")
    print("  1. 快速点击（不应触发 Smart Drag）")
    print("  2. 长按不移动（>200ms，应触发 Smart Drag）")
    print("  3. 按住并移动（应触发 Smart Drag）")
    print("  4. 拖拽文件（观察是否中途断开）")
    print()
    print("按 Ctrl+C 退出")
    print("-" * 60)

    # 安装钩子
    callback = HOOKPROC(low_level_mouse_proc)
    ctypes.set_last_error(0)
    hook = user32.SetWindowsHookExW(WH_MOUSE_LL, callback, None, 0)

    if not hook:
        error = ctypes.get_last_error()
        print(f"❌ 无法安装鼠标钩子（GetLastError={error}）")
        print("   低层鼠标钩子不需要管理员权限；它必须以与目标窗口相同的完整性级别运行。")
        print("   如果错误来自安全软件拦截钩子，请按上面的错误码排查（5 = ERROR_ACCESS_DENIED）。")
        sys.exit(1)

    print("✅ 钩子已安装，开始监听...")
    print()

    # 消息循环
    msg = wintypes.MSG()
    try:
        while user32.GetMessageW(ctypes.byref(msg), None, 0, 0) != 0:
            user32.TranslateMessage(ctypes.byref(msg))
            user32.DispatchMessageW(ctypes.byref(msg))
    except KeyboardInterrupt:
        pass
    finally:
        user32.UnhookWindowsHookEx(hook)

        # 打印统计
        print()
        print("=" * 60)
        print("统计：")
        print(f"  总事件数: {len(events)}")
        print(f"  Bounce 次数: {drag_state['bounce_count']}")

        downs = [e for e in events if e["type"] == "DOWN" and not e["injected"]]
        ups = [e for e in events if e["type"] == "UP" and not e["injected"]]
        smart_drags = [e for e in events if e.get("smart_drag_trigger")]

        print(f"  硬件 DOWN: {len(downs)}")
        print(f"  硬件 UP: {len(ups)}")
        print(f"  Smart Drag 触发次数: {len(smart_drags)}")

        if drag_state["bounce_count"] > 0:
            print()
            print("⚠️  检测到 Bounce！这会导致拖拽断开。")
            print("   建议：增加 debounce 阈值或修复 Smart Drag 逻辑")

if __name__ == "__main__":
    main()
