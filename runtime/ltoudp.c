/* ltoudp.c - LocalTalk packets over UDP multicast.
 *
 * Written from Rob Mitchelmore's description of the protocol ("LocalTalk over
 * UDP", windswept.home.blog, 2019): UDP port 1954, group 239.192.76.84, and in each
 * datagram a 32-bit sender ID followed by one LLAP packet without its check
 * sequence. The sender ID tells our own packets, which multicast hands back to us,
 * from another program's on the same machine. */
#include "macrecomp/appletalk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define NO_SOCK INVALID_SOCKET
#define sock_close closesocket
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
typedef int sock_t;
#define NO_SOCK (-1)
#define sock_close close
#endif

#define LT_PORT  1954
#define LT_GROUP "239.192.76.84"
#define LT_MAX   603            /* LLAP header and 600 bytes of data */

static sock_t sock = NO_SOCK;
static struct sockaddr_in group;
static uint8_t sender[4];

uint32_t ltoudp_clock(void)
{
#ifdef _WIN32
    return (uint32_t)GetTickCount64();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)((uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000);
#endif
}

/* The address multicast leaves from: asked of the routing table by connecting an
 * unused socket. Without any network, this machine alone. */
static struct in_addr default_interface(void)
{
    struct sockaddr_in a;
    socklen_t n = sizeof a;
    sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
    memset(&a, 0, sizeof a);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (s != NO_SOCK) {
        if (connect(s, (struct sockaddr *)&group, sizeof group) != 0 ||
            getsockname(s, (struct sockaddr *)&a, &n) != 0)
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        sock_close(s);
    }
    return a.sin_addr;
}

int ltoudp_open(void)
{
    struct sockaddr_in any;
    struct ip_mreq join;
    const char *want = getenv("MR_LTOUDP_IF");
    int yes = 1;
    unsigned char ttl = 1, loop = 1;

    if (sock != NO_SOCK) return 0;
#ifdef _WIN32
    { WSADATA w; if (WSAStartup(MAKEWORD(2, 2), &w)) return -1; }
#endif
    memset(&group, 0, sizeof group);
    group.sin_family = AF_INET;
    group.sin_port = htons(LT_PORT);
    inet_pton(AF_INET, LT_GROUP, &group.sin_addr);
    memset(&join, 0, sizeof join);
    join.imr_multiaddr = group.sin_addr;
    if (!want || inet_pton(AF_INET, want, &join.imr_interface) != 1)
        join.imr_interface = default_interface();

    sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock == NO_SOCK) return -1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
#ifdef SO_REUSEPORT
    setsockopt(sock, SOL_SOCKET, SO_REUSEPORT, (const char *)&yes, sizeof yes);
#endif
    memset(&any, 0, sizeof any);
    any.sin_family = AF_INET;
    any.sin_port = htons(LT_PORT);
    any.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (struct sockaddr *)&any, sizeof any) != 0 ||
        setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, (const char *)&join, sizeof join) != 0 ||
        setsockopt(sock, IPPROTO_IP, IP_MULTICAST_IF, (const char *)&join.imr_interface,
                   sizeof join.imr_interface) != 0) {
        perror("ltoudp");
        ltoudp_close();
        return -1;
    }
    setsockopt(sock, IPPROTO_IP, IP_MULTICAST_TTL, (const char *)&ttl, sizeof ttl);
    setsockopt(sock, IPPROTO_IP, IP_MULTICAST_LOOP, (const char *)&loop, sizeof loop);
#ifdef _WIN32
    { u_long on = 1; ioctlsocket(sock, FIONBIO, &on); }
    { uint32_t id = (uint32_t)GetCurrentProcessId(); memcpy(sender, &id, 4); }
#else
    fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);
    {   /* unique on the whole network, so the source address need not be checked */
        FILE *f = fopen("/dev/urandom", "rb");
        uint32_t id = (uint32_t)getpid();
        if (!f || fread(sender, 1, 4, f) != 4) memcpy(sender, &id, 4);
        if (f) fclose(f);
    }
#endif
    return 0;
}

void ltoudp_close(void)
{
    if (sock != NO_SOCK) sock_close(sock);
    sock = NO_SOCK;
}

void ltoudp_send(const uint8_t *packet, int size)
{
    uint8_t b[4 + LT_MAX];
    if (sock == NO_SOCK || size < 3 || size > LT_MAX) return;
    memcpy(b, sender, 4);
    memcpy(b + 4, packet, (size_t)size);
    /* Lost like any packet on the wire if this fails; the protocols above repeat. */
    if (sendto(sock, (const char *)b, (size_t)size + 4, 0, (struct sockaddr *)&group, sizeof group) < 0) return;
}

int ltoudp_receive(uint8_t *packet, int size)
{
    uint8_t b[4 + LT_MAX];
    if (sock == NO_SOCK) return 0;
    for (;;) {
        int n = (int)recvfrom(sock, (char *)b, sizeof b, 0, NULL, NULL);
        if (n < 0) return 0;
        if (n < 4 + 3 || n - 4 > size || memcmp(b, sender, 4) == 0) continue;
        memcpy(packet, b + 4, (size_t)n - 4);
        return n - 4;
    }
}

void ltoudp_wait(int ms)
{
#ifdef _WIN32
    fd_set f;
    struct timeval t = { ms / 1000, (ms % 1000) * 1000 };
    if (sock == NO_SOCK) { Sleep((DWORD)ms); return; }
    FD_ZERO(&f);
    FD_SET(sock, &f);
    select(0, &f, NULL, NULL, &t);
#else
    struct pollfd p = { sock, POLLIN, 0 };
    poll(&p, sock != NO_SOCK, ms);
#endif
}
