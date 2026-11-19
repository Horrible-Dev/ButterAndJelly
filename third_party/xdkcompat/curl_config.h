/* curl's configuration for the Xbox consoles, in place of running configure.
 *
 * Read instead of config-win32.h, which assumes getaddrinfo, a certificate
 * store, IPv6 and a message table. CURL_WINDOWS_UWP is what makes the rest
 * fit: curl's name for a Windows without LoadLibrary, GetVersionEx or the
 * environment, which is close enough to a console that every path it picks
 * is the working one.
 *
 * Verbose strings stay in, at about fifty kilobytes. They are the difference
 * between a report that says "timed out" and one that says which step did.
 */
#ifndef OXDK_CURL_CONFIG_H
#define OXDK_CURL_CONFIG_H

#define CURL_OS "xbox"
#define PACKAGE_NAME "curl"
#define VERSION "8.11.1"

#define CURL_WINDOWS_UWP 1
#define _WIN32_WINNT 0x0501

#define USE_MBEDTLS 1

/* The XDK has no message table for these, so FormatMessage answers nothing
 * and curl falls back to its own text. See third_party/xdkcompat/winsock2.h.
 */
#define MB_ERR_INVALID_CHARS 0x00000008
#define WC_ERR_INVALID_CHARS 0x00000080

#define HAVE_SOCKET 1
#define HAVE_SELECT 1
#define HAVE_RECV 1
#define HAVE_SEND 1
#define HAVE_CLOSESOCKET 1
#define HAVE_IOCTLSOCKET 1
#define HAVE_IOCTLSOCKET_FIONBIO 1
#define HAVE_STRUCT_TIMEVAL 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1
#define HAVE_LOCALE_H 1
#define HAVE_SETLOCALE 1
#define HAVE_SIGNED_TIME_T 1
#define STDC_HEADERS 1

/* The XDK's CRT has no ssize_t, and this ABI is 32-bit. */
#define ssize_t int

#define RECV_TYPE_ARG1 SOCKET
#define RECV_TYPE_ARG2 char *
#define RECV_TYPE_ARG3 int
#define RECV_TYPE_ARG4 int
#define RECV_TYPE_RETV int

#define SEND_TYPE_ARG1 SOCKET
#define SEND_QUAL_ARG2 const
#define SEND_TYPE_ARG2 char *
#define SEND_TYPE_ARG3 int
#define SEND_TYPE_ARG4 int
#define SEND_TYPE_RETV int

#define SIZEOF_INT 4
#define SIZEOF_LONG 4
#define SIZEOF_SHORT 2
#define SIZEOF_SIZE_T 4
#define SIZEOF_OFF_T 4
#define SIZEOF_TIME_T 4
#define SIZEOF_CURL_OFF_T 8

/* Protocols this client never speaks, and features it does without: cookies
 * because core/seerr.cpp carries the session itself, mime because nothing is
 * uploaded, socketpair because there is none to make.
 */
#define CURL_DISABLE_ALTSVC 1
#define CURL_DISABLE_COOKIES 1
#define CURL_DISABLE_DICT 1
#define CURL_DISABLE_FILE 1
#define CURL_DISABLE_FORM_API 1
#define CURL_DISABLE_FTP 1
#define CURL_DISABLE_GOPHER 1
#define CURL_DISABLE_HSTS 1
#define CURL_DISABLE_IMAP 1
#define CURL_DISABLE_LDAP 1
#define CURL_DISABLE_LDAPS 1
#define CURL_DISABLE_LIBCURL_OPTION 1
#define CURL_DISABLE_MIME 1
#define CURL_DISABLE_MQTT 1
#define CURL_DISABLE_NETRC 1
#define CURL_DISABLE_NTLM 1
#define CURL_DISABLE_POP3 1
#define CURL_DISABLE_PROXY 1
#define CURL_DISABLE_RTSP 1
#define CURL_DISABLE_SMB 1
#define CURL_DISABLE_SMTP 1
#define CURL_DISABLE_SOCKETPAIR 1
#define CURL_DISABLE_TELNET 1
#define CURL_DISABLE_TFTP 1

#endif
