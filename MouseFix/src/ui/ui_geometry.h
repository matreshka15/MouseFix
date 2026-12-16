#pragma once

#include <stdbool.h>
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

/* About window layout, in CLIENT coordinates and with dpi == 96 as the
   reference. window.right/window.bottom are the client width/height; the
   window module derives the outer size with AdjustWindowRectEx.

   The client is 460x188 (full/unknown license) or 460x214 (trial/expired,
   which adds the trial line). The footer separator stays at H-84, i.e. 104px
   and 130px at 96 DPI in this compact client (124px/150px in the 208/234
   client the window used before): compacting removes the 20px of dead space
   that used to sit between the top block and the footer, while the top block
   (icon/name/version/trial) keeps its y and the footer rows keep their
   offsets from the bottom edge: the button row is H-52..H-24 and the
   copyright owns the H-20..H-5 row below it. No button width can ever
   overlap the copyright, which starts 4px below the button row.

   buttons[] is filled left-to-right in array order: buttons[0] is the
   leftmost and buttons[button_count-1] the rightmost. With the store button
   visible (show_store, trial/expired only) button_count is 3 and the buttons
   right-to-left are store, issues, copy, i.e. buttons[2] is store, buttons[1]
   is issues and buttons[0] is copy. Without it button_count is 2:
   buttons[0] (copy) and buttons[1] (issues) are placed right-aligned and
   buttons[2] stays empty, so the issues button is the rightmost one.
   button_widths[i] is the already-measured pixel width of buttons[i] (text
   width + 28, min 75, measured at the current DPI), so it is not scaled here.
   A NULL button_widths or a non-positive button_count leaves every button
   rect empty; trial == false leaves the trial rect empty. dpi == 0 is read
   as 96. All other values are MulDiv(v, dpi, 96). */
typedef struct
{
    RECT window;            /* client size; right/bottom are width/height */
    RECT icon, name, version, trial;
    RECT footer_separator, copyright;
    RECT buttons[3];        /* left-to-right: copy, issues, store (store empty when hidden) */
} AboutLayout;

static inline AboutLayout ui_make_about_layout(UINT dpi, bool trial, const int *button_widths, int button_count)
{
    AboutLayout layout;
    int scale;
    int width, height;
    int margin, gap, button_top, button_bottom;
    int right;
    int count;
    int i;

    if (dpi == 0)
        dpi = 96;
    scale = (int)dpi;

    width = MulDiv(460, scale, 96);
    height = MulDiv(trial ? 214 : 188, scale, 96);
    margin = MulDiv(24, scale, 96);
    gap = MulDiv(8, scale, 96);
    button_top = height - MulDiv(52, scale, 96);
    button_bottom = button_top + MulDiv(28, scale, 96);

    SetRect(&layout.window, 0, 0, width, height);
    SetRect(&layout.icon, MulDiv(24, scale, 96), MulDiv(19, scale, 96),
            MulDiv(56, scale, 96), MulDiv(51, scale, 96));
    SetRect(&layout.name, MulDiv(68, scale, 96), MulDiv(14, scale, 96),
            width - margin, MulDiv(14, scale, 96) + MulDiv(22, scale, 96));
    SetRect(&layout.version, MulDiv(68, scale, 96), MulDiv(39, scale, 96),
            width - margin, MulDiv(39, scale, 96) + MulDiv(16, scale, 96));
    if (trial)
    {
        SetRect(&layout.trial, MulDiv(24, scale, 96), MulDiv(70, scale, 96),
                width - margin, MulDiv(70, scale, 96) + MulDiv(16, scale, 96));
    }
    else
    {
        SetRectEmpty(&layout.trial);
    }
    SetRect(&layout.footer_separator, MulDiv(1, scale, 96), height - MulDiv(84, scale, 96),
            width - MulDiv(1, scale, 96), height - MulDiv(84, scale, 96) + MulDiv(1, scale, 96));
    SetRect(&layout.copyright, MulDiv(24, scale, 96), height - MulDiv(20, scale, 96),
            width - margin, height - MulDiv(20, scale, 96) + MulDiv(15, scale, 96));

    /* Buttons are placed from the right edge leftwards: buttons[count-1] is
       the rightmost one. A NULL widths array or a non-positive count leaves
       every button rect empty. */
    count = (button_widths == NULL) ? 0 : button_count;
    if (count > 3)
        count = 3;
    if (count < 0)
        count = 0;
    right = width - margin;
    for (i = 0; i < 3; i++)
        SetRectEmpty(&layout.buttons[i]);
    for (i = count - 1; i >= 0; i--)
    {
        int button_width = button_widths[i] > 0 ? button_widths[i] : 0;
        SetRect(&layout.buttons[i], right - button_width, button_top, right, button_bottom);
        right -= button_width + gap;
    }
    return layout;
}

/* Statistics window layout, in CLIENT coordinates with dpi == 96 as the
   reference. window.right/window.bottom are the client width/height.
   key_lines is the measured line count of the key-source text (1 or 2,
   clamped to that range); it only changes window.bottom, the keys_text
   height and the footer y. reset_button_width is the already-measured pixel
   width of the reset button, so it is not scaled here. With empty == true the
   window is the compact empty state: type rows, bar, key-source text and the
   reset row are empty rects and why_label stays empty too (the window module
   draws the notice at the fixed Spec 5.1 position). dpi == 0 is read as 96;
   every other value is MulDiv(v, dpi, 96). */
