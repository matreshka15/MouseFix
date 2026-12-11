#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#include "../core/mouse_hook.h"

/* Pure formatting helpers for the About and statistics windows: thousand
   grouping, percentage allocation, the button-source line, the About version
   line and the fixed-English diagnostics text. No window or shared state is
   touched, so every locale/language case can be unit tested. */

/* Snapshot the About window renders into the diagnostics text. */
typedef struct
{
    const wchar_t *version;          /* "1.0.15" */
    const wchar_t *channel;          /* fixed English: "Microsoft Store" / "Portable" */
    const wchar_t *arch;             /* "x64" / "ARM64" / "x86" */
    const wchar_t *windows_version;  /* "10.0.22631" */
    const wchar_t *preset;           /* "Default (50ms)" etc. (fixed English) */
    const wchar_t *license;          /* "Full" / "Trial (7 days left)" / "Expired" / "Unknown" */
    bool filtering_enabled;
    uint64_t cumulative_total;
    uint32_t session_total;
    uint32_t type_counts[3];         /* bounce, drag, wheel (DebounceBlockType order) */
    uint32_t button_counts[MOUSE_BUTTON_COUNT];
} UiDiagnostics;

/* Format an integer with the locale's thousands grouping. locale_name == NULL
   asks for the user's display locale; the diagnostics text passes
   LOCALE_NAME_INVARIANT so the support text always groups with commas.
   Returns false and clears out when the value does not fit. */
bool ui_format_count(wchar_t *out, size_t cap, uint64_t value, const wchar_t *locale_name);

/* Format "N" plus the locale's percent symbol (LOCALE_SPERCENT, falling back
   to "%"). Returns false and clears out when the result does not fit. */
bool ui_format_percent(wchar_t *out, size_t cap, uint32_t percent, const wchar_t *locale_name);

/* Build the About window's feedback mailto: URL from the app version:
   "mailto:<support email>?subject=MouseFix%20<version>%20feedback", where
   the address comes from MOUSEFIX_SUPPORT_EMAIL (src/utils/contact_info.h).
   A NULL or empty version omits the version token, so the subject becomes
   "MouseFix%20feedback". The address and subject are fixed English (Spec
   D11) and the version is only ever "major.minor.patch", so no other
   escaping is needed. Returns false and clears out when the URL does not
   fit. */
bool ui_format_support_mail_url(wchar_t *out, size_t cap, const wchar_t *version);

/* Split 100 percentage points across parts by largest remainder: floor first,
   then hand out the leftover points by descending remainder and ascending
   index. A non-zero total always sums to 100. The supported count is 1..8
   (the statistics window passes 3); an out-of-range count, a NULL parts array
   or a zero total leaves every output zero. A NULL out_percent or a
   non-positive count writes nothing. */
void ui_compute_shares(const uint32_t *parts, int count, uint32_t *out_percent);

/* "Left 800 · Wheel 386 · ...": non-zero counts only, descending count then
   ascending button index, button names from loc_button_name(). An all-zero set
   returns false with an empty string. */
bool ui_format_button_source(wchar_t *out, size_t cap, const uint32_t counts[MOUSE_BUTTON_COUNT],
                             const wchar_t *locale_name);

/* Format the About version line through the caller-localized format string
   (LOC_ABOUT_VERSION_FMT, e.g. "版本 %s · %s" / "Version %s · %s"), which has
   exactly two %s slots: version then channel. This module adds no prefix or
   separator of its own. */
bool ui_format_version_line(wchar_t *out, size_t cap, const wchar_t *format, const wchar_t *version,
                            const wchar_t *channel);

/* Fixed-English support text, one line per detail, CRLF line endings, numbers
   grouped invariantly. This is the one place UI-localized wording is
   deliberately not used (Spec §7). */
bool ui_format_diagnostics(wchar_t *out, size_t cap, const UiDiagnostics *diag);
