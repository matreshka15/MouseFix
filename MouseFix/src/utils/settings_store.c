#include "settings_store.h"
#include "../core/settings_migration.h"
#include <strsafe.h>

typedef enum
{
    VALUE_MISSING,
    VALUE_OK,
    VALUE_BAD
} ValueResult;

static ValueResult read_dword(HKEY key, const wchar_t *name, DWORD *value)
{
    DWORD data = 0;
    DWORD type = 0;
    DWORD size = sizeof(data);
    LONG result = RegQueryValueExW(key, name, NULL, &type,
                                   (BYTE *)&data, &size);
    if (result == ERROR_FILE_NOT_FOUND)
        return VALUE_MISSING;
    if (result != ERROR_SUCCESS || type != REG_DWORD || size != sizeof(data))
        return VALUE_BAD;

    *value = data;
    return VALUE_OK;
}

static ValueResult read_qword(HKEY key, const wchar_t *name, uint64_t *value)
{
    uint64_t data = 0;
    DWORD type = 0;
    DWORD size = sizeof(data);
    LONG result = RegQueryValueExW(key, name, NULL, &type,
                                   (BYTE *)&data, &size);
    if (result == ERROR_FILE_NOT_FOUND)
        return VALUE_MISSING;
    if (result != ERROR_SUCCESS || type != REG_QWORD || size != sizeof(data))
        return VALUE_BAD;

    *value = data;
    return VALUE_OK;
}

static DWORD write_dword(HKEY key, const wchar_t *name, DWORD value)
{
    return (DWORD)RegSetValueExW(key, name, 0, REG_DWORD,
                                 (const BYTE *)&value, sizeof(value));
}

static DWORD write_qword(HKEY key, const wchar_t *name, uint64_t value)
{
    return (DWORD)RegSetValueExW(key, name, 0, REG_QWORD,
                                 (const BYTE *)&value, sizeof(value));
}

static void remember_error(DWORD *first_error, DWORD error)
{
    if (*first_error == ERROR_SUCCESS && error != ERROR_SUCCESS)
        *first_error = error;
}

bool settings_load(HKEY key, SettingsData *data)
{
    if (!key || !data)
        return false;

    bool ok = true;
    DWORD value = 0;

    bool legacy_present = false;
    bool legacy_enabled = false;
    ValueResult legacy = read_dword(key, L"HybridHeuristic", &value);
    if (legacy == VALUE_OK)
    {
        legacy_present = true;
        legacy_enabled = value != 0;
    }
    else if (legacy == VALUE_BAD)
    {
        ok = false;
    }

    uint64_t qvalue = 0;
    ValueResult cumulative = read_qword(key, L"CumulativeBlocks", &qvalue);
    if (cumulative == VALUE_OK)
        data->cumulative_blocks = qvalue;
    else if (cumulative == VALUE_BAD)
        ok = false;

    ValueResult review = read_dword(key, L"ReviewPrompted", &value);
    if (review == VALUE_OK)
        data->review_prompted = value != 0;
    else if (review == VALUE_BAD)
        ok = false;

    ValueResult trial = read_dword(key, L"TrialExpiredNotified", &value);
    if (trial == VALUE_OK)
        data->trial_expired_notified = value != 0;
    else if (trial == VALUE_BAD)
        ok = false;

    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        wchar_t name[64];

        StringCchPrintfW(name, ARRAYSIZE(name), L"Btn%d_Threshold", i);
        ValueResult threshold = read_dword(key, name, &value);
        if (threshold == VALUE_OK)
        {
            if (value >= 1 && value <= 200)
                data->buttons[i].threshold_ms = value;
            else
                ok = false;
        }
        else if (threshold == VALUE_BAD)
        {
            ok = false;
        }

        StringCchPrintfW(name, ARRAYSIZE(name), L"Btn%d_Enabled", i);
        ValueResult enabled = read_dword(key, name, &value);
        if (enabled == VALUE_OK)
            data->buttons[i].monitored = value != 0;
        else if (enabled == VALUE_BAD)
            ok = false;

        StringCchPrintfW(name, ARRAYSIZE(name), L"Btn%d_SmartDrag", i);
        ValueResult smart = read_dword(key, name, &value);
        bool has_per_button = smart == VALUE_OK;
        if (smart == VALUE_BAD)
            ok = false;

        data->buttons[i].smart_drag_enabled =
            settings_resolve_smart_drag(has_per_button,
                                        has_per_button && value != 0,
                                        legacy_present,
                                        legacy_enabled,
                                        i == MOUSE_BUTTON_LEFT);
    }

    return ok;
}

bool settings_save(HKEY key, const SettingsData *data)
{
    if (!key || !data)
        return false;

    DWORD first_error = ERROR_SUCCESS;
    bool all_smart_drag_written = true;

    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        wchar_t name[64];

        StringCchPrintfW(name, ARRAYSIZE(name), L"Btn%d_Threshold", i);
        remember_error(&first_error,
                       write_dword(key, name, data->buttons[i].threshold_ms));

        StringCchPrintfW(name, ARRAYSIZE(name), L"Btn%d_Enabled", i);
        remember_error(&first_error,
                       write_dword(key, name, data->buttons[i].monitored ? 1u : 0u));

        StringCchPrintfW(name, ARRAYSIZE(name), L"Btn%d_SmartDrag", i);
        DWORD smart_error =
            write_dword(key, name, data->buttons[i].smart_drag_enabled ? 1u : 0u);
        remember_error(&first_error, smart_error);
        if (smart_error != ERROR_SUCCESS)
            all_smart_drag_written = false;
    }

    if (all_smart_drag_written)
    {
        LONG deleted = RegDeleteValueW(key, L"HybridHeuristic");
        if (deleted != ERROR_SUCCESS && deleted != ERROR_FILE_NOT_FOUND)
            remember_error(&first_error, (DWORD)deleted);
    }

    remember_error(&first_error,
                   write_qword(key, L"CumulativeBlocks", data->cumulative_blocks));
    remember_error(&first_error,
                   write_dword(key, L"ReviewPrompted", data->review_prompted ? 1u : 0u));
    remember_error(&first_error,
                   write_dword(key, L"TrialExpiredNotified", data->trial_expired_notified ? 1u : 0u));

    LONG deleted_install = RegDeleteValueW(key, L"InstallTime");
    if (deleted_install != ERROR_SUCCESS && deleted_install != ERROR_FILE_NOT_FOUND)
        remember_error(&first_error, (DWORD)deleted_install);

    if (first_error != ERROR_SUCCESS)
    {
        SetLastError(first_error);
        return false;
    }
    return true;
}
