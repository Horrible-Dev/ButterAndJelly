/* windows.h for the Xbox 360 XDK, which spells it xtl.h, plus the few
 * declarations portable code expects to find here and the XDK omits.
 */
#ifndef OXDK360_COMPAT_WINDOWS_H
#define OXDK360_COMPAT_WINDOWS_H

#include <xtl.h>
#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef LANG_NEUTRAL
#define LANG_NEUTRAL 0x00
#endif

#define FORMAT_MESSAGE_IGNORE_INSERTS 0x00000200
#define FORMAT_MESSAGE_FROM_SYSTEM    0x00001000

DWORD WINAPI FormatMessageW(DWORD flags, LPCVOID source, DWORD messageId,
                            DWORD languageId, LPWSTR buffer, DWORD size,
                            va_list* arguments);

#ifdef __cplusplus
}
#endif

#endif
