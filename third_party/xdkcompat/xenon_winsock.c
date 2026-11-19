/* What the Xbox 360 XDK leaves out of Winsock.
 *
 * socket() will not choose a protocol from the type, and select() does not
 * always report a socket that finished connecting.
 *
 * WSAEnumNetworkEvents needs the pairing WSAEventSelect made, so callers go
 * through bj_xdk_event_select to record it. Enumerating resets the event, as
 * the real call does, or every later wait returns at once.
 */
#define BJ_XDK_WINSOCK_IMPL 1

#include <winsock2.h>
#include <string.h>

#define MAX_ARMED 64

typedef struct ArmedSocket {
    SOCKET   s;
    WSAEVENT event;
    long     mask;
} ArmedSocket;

static ArmedSocket      g_armed[MAX_ARMED];
static int              g_armedCount;
static CRITICAL_SECTION g_lock;
static LONG             g_lockState;

/* No init hook to hang this on: the first caller can be any worker thread. */
static void Lock(void)
{
    if (InterlockedCompareExchange(&g_lockState, 1, 0) == 0) {
        InitializeCriticalSection(&g_lock);
        InterlockedExchange(&g_lockState, 2);
    }
    while (InterlockedCompareExchange(&g_lockState, 2, 2) != 2) {
        Sleep(0);
    }
    EnterCriticalSection(&g_lock);
}

static void Unlock(void)
{
    LeaveCriticalSection(&g_lock);
}

static ArmedSocket* Find(SOCKET s)
{
    int i;
    for (i = 0; i < g_armedCount; ++i) {
        if (g_armed[i].s == s) return &g_armed[i];
    }
    return 0;
}

int WSAAPI bj_xdk_event_select(SOCKET s, WSAEVENT event, long mask)
{
    ArmedSocket* slot;

    Lock();
    slot = Find(s);
    if (mask == 0) {
        if (slot) *slot = g_armed[--g_armedCount];
    } else if (slot) {
        slot->event = event;
        slot->mask  = mask;
    } else if (g_armedCount < MAX_ARMED) {
        slot = &g_armed[g_armedCount++];
        slot->s     = s;
        slot->event = event;
        slot->mask  = mask;
    }
    Unlock();

    return WSAEventSelect(s, event, mask);
}

int WSAAPI WSAEnumNetworkEvents(SOCKET s, WSAEVENT event,
                                LPWSANETWORKEVENTS out)
{
    fd_set         readable, writable, failed;
    struct timeval now;
    ArmedSocket*   slot;
    long           mask;
    long           fired = 0;

    if (!out) {
        WSASetLastError(WSAEFAULT);
        return SOCKET_ERROR;
    }
    memset(out, 0, sizeof(*out));

    Lock();
    slot = Find(s);
    if (slot) {
        mask = slot->mask;
        if (!event) event = slot->event;
    } else {
        mask = 0;
    }
    Unlock();

    if (!mask) return 0;

    FD_ZERO(&readable);
    FD_ZERO(&writable);
    FD_ZERO(&failed);
    FD_SET(s, &readable);
    FD_SET(s, &writable);
    FD_SET(s, &failed);
    now.tv_sec  = 0;
    now.tv_usec = 0;

    if (bj_xdk_select(0, &readable, &writable, &failed, &now) > 0) {
        if (FD_ISSET(s, &readable)) {
            fired |= mask & (FD_READ | FD_ACCEPT | FD_CLOSE);
        }
        if (FD_ISSET(s, &writable)) {
            fired |= mask & (FD_WRITE | FD_CONNECT);
        }
        if (FD_ISSET(s, &failed)) {
            fired |= mask & (FD_CLOSE | FD_CONNECT);
        }
    }

    out->lNetworkEvents = fired;
    if (event) WSAResetEvent(event);
    return 0;
}

/* Undocumented, and the reason a socket this console opens without it
 * connects to nothing: the stack encrypts what it sends and drops what comes
 * back, reporting success the whole way. Bypassing security at XNetStartup
 * is not enough, every socket has to say so as well. The original Xbox
 * answers WSAENOPROTOOPT and needs only the startup flag.
 */
#define BJ_SO_UNENCRYPTED 0x5801

SOCKET WSAAPI bj_xdk_socket(int family, int type, int protocol)
{
    SOCKET s;

    /* This stack will not pick a protocol from the type the way every other
     * one does, and answers a zero with a socket that never connects.
     */
    if (protocol == 0) {
        if      (type == SOCK_STREAM) protocol = IPPROTO_TCP;
        else if (type == SOCK_DGRAM)  protocol = IPPROTO_UDP;
    }

    s = socket(family, type, protocol);
    if (s == INVALID_SOCKET) return s;

#if defined(_XENON)
    {
        BOOL plain = TRUE;
        setsockopt(s, SOL_SOCKET, BJ_SO_UNENCRYPTED,
                   (const char*)&plain, sizeof(plain));
    }
#endif

    /* Room for a segment to land at line rate. curl has no option for this
     * and the default is small enough to cost throughput on a stream.
     */
    if (type == SOCK_STREAM) {
        int receiveBuffer = 256 * 1024;
        setsockopt(s, SOL_SOCKET, SO_RCVBUF,
                   (const char*)&receiveBuffer, sizeof(receiveBuffer));
    }
    return s;
}