typedef struct
{
    RECT window;            /* client size; right/bottom are width/height */
    RECT session_label, session_value, cumulative;
    RECT bar;               /* y=96, height=8 */
    RECT why_label;
    RECT type_dot[3], type_label[3], type_desc[3], type_count[3], type_percent[3];
    RECT keys_label, keys_text;
    RECT footer_separator, reset_button, reset_note;
} StatsLayout;

static inline StatsLayout ui_make_stats_layout(UINT dpi, bool empty, int key_lines, int reset_button_width)
{
    StatsLayout layout;
    int scale;
    int width, height;
    int margin;
    int right_edge, left_edge;
    int i;

    if (dpi == 0)
        dpi = 96;
    scale = (int)dpi;
    if (key_lines < 1)
        key_lines = 1;
    if (key_lines > 2)
        key_lines = 2;
    if (reset_button_width < 0)
        reset_button_width = 0;

    width = MulDiv(470, scale, 96);
    height = MulDiv(empty ? 166 : 406 + (key_lines - 1) * 18, scale, 96);
    margin = MulDiv(24, scale, 96);
    right_edge = width - margin;
    left_edge = margin;

    /* Hidden parts of the empty state stay zeroed. */
    SetRectEmpty(&layout.bar);
    SetRectEmpty(&layout.why_label);
    for (i = 0; i < 3; i++)
    {
        SetRectEmpty(&layout.type_dot[i]);
        SetRectEmpty(&layout.type_label[i]);
        SetRectEmpty(&layout.type_desc[i]);
        SetRectEmpty(&layout.type_count[i]);
        SetRectEmpty(&layout.type_percent[i]);
    }
    SetRectEmpty(&layout.keys_label);
    SetRectEmpty(&layout.keys_text);
    SetRectEmpty(&layout.reset_button);
    SetRectEmpty(&layout.reset_note);

    SetRect(&layout.window, 0, 0, width, height);

    /* Summary block: always present, compact in the empty state. */
    SetRect(&layout.session_label, left_edge, MulDiv(20, scale, 96),
            right_edge, MulDiv(20, scale, 96) + MulDiv(15, scale, 96));
    /* 30px tall so the comma descender of the 24px font is not clipped. */
    SetRect(&layout.session_value, left_edge, MulDiv(34, scale, 96),
            right_edge, MulDiv(34, scale, 96) + MulDiv(30, scale, 96));
    SetRect(&layout.cumulative, left_edge, MulDiv(empty ? 68 : 70, scale, 96),
            right_edge, MulDiv(empty ? 68 : 70, scale, 96) + MulDiv(15, scale, 96));

    if (empty)
    {
        /* Spec 5.1 empty state: a single separator at y=96. */
        SetRect(&layout.footer_separator, MulDiv(1, scale, 96), MulDiv(96, scale, 96),
                width - MulDiv(1, scale, 96), MulDiv(96, scale, 96) + MulDiv(1, scale, 96));
        return layout;
    }

    SetRect(&layout.footer_separator, MulDiv(1, scale, 96), height - MulDiv(64, scale, 96),
            width - MulDiv(1, scale, 96), height - MulDiv(64, scale, 96) + MulDiv(1, scale, 96));

    SetRect(&layout.bar, left_edge, MulDiv(96, scale, 96),
            right_edge, MulDiv(96, scale, 96) + MulDiv(8, scale, 96));
    SetRect(&layout.why_label, left_edge, MulDiv(116, scale, 96),
            right_edge, MulDiv(116, scale, 96) + MulDiv(15, scale, 96));

    /* Three type rows, 46px apart from y=136; dot 8x8 at y+4 and the texts at
       x=40, with count/percent right aligned to W-24. */
    for (i = 0; i < 3; i++)
    {
        int row_top = MulDiv(136, scale, 96) + i * MulDiv(46, scale, 96);
        SetRect(&layout.type_dot[i], left_edge, row_top + MulDiv(4, scale, 96),
                left_edge + MulDiv(8, scale, 96), row_top + MulDiv(12, scale, 96));
        SetRect(&layout.type_label[i], MulDiv(40, scale, 96), row_top,
                right_edge, row_top + MulDiv(18, scale, 96));
        SetRect(&layout.type_desc[i], MulDiv(40, scale, 96), row_top + MulDiv(18, scale, 96),
                right_edge, row_top + MulDiv(34, scale, 96));
        SetRect(&layout.type_count[i], right_edge - MulDiv(100, scale, 96), row_top,
                right_edge, row_top + MulDiv(16, scale, 96));
        SetRect(&layout.type_percent[i], right_edge - MulDiv(100, scale, 96),
                row_top + MulDiv(18, scale, 96), right_edge, row_top + MulDiv(34, scale, 96));
    }

    SetRect(&layout.keys_label, left_edge, MulDiv(300, scale, 96),
            right_edge, MulDiv(300, scale, 96) + MulDiv(15, scale, 96));
    SetRect(&layout.keys_text, left_edge, MulDiv(316, scale, 96),
            width - MulDiv(48, scale, 96),
            MulDiv(316, scale, 96) + MulDiv(18 * key_lines, scale, 96));

    SetRect(&layout.reset_button, left_edge, height - MulDiv(52, scale, 96),
            left_edge + reset_button_width, height - MulDiv(52, scale, 96) + MulDiv(28, scale, 96));
    SetRect(&layout.reset_note, right_edge - MulDiv(140, scale, 96), height - MulDiv(40, scale, 96),
            right_edge, height - MulDiv(40, scale, 96) + MulDiv(14, scale, 96));
    return layout;
}
