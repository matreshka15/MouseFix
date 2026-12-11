#include "ui_format.h"

#include <limits.h>
#include <stdarg.h>
#include <string.h>
#include <windows.h>
#include <strsafe.h>

#include "../core/debouncer.h"
#include "../utils/contact_info.h"
#include "../utils/localization.h"

/* The one list separator the UI uses (Spec §11.6). */
#define UI_SEPARATOR L" · "
/* Windows clipboard line ending (Spec §7). */
#define UI_DIAG_EOL L"\r\n"
/* Largest part count ui_compute_shares supports; the UI only ever passes 3. */
#define UI_SHARE_MAX 8
/* Enough for 20 digits of uint64 plus the terminator, with room to spare. */
#define UI_NUMBER_CAP 32

/* UiDiagnostics.type_counts is a fixed [3] array and the diagnostics text
   prints exactly those three DebounceBlockType classes. A typedef-sized char
   array makes any drift a compile-time error without requiring C11
   _Static_assert (localization.c uses the same MSVC-compatible trick). */
typedef char ui_diag_type_counts_match_debouncer[
    (sizeof(((const UiDiagnostics *)0)->type_counts) / sizeof(uint32_t) ==
     (size_t)DEBOUNCE_BLOCK_TYPE_COUNT)
        ? 1
        : -1];

static bool fail_with_empty(wchar_t *out, size_t cap)
{
    if (out && cap > 0)
        out[0] = L'\0';
    return false;
}

/* Plain decimal digits; GetNumberFormatEx adds the grouping. */
static bool format_uint64(uint64_t value, wchar_t *out, size_t cap)
{
    if (!out || cap == 0)
        return false;

    if (FAILED(StringCchPrintfW(out, cap, L"%I64u", value)))
        return fail_with_empty(out, cap);
    return true;
}

/* Parse LOCALE_SGROUPING ("3;0") into the NUMBERFMTW encoding: one 4-bit
   group size per field, and a 0 field repeats the previous size (so "3;0"
   becomes 3, meaning groups of three). */
static UINT parse_grouping(const wchar_t *grouping)
{
    UINT encoded = 0;
    int shift = 0;
    int i = 0;
    while (grouping[i] != L'\0' && shift < 32)
    {
        UINT size = 0;
        bool any = false;
        while (grouping[i] >= L'0' && grouping[i] <= L'9')
        {
            size = size * 10u + (UINT)(grouping[i] - L'0');
            any = true;
            i++;
        }
        if (!any)
            break;
        encoded |= (size & 0xFu) << shift;
        shift += 4;
        if (grouping[i] == L';')
            i++;
        else
            break;
    }
    return encoded;
}

/* NUMBERFMTW that groups with the locale's own separators and writes no
   decimal digits (GetNumberFormatEx's NULL format adds two decimals). */
static bool make_number_format(const wchar_t *locale, NUMBERFMTW *format, wchar_t *decimal,
                               size_t decimal_cap, wchar_t *thousand, size_t thousand_cap)
{
    memset(format, 0, sizeof(*format));
    format->NumDigits = 0;
    format->LeadingZero = 0;
    format->lpDecimalSep = decimal;
    format->lpThousandSep = thousand;

    if (GetLocaleInfoEx(locale, LOCALE_SDECIMAL, decimal, (int)decimal_cap) <= 0)
        return false;
    if (GetLocaleInfoEx(locale, LOCALE_STHOUSAND, thousand, (int)thousand_cap) <= 0)
        return false;

    wchar_t grouping[12];
    if (GetLocaleInfoEx(locale, LOCALE_SGROUPING, grouping, (int)ARRAYSIZE(grouping)) <= 0)
        return false;

    format->Grouping = parse_grouping(grouping);
    return true;
}

bool ui_format_count(wchar_t *out, size_t cap, uint64_t value, const wchar_t *locale_name)
{
    if (!out || cap == 0)
        return false;

    out[0] = L'\0';

    wchar_t digits[UI_NUMBER_CAP];
    if (!format_uint64(value, digits, ARRAYSIZE(digits)))
        return false;

    const wchar_t *locale = locale_name ? locale_name : LOCALE_NAME_USER_DEFAULT;
    wchar_t decimal[8];
    wchar_t thousand[8];
    NUMBERFMTW format;
    if (!make_number_format(locale, &format, decimal, ARRAYSIZE(decimal), thousand, ARRAYSIZE(thousand)))
        return fail_with_empty(out, cap);

    int cch_out = (cap > (size_t)INT_MAX) ? INT_MAX : (int)cap;
    if (GetNumberFormatEx(locale, 0, digits, &format, out, cch_out) <= 0)
        return fail_with_empty(out, cap);
    return true;
}

