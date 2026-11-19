/* ws2tcpip.h for the Xbox 360 XDK: nothing beyond winsock2.h exists here.
 * getaddrinfo and inet_ntop are absent on purpose, so callers fall back to
 * gethostbyname and their own formatting.
 */
#ifndef OXDK360_COMPAT_WS2TCPIP_H
#define OXDK360_COMPAT_WS2TCPIP_H
#include <winsock2.h>
#endif
