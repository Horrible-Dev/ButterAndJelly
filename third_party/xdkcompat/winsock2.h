/* winsock2.h for the Xbox 360 XDK: winsockx.h, plus the gaps.
 *
 * Leave AF_INET6 undefined. Code that tests for it to choose between a
 * platform inet_pton and its own then reads this stack correctly.
 */
#ifndef OXDK360_COMPAT_WINSOCK2_H
#define OXDK360_COMPAT_WINSOCK2_H

#include <xtl.h>
#include <winsockx.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef SO_KEEPALIVE
#define SO_KEEPALIVE 0x0008
#endif

#ifndef IOC_VENDOR
#define IOC_IN       0x80000000
#define IOC_VENDOR   0x18000000
#define _WSAIOW(x,y) (IOC_IN|(x)|(y))
#endif

struct hostent {
    char*  h_name;
    char** h_aliases;
    short  h_addrtype;
    short  h_length;
    char** h_addr_list;
};
#define h_addr h_addr_list[0]

struct hostent* WSAAPI gethostbyname(const char* name);

/* The stack has the event API itself, all but the one call that says which
 * socket woke: WSAEnumNetworkEvents. Standing in for it needs to know which
 * event a socket was armed on, which is why WSAEventSelect goes through here
 * on its way to xnet's.
 */
typedef HANDLE WSAEVENT;
#define WSA_INVALID_EVENT     ((WSAEVENT)0)
#define WSA_WAIT_EVENT_0      0
#define WSA_WAIT_TIMEOUT      258L
#define WSA_WAIT_FAILED       ((DWORD)-1)
#define WSA_INFINITE          0xFFFFFFFF

#define FD_READ_BIT     0
#define FD_WRITE_BIT    1
#define FD_OOB_BIT      2
#define FD_ACCEPT_BIT   3
#define FD_CONNECT_BIT  4
#define FD_CLOSE_BIT    5
#define FD_MAX_EVENTS   6
#define FD_READ         (1 << FD_READ_BIT)
#define FD_WRITE        (1 << FD_WRITE_BIT)
#define FD_OOB          (1 << FD_OOB_BIT)
#define FD_ACCEPT       (1 << FD_ACCEPT_BIT)
#define FD_CONNECT      (1 << FD_CONNECT_BIT)
#define FD_CLOSE        (1 << FD_CLOSE_BIT)

typedef struct _WSANETWORKEVENTS {
    long lNetworkEvents;
    int  iErrorCode[FD_MAX_EVENTS];
} WSANETWORKEVENTS, FAR* LPWSANETWORKEVENTS;

WSAEVENT WSAAPI WSACreateEvent(void);
BOOL     WSAAPI WSACloseEvent(WSAEVENT event);
BOOL     WSAAPI WSASetEvent(WSAEVENT event);
BOOL     WSAAPI WSAResetEvent(WSAEVENT event);
int      WSAAPI WSAEventSelect(SOCKET s, WSAEVENT event, long mask);
DWORD    WSAAPI WSAWaitForMultipleEvents(DWORD count, const WSAEVENT* events,
                                         BOOL waitAll, DWORD timeoutMs,
                                         BOOL alertable);

int WSAAPI bj_xdk_event_select(SOCKET s, WSAEVENT event, long mask);
int WSAAPI WSAEnumNetworkEvents(SOCKET s, WSAEVENT event,
                                LPWSANETWORKEVENTS out);

/* This stack will not pick a protocol for itself: socket() wants IPPROTO_TCP
 * or IPPROTO_UDP named outright and fails on the zero that means "whatever
 * suits the type" everywhere else. bj_xdk_socket fills it in.
 */
SOCKET WSAAPI bj_xdk_socket(int family, int type, int protocol);

/* This stack does not always report a socket that finished connecting as
 * writable, which leaves anything waiting that way waiting until it gives
 * up. bj_xdk_select runs the real select and then asks the sockets that were
 * asked about for writing whether they are connected after all.
 */
int WSAAPI bj_xdk_select(int nfds, fd_set* readable, fd_set* writable,
                         fd_set* failed, const struct timeval* timeout);

#ifndef BJ_XDK_WINSOCK_IMPL
#define WSAEventSelect bj_xdk_event_select
#define select         bj_xdk_select
#define socket         bj_xdk_socket
#endif

/* No ioctl beyond the handful winsockx.h names, so this reports failure and
 * lets the caller carry on without whatever it was asking for.
 */
int WSAAPI WSAIoctl(SOCKET s, DWORD code, LPVOID in, DWORD inLen,
                    LPVOID out, DWORD outLen, LPDWORD written,
                    LPVOID overlapped, LPVOID completion);

#ifdef __cplusplus
}
#endif

#endif
