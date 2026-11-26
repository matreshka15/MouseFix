#pragma once

#include <windows.h>

/* Center a window of the given size inside a monitor work area. Pure so the
   negative-origin multi-monitor cases can be unit tested. */
static inline POINT ui_center_in_workarea(const RECT *work, int width, int height)
{
    POINT p;
    p.x = work->left + ((work->right - work->left) - width) / 2;
    p.y = work->top + ((work->bottom - work->top) - height) / 2;
    return p;
}