bool ui_format_percent(wchar_t *out, size_t cap, uint32_t percent, const wchar_t *locale_name)
{
    if (!ui_format_count(out, cap, percent, locale_name))
        return false;

    const wchar_t *locale = locale_name ? locale_name : LOCALE_NAME_USER_DEFAULT;
    wchar_t symbol[8];
    int symbol_len = GetLocaleInfoEx(locale, LOCALE_SPERCENT, symbol, (int)ARRAYSIZE(symbol));
    const wchar_t *suffix = (symbol_len > 0 && symbol[0] != L'\0') ? symbol : L"%";

    if (FAILED(StringCchCatW(out, cap, suffix)))
        return fail_with_empty(out, cap);
    return true;
}

/* Fixed-English feedback destination (Spec D11): the version token and the
   fixed spaces are percent-encoded; the version itself is only
   "major.minor.patch" and never needs escaping. */
#define UI_SUPPORT_MAIL_PREFIX L"mailto:" MOUSEFIX_SUPPORT_EMAIL L"?subject=MouseFix"

bool ui_format_support_mail_url(wchar_t *out, size_t cap, const wchar_t *version)
{
    if (!out || cap == 0)
        return false;

    out[0] = L'\0';

    HRESULT result;
    if (version && version[0] != L'\0')
        result = StringCchPrintfW(out, cap, UI_SUPPORT_MAIL_PREFIX L"%%20%s%%20feedback", version);
    else
        result = StringCchCopyW(out, cap, UI_SUPPORT_MAIL_PREFIX L"%20feedback");

    if (FAILED(result))
        return fail_with_empty(out, cap);
    return true;
}

void ui_compute_shares(const uint32_t *parts, int count, uint32_t *out_percent)
{
    if (!out_percent || count <= 0)
        return;

    if (!parts || count > UI_SHARE_MAX)
    {
        memset(out_percent, 0, (size_t)count * sizeof(out_percent[0]));
        return;
    }

    uint64_t total = 0;
    for (int i = 0; i < count; i++)
        total += parts[i];

    if (total == 0)
    {
        memset(out_percent, 0, (size_t)count * sizeof(out_percent[0]));
        return;
    }

    uint64_t remainders[UI_SHARE_MAX];
    uint32_t assigned = 0;
    for (int i = 0; i < count; i++)
    {
        uint64_t scaled = (uint64_t)parts[i] * 100u;
        out_percent[i] = (uint32_t)(scaled / total);
        remainders[i] = scaled % total;
        assigned += out_percent[i];
    }

    /* Hand out the leftover points by descending remainder; ascending index
       wins a tie because the search only moves on a strictly larger value. */
    bool used[UI_SHARE_MAX] = {false};
    uint32_t leftover = 100u - assigned;
    for (uint32_t step = 0; step < leftover; step++)
    {
        int best = -1;
        for (int i = 0; i < count; i++)
        {
            if (used[i])
                continue;
            if (best < 0 || remainders[i] > remainders[best])
                best = i;
        }
        if (best < 0)
            break;
        used[best] = true;
        out_percent[best] += 1u;
    }
}

typedef const wchar_t *(*UiButtonNameFn)(int button);

/* Fixed English button names for the support text (Spec §7). */
static const wchar_t *diagnostics_button_name(int button)
{
    static const wchar_t *const names[MOUSE_BUTTON_COUNT] = {
        L"Left", L"Right", L"Middle", L"Side 1", L"Side 2", L"Wheel"};
    if (button < 0 || button >= MOUSE_BUTTON_COUNT)
        return L"";
    return names[button];
}

/* "Name count<separator>Name count..." for the non-zero buttons only:
   descending count, ascending button index for ties. An all-zero set yields
   an empty string (not a failure). */
static bool format_button_list(wchar_t *out, size_t cap, const uint32_t counts[MOUSE_BUTTON_COUNT],
                               const wchar_t *locale_name, const wchar_t *separator,
                               UiButtonNameFn name_of)
{
    if (!out || cap == 0 || !counts || !name_of)
        return false;

    out[0] = L'\0';

    int order[MOUSE_BUTTON_COUNT];
    int count = 0;
    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        if (counts[i] != 0)
            order[count++] = i;
    }

    /* Insertion sort: stable for equal counts, so the index order is kept. */
    for (int i = 1; i < count; i++)
    {
        int key = order[i];
        int j = i - 1;
        while (j >= 0 && counts[order[j]] < counts[key])
        {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = key;
    }

    for (int i = 0; i < count; i++)
    {
        wchar_t number[UI_NUMBER_CAP];
        if (!ui_format_count(number, ARRAYSIZE(number), counts[order[i]], locale_name))
            return fail_with_empty(out, cap);

        wchar_t item[64];
        if (FAILED(StringCchPrintfW(item, ARRAYSIZE(item), L"%s %s", name_of(order[i]), number)))
            return fail_with_empty(out, cap);

        if (i > 0 && FAILED(StringCchCatW(out, cap, separator)))
            return fail_with_empty(out, cap);
        if (FAILED(StringCchCatW(out, cap, item)))
            return fail_with_empty(out, cap);
    }

    return true;
}

