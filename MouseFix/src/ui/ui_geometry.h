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

typedef struct
{
    RECT window;
    RECT label;
    RECT edit;
    RECT ok;
    RECT cancel;
} InputBoxLayout;

static inline InputBoxLayout ui_make_input_box_layout(UINT dpi)
{
    InputBoxLayout layout;
    if (dpi == 0)
        dpi = 96;

    int scale = (int)dpi;
    layout.window.left = 0;
    layout.window.top = 0;
    layout.window.right = MulDiv(320, scale, 96);
    layout.window.bottom = MulDiv(160, scale, 96);

    layout.label.left = MulDiv(20, scale, 96);
    layout.label.top = MulDiv(20, scale, 96);
    layout.label.right = MulDiv(300, scale, 96);
    layout.label.bottom = MulDiv(40, scale, 96);

    layout.edit.left = MulDiv(20, scale, 96);
    layout.edit.top = MulDiv(50, scale, 96);
    layout.edit.right = MulDiv(300, scale, 96);
    layout.edit.bottom = MulDiv(75, scale, 96);

    layout.ok.left = MulDiv(80, scale, 96);
    layout.ok.top = MulDiv(90, scale, 96);
    layout.ok.right = MulDiv(150, scale, 96);
    layout.ok.bottom = MulDiv(120, scale, 96);

    layout.cancel.left = MulDiv(160, scale, 96);
    layout.cancel.top = MulDiv(90, scale, 96);
    layout.cancel.right = MulDiv(230, scale, 96);
    layout.cancel.bottom = MulDiv(120, scale, 96);
    return layout;
}
