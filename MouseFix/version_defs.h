#ifndef MOUSEFIX_VERSION_DEFS_H
#define MOUSEFIX_VERSION_DEFS_H

/* Single source of truth for the version and product name. version.h includes
   this for C code; MouseFix.rc includes it directly so the executable's
   version resource cannot drift from the About menu. */
#define APP_VERSION_MAJOR 1
#define APP_VERSION_MINOR 0
#define APP_VERSION_PATCH 12

/* APP_VERSION_STRING is derived from the numbers above so a version bump is a
   one-line edit. Two steps because # stringifies before its argument expands;
   rc.exe concatenates the adjacent string literals the same way C does. */
#define APP_VERSION_STRINGIFY_(x) #x
#define APP_VERSION_STRINGIFY(x) APP_VERSION_STRINGIFY_(x)
#define APP_VERSION_STRING APP_VERSION_STRINGIFY(APP_VERSION_MAJOR) "." APP_VERSION_STRINGIFY(APP_VERSION_MINOR) "." APP_VERSION_STRINGIFY(APP_VERSION_PATCH)

#define APP_NAME "MouseFix"
#define APP_AUTHOR "CodingTech"

#endif
