/* tchar.h for the Xbox 360 XDK. The title is built narrow, so TCHAR is char. */
#ifndef OXDK360_COMPAT_TCHAR_H
#define OXDK360_COMPAT_TCHAR_H

#include <string.h>

typedef char TCHAR;
#define TEXT(x)     x
#define _T(x)       x
#define _tcslen     strlen
#define _tcscpy     strcpy
#define _tcscat     strcat
#define _tcspbrk    strpbrk
#define _tcsrchr    strrchr
#define _tcschr     strchr
#define _tcscmp     strcmp

#endif
