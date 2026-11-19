// SPDX-License-Identifier: GPL-2.0-or-later

// The alt hooks named by third_party/bj-mbedtls-config.h.

#include "tls_xdk.h"

#include <xtl.h>
#include <cstring>

#include "core/log.h"

#include <mbedtls/entropy.h>
#include <mbedtls/platform_time.h>
#include <mbedtls/threading.h>

// Not declared by winsockx.h.
extern "C" INT WINAPI XNetRandom(BYTE* buffer, UINT bytes);

namespace {

void MutexInit(mbedtls_threading_mutex_t* mutex)
{
    if (!mutex) return;
    InitializeCriticalSection(&mutex->section);
    mutex->ready = 1;
}

void MutexFree(mbedtls_threading_mutex_t* mutex)
{
    if (!mutex || !mutex->ready) return;
    DeleteCriticalSection(&mutex->section);
    mutex->ready = 0;
}

int MutexLock(mbedtls_threading_mutex_t* mutex)
{
    if (!mutex || !mutex->ready) return MBEDTLS_ERR_THREADING_BAD_INPUT_DATA;
    EnterCriticalSection(&mutex->section);
    return 0;
}

int MutexUnlock(mbedtls_threading_mutex_t* mutex)
{
    if (!mutex || !mutex->ready) return MBEDTLS_ERR_THREADING_BAD_INPUT_DATA;
    LeaveCriticalSection(&mutex->section);
    return 0;
}

mbedtls_time_t XdkTime(mbedtls_time_t* store)
{
    const unsigned long long kEpochDelta = 116444736000000000ULL;

    FILETIME ft;
    std::memset(&ft, 0, sizeof(ft));
    GetSystemTimeAsFileTime(&ft);

    const unsigned long long ticks =
        ((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;

    mbedtls_time_t seconds = 0;
    if (ticks > kEpochDelta) {
        seconds = (mbedtls_time_t)((ticks - kEpochDelta) / 10000000ULL);
    }
    if (store) *store = seconds;
    return seconds;
}

}

namespace bj {

void XdkTlsInit()
{
    static bool done = false;
    if (done) return;
    done = true;
    mbedtls_threading_set_alt(MutexInit, MutexFree, MutexLock, MutexUnlock);
    mbedtls_platform_set_time(XdkTime);

    // A wrong clock rejects every certificate, and mbedTLS never says so.
    SYSTEMTIME utc;
    std::memset(&utc, 0, sizeof(utc));
    GetSystemTime(&utc);
    LOGF("[tls] console clock reads %04u-%02u-%02u %02u:%02u UTC",
         utc.wYear, utc.wMonth, utc.wDay, utc.wHour, utc.wMinute);
}

}

extern "C" {

int mbedtls_hardware_poll(void* data, unsigned char* output, size_t length,
                          size_t* written)
{
    (void)data;
    if (XNetRandom(output, (UINT)length) != 0) {
        return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    }
    *written = length;
    return 0;
}

// GetTickCount wraps after 49 days, and mbedTLS compares two readings.
mbedtls_ms_time_t mbedtls_ms_time(void)
{
    static DWORD last = 0;
    static mbedtls_ms_time_t wraps = 0;

    const DWORD now = GetTickCount();
    if (now < last) wraps += (mbedtls_ms_time_t)1 << 32;
    last = now;
    return wraps + now;
}

}