/* A connected socket answers getpeername; one still in progress does not.
 * That is the question select was asked, so asking it directly is the same
 * answer by another route. A socket whose send buffer happens to be full is
 * reported writable here when it would not be, and the write that follows
 * returns WSAEWOULDBLOCK, which every caller already handles.
 */
int WSAAPI bj_xdk_select(int nfds, fd_set* readable, fd_set* writable,
                         fd_set* failed, const struct timeval* timeout)
{
    fd_set      asked;
    int         ready;
    unsigned    i;

    if (!writable || writable->fd_count == 0) {
        return select(nfds, readable, writable, failed, timeout);
    }

    asked = *writable;
    ready = select(nfds, readable, writable, failed, timeout);
    if (ready < 0) return ready;

    for (i = 0; i < asked.fd_count; ++i) {
        const SOCKET s = asked.fd_array[i];
        struct sockaddr_in peer;
        int                length = sizeof(peer);

        if (FD_ISSET(s, writable)) continue;
        if (failed && FD_ISSET(s, failed)) continue;
        if (getpeername(s, (struct sockaddr*)&peer, &length) != 0) continue;

        FD_SET(s, writable);
        ++ready;
    }

    return ready;
}

/* No ioctl beyond the handful winsockx.h names. Reporting failure is what
 * callers already handle: they ask for a tuning hint and carry on without it.
 */
int WSAAPI WSAIoctl(SOCKET s, DWORD code, LPVOID in, DWORD inLen,
                    LPVOID out, DWORD outLen, LPDWORD written,
                    LPVOID overlapped, LPVOID completion)
{
    (void)s; (void)code; (void)in; (void)inLen; (void)out; (void)outLen;
    (void)written; (void)overlapped; (void)completion;
    WSASetLastError(WSAEOPNOTSUPP);
    return SOCKET_ERROR;
}

/* --------------------------------------------------------------------- DNS */

#define MAX_RESOLVED 8

typedef struct Resolved {
    struct hostent entry;
    IN_ADDR        addresses[MAX_RESOLVED];
    char*          list[MAX_RESOLVED + 1];
    char           name[256];
} Resolved;

static DWORD g_resolvedSlot = TLS_OUT_OF_INDEXES;
static LONG  g_resolvedState;

/* hostent is returned by pointer and the caller reads it before asking
 * again, so one per thread is what the original promises too.
 */
static Resolved* ResolvedForThread(void)
{
    Resolved* slot;

    if (InterlockedCompareExchange(&g_resolvedState, 1, 0) == 0) {
        g_resolvedSlot = TlsAlloc();
        InterlockedExchange(&g_resolvedState, 2);
    }
    while (InterlockedCompareExchange(&g_resolvedState, 2, 2) != 2) {
        Sleep(0);
    }
    if (g_resolvedSlot == TLS_OUT_OF_INDEXES) return 0;

    slot = (Resolved*)TlsGetValue(g_resolvedSlot);
    if (!slot) {
        slot = (Resolved*)calloc(1, sizeof(Resolved));
        TlsSetValue(g_resolvedSlot, slot);
    }
    return slot;
}

struct hostent* WSAAPI gethostbyname(const char* name)
{
    Resolved* slot;
    XNDNS*    dns = 0;
    DWORD     deadline;
    int       count, i;

    if (!name) {
        WSASetLastError(WSAEFAULT);
        return 0;
    }

    slot = ResolvedForThread();
    if (!slot) {
        WSASetLastError(WSAENOBUFS);
        return 0;
    }

    /* XNet answers asynchronously and reports WSAEINPROGRESS until it is
     * done, so the wait is here rather than in the caller.
     */
    if (XNetDnsLookup(name, 0, &dns) != 0 || !dns) {
        WSASetLastError(WSAHOST_NOT_FOUND);
        return 0;
    }

    deadline = GetTickCount() + 5000;
    while (dns->iStatus == WSAEINPROGRESS && GetTickCount() < deadline) {
        Sleep(20);
    }

    if (dns->iStatus != 0 || dns->cina <= 0) {
        XNetDnsRelease(dns);
        WSASetLastError(WSAHOST_NOT_FOUND);
        return 0;
    }

    count = dns->cina < MAX_RESOLVED ? dns->cina : MAX_RESOLVED;
    for (i = 0; i < count; ++i) {
        slot->addresses[i] = dns->aina[i];
        slot->list[i] = (char*)&slot->addresses[i];
    }
    slot->list[count] = 0;
    XNetDnsRelease(dns);

    strncpy(slot->name, name, sizeof(slot->name) - 1);
    slot->name[sizeof(slot->name) - 1] = '\0';

    slot->entry.h_name      = slot->name;
    slot->entry.h_aliases   = &slot->list[count];
    slot->entry.h_addrtype  = AF_INET;
    slot->entry.h_length    = sizeof(IN_ADDR);
    slot->entry.h_addr_list = slot->list;
    return &slot->entry;
}

/* The console has no message table, so callers fall back to their own text. */
DWORD WINAPI FormatMessageW(DWORD flags, LPCVOID source, DWORD messageId,
                            DWORD languageId, LPWSTR buffer, DWORD size,
                            va_list* arguments)
{
    (void)flags; (void)source; (void)messageId; (void)languageId;
    (void)arguments;
    if (buffer && size) buffer[0] = L'\0';
    return 0;
}
