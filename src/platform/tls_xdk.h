// SPDX-License-Identifier: GPL-2.0-or-later

// What mbedTLS cannot find for itself on an Xbox: locks, entropy and a clock.

#pragma once

namespace bj {

// Call once, before curl_global_init. Installs the lock callbacks mbedTLS
// needs before its first handshake.
void XdkTlsInit();

}