bool ui_format_button_source(wchar_t *out, size_t cap, const uint32_t counts[MOUSE_BUTTON_COUNT],
                             const wchar_t *locale_name)
{
    if (!format_button_list(out, cap, counts, locale_name, UI_SEPARATOR, loc_button_name))
        return fail_with_empty(out, cap);
    if (out[0] == L'\0')
        return fail_with_empty(out, cap);
    return true;
}

bool ui_format_version_line(wchar_t *out, size_t cap, const wchar_t *format, const wchar_t *version,
                            const wchar_t *channel)
{
    if (!out || cap == 0 || !format || !version || !channel)
        return fail_with_empty(out, cap);

    if (FAILED(StringCchPrintfW(out, cap, format, version, channel)))
        return fail_with_empty(out, cap);
    return true;
}

/* Append one formatted diagnostics line to the growing buffer. */
static bool diag_append(wchar_t *out, size_t cap, const wchar_t *format, ...)
{
    size_t used = wcslen(out);
    if (used >= cap)
        return false;

    va_list args;
    va_start(args, format);
    HRESULT hr = StringCchVPrintfW(out + used, cap - used, format, args);
    va_end(args);
    return SUCCEEDED(hr);
}

bool ui_format_diagnostics(wchar_t *out, size_t cap, const UiDiagnostics *diag)
{
    if (!out || cap == 0 || !diag)
        return fail_with_empty(out, cap);

    out[0] = L'\0';

    const wchar_t *version = diag->version ? diag->version : L"";
    const wchar_t *channel = diag->channel ? diag->channel : L"";
    const wchar_t *arch = diag->arch ? diag->arch : L"";
    const wchar_t *windows_version = diag->windows_version ? diag->windows_version : L"";
    const wchar_t *preset = diag->preset ? diag->preset : L"";
    const wchar_t *license = diag->license ? diag->license : L"";
    const wchar_t *filtering = diag->filtering_enabled ? L"on" : L"off";

    wchar_t session[UI_NUMBER_CAP];
    wchar_t cumulative[UI_NUMBER_CAP];
    wchar_t type_counts[3][UI_NUMBER_CAP];
    wchar_t buttons[256];

    if (!ui_format_count(session, ARRAYSIZE(session), diag->session_total, LOCALE_NAME_INVARIANT))
        goto fail;
    if (!ui_format_count(cumulative, ARRAYSIZE(cumulative), diag->cumulative_total, LOCALE_NAME_INVARIANT))
        goto fail;
    for (int i = 0; i < 3; i++)
    {
        if (!ui_format_count(type_counts[i], ARRAYSIZE(type_counts[i]), diag->type_counts[i],
                             LOCALE_NAME_INVARIANT))
            goto fail;
    }
    if (!format_button_list(buttons, ARRAYSIZE(buttons), diag->button_counts, LOCALE_NAME_INVARIANT,
                            L", ", diagnostics_button_name))
        goto fail;

    if (!diag_append(out, cap, L"MouseFix %s" UI_DIAG_EOL, version))
        goto fail;
    if (!diag_append(out, cap, L"Channel: %s" UI_DIAG_EOL, channel))
        goto fail;
    if (!diag_append(out, cap, L"Arch: %s" UI_DIAG_EOL, arch))
        goto fail;
    if (!diag_append(out, cap, L"Windows: %s" UI_DIAG_EOL, windows_version))
        goto fail;
    if (!diag_append(out, cap, L"Filtering: %s" UI_DIAG_EOL, filtering))
        goto fail;
    if (!diag_append(out, cap, L"Preset: %s" UI_DIAG_EOL, preset))
        goto fail;
    if (!diag_append(out, cap, L"Session blocked: %s" UI_DIAG_EOL, session))
        goto fail;
    if (!diag_append(out, cap, L"Cumulative blocked: %s" UI_DIAG_EOL, cumulative))
        goto fail;
    if (!diag_append(out, cap, L"By type: bounce %s, drag %s, wheel %s" UI_DIAG_EOL, type_counts[0],
                     type_counts[1], type_counts[2]))
        goto fail;
    if (buttons[0] != L'\0')
    {
        if (!diag_append(out, cap, L"By button: %s" UI_DIAG_EOL, buttons))
            goto fail;
    }
    else
    {
        if (!diag_append(out, cap, L"By button: none" UI_DIAG_EOL))
            goto fail;
    }
    if (!diag_append(out, cap, L"License: %s", license))
        goto fail;

    return true;

fail:
    return fail_with_empty(out, cap);
}
