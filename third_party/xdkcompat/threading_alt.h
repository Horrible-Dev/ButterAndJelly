/* mbedTLS's MBEDTLS_THREADING_ALT hook. A critical section rather than
 * bj::Mutex, because mbedTLS includes this from C. Mutexes arrive zeroed,
 * so "ready" catches a lock before init or a second free.
 */
#ifndef OXDK_MBEDTLS_THREADING_ALT_H
#define OXDK_MBEDTLS_THREADING_ALT_H

#include <xtl.h>

typedef struct mbedtls_threading_mutex_t {
    CRITICAL_SECTION section;
    int              ready;
} mbedtls_threading_mutex_t;

#endif
