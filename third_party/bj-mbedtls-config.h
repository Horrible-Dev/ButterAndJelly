/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Appended to mbedTLS's own config through MBEDTLS_USER_CONFIG_FILE.
 *
 * Mbed TLS 3.6 keeps the PSA key store, which every TLS 1.3 handshake
 * touches, in globals locked only under MBEDTLS_THREADING_C. This client
 * handshakes from several worker threads at once, and without it two at the
 * same moment corrupt that store: the request comes back as
 * PSA_ERROR_CORRUPTION_DETECTED, which the viewer reads as an SSL error
 * saying "this is a bug in the library".
 *
 * curl must see this too: it adds mutex members to shared structures.
 */

#pragma once

#define MBEDTLS_THREADING_C

#if defined(_XBOX)

/* No pthreads, no filesystem the library should touch, and no entropy source
 * it knows about. Each of these is answered in src/platform/tls_xdk.cpp.
 */
#define MBEDTLS_THREADING_ALT
#define MBEDTLS_NO_PLATFORM_ENTROPY
#define MBEDTLS_ENTROPY_HARDWARE_ALT
#define MBEDTLS_PLATFORM_MS_TIME_ALT

/* The XDK's time() does not answer usefully, and certificate dates are the
 * first thing chain verification asks about: a time it cannot convert is a
 * fatal error before any certificate is even looked at.
 */
#define MBEDTLS_PLATFORM_TIME_ALT

/* Certificates are read by the program and handed over as a buffer, so the
 * library needs no files of its own. Its persistent key store would want
 * them, and nothing here asks for persistent keys.
 */
#undef MBEDTLS_FS_IO
#undef MBEDTLS_PSA_ITS_FILE_C
#undef MBEDTLS_PSA_CRYPTO_STORAGE_C

/* Sockets and timers come from curl, which brought its own. */
#undef MBEDTLS_NET_C
#undef MBEDTLS_TIMING_C

#else

#define MBEDTLS_THREADING_PTHREAD

#endif
