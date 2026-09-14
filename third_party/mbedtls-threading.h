/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Appended to mbedTLS's own config through MBEDTLS_USER_CONFIG_FILE.
 *
 * Butter and Jelly fetches over HTTPS from four worker threads at once:
 * artwork while the API is being asked something, playback reporting while
 * a page loads. Mbed TLS 3.6 keeps the PSA key store, which its TLS 1.3
 * code path uses for every handshake, in globals that are only locked when
 * MBEDTLS_THREADING_C is on. Without it two handshakes at the same moment
 * can leave that store inconsistent, and the request comes back as
 * PSA_ERROR_CORRUPTION_DETECTED, which reaches the viewer as an SSL error
 * reading "this is a bug in the library".
 *
 * This has to be visible to curl as well as to mbedTLS: turning it on adds
 * mutex members to structures both of them handle.
 */

#pragma once

#define MBEDTLS_THREADING_C
#define MBEDTLS_THREADING_PTHREAD
