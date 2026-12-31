/* appletalk_test.c - two copies of the AppleTalk stack talking over loopback.
 *
 * The parent registers a name, answers datagrams and an ATP request; the child looks
 * the name up, exchanges datagrams and sends the request. Each has its own guest
 * memory, and a socket listener written the way 68k ones are: it reads its packet
 * through ReadPacket and ReadRest. POSIX only. */
#include "macrecomp/appletalk.h"
#include "macrecomp/m68k.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

enum { BLOCK = 0x1000, STACK = 0x8000, LISTENER = 0x9000, DONE = 0x9100, NTE = 0xA000, PB = 0xB000, BUF = 0xC000, WDS = 0xD000 };
static int got, got_size, got_skt, completions;
static uint8_t got_data[600];
static const char *who;

#define CHECK(x) do{ if(!(x)){ fprintf(stderr, "%s: line %d: %s\n", who, __LINE__, #x); exit(1); } }while(0)

static void listener(uint32_t entry)
{
    (void)entry;
    CHECK(m68k_r8(M.a[2] + 3) == 1);                    /* short header */
    got_skt = (int)m68k_r8(M.a[2] + 1 + 3 + 3);
    got_size = (int)(M.d[1] & 0xFFFF);
    M.a[3] = BUF + 0x800; SET_DW(3, 2);
    m68k_call(M.a[4]);                                  /* ReadPacket: two bytes */
    CHECK(DW(3) == 0 && DW(1) == got_size - 2 && M.z);
    SET_DW(3, 600);
    m68k_call(M.a[4] + 2);                              /* ReadRest: up to 600 */
    CHECK(DW(3) == 600 - (got_size - 2) && M.a[3] == BUF + 0x800u + (uint32_t)got_size);
    for (int i = 0; i < got_size; i++) got_data[i] = (uint8_t)m68k_r8(BUF + 0x800u + (uint32_t)i);
    got++;
    m68k_rts();
}

static void done(uint32_t entry) { (void)entry; CHECK(M.a[0] == PB); completions++; m68k_rts(); }

static int control(int driver, int code, int async)
{
    m68k_w16(PB + 24, (uint32_t)driver);
    m68k_w16(PB + 26, (uint32_t)code);
    M.a[0] = PB;
    CHECK(at_trap(async ? 0xA404 : 0xA004));
    return (int16_t)M.d[0];
}

static uint32_t pstr(uint32_t a, const char *s)
{
    m68k_w8(a++, (uint32_t)strlen(s));
    while (*s) m68k_w8(a++, (uint8_t)*s++);
    return a;
}
static void entity(uint32_t a, const char *o, const char *t) { pstr(pstr(pstr(a, o), t), "*"); }

static int send_to(uint32_t addr, int skt, const char *text)
{
    const uint32_t h = WDS + 0x100, d = WDS + 0x200;
    m68k_w16(h + 7, addr >> 16); m68k_w8(h + 11, addr >> 8); m68k_w8(h + 13, addr); m68k_w8(h + 15, 20);
    for (uint32_t i = 0; text[i]; i++) m68k_w8(d + i, (uint8_t)text[i]);
    m68k_w16(WDS, 17); m68k_w32(WDS + 2, h); m68k_w16(WDS + 6, (uint32_t)strlen(text)); m68k_w32(WDS + 8, d); m68k_w16(WDS + 12, 0);
    m68k_w8(PB + 28, (uint32_t)skt); m68k_w8(PB + 29, 0); m68k_w32(PB + 30, WDS);
    return control(-10, 246, 0);
}

static void wait_for(int *what, int n) { for (int i = 0; i < 300 && *what < n; i++) { ltoudp_wait(10); at_poll(); } CHECK(*what >= n); }

static int start(void)
{
    M.mem = calloc(1, M.memsize = 0x10000);
    SP = STACK;
    m68k_register(LISTENER, LISTENER + 2, listener);
    m68k_register(DONE, DONE + 2, done);
    if (at_start(BLOCK) != 0) return -1;
    pstr(BUF, ".MPP"); m68k_w32(PB + 18, BUF); M.a[0] = PB;
    CHECK(at_trap(0xA000) && M.d[0] == 0 && (int16_t)m68k_r16(PB + 24) == -10 && at_node());
    CHECK(m68k_r8(0x291) == 1 && m68k_r32(0x2D8) == BLOCK);
    m68k_w8(PB + 28, 0); m68k_w32(PB + 30, LISTENER);
    CHECK(control(-10, 248, 0) == 0);
    return (int)m68k_r8(PB + 28);
}

static void parent(int to_child, pid_t pid)
{
    who = "parent";
    const int skt = start();
    if (skt < 0) { printf("appletalk SKIP: no multicast here\n"); kill(pid, 9); exit(0); }
    m68k_w8(NTE + 7, (uint32_t)skt); entity(NTE + 9, "Mike", "Test Game");
    m68k_w8(PB + 28, 4); m68k_w8(PB + 29, 2); m68k_w32(PB + 30, NTE); m68k_w8(PB + 34, 1);
    CHECK(control(-10, 253, 0) == 0);                   /* register */
    CHECK(control(-10, 253, 0) == -1027);               /* twice: duplicate */
    CHECK(write(to_child, "x", 1) == 1);
    wait_for(&got, 1);
    CHECK(got_size == 5 && !memcmp(got_data, "hello", 5));
    CHECK(send_to((uint32_t)m68k_r8(BLOCK + 2) << 8 | (uint32_t)got_skt, skt, "and hello to you") == 0);
    int status = 0;
    for (int i = 0; i < 1500 && waitpid(pid, &status, WNOHANG) == 0; i++) { ltoudp_wait(10); at_poll(); }
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    entity(BUF, "mike", "test game"); m68k_w32(PB + 30, BUF);
    CHECK(control(-10, 252, 0) == 0 && control(-10, 252, 0) == -1028);     /* remove */
    printf("appletalk: OK (nodes %d and its peer)\n", at_node());
}

static void child(int from_parent)
{
    char c;
    who = "child";
    if (read(from_parent, &c, 1) != 1) exit(1);
    const int skt = start();
    CHECK(skt > 0);
    entity(BUF, "Mike", "Test Game");                   /* the parent has this name */
    m68k_w8(NTE + 7, (uint32_t)skt); entity(NTE + 9, "MIKE", "Test Game");
    m68k_w8(PB + 28, 4); m68k_w8(PB + 29, 2); m68k_w32(PB + 30, NTE); m68k_w8(PB + 34, 1);
    CHECK(control(-10, 253, 0) == -1027);
    entity(BUF, "=", "Test Game");
    m68k_w32(PB + 12, DONE); m68k_w8(PB + 28, 4); m68k_w8(PB + 29, 3); m68k_w32(PB + 30, BUF);
    m68k_w32(PB + 34, BUF + 0x100); m68k_w16(PB + 38, 0x400); m68k_w16(PB + 40, 10);
    CHECK(control(-10, 251, 1) == 0 && (int16_t)m68k_r16(PB + 16) == 1);
    wait_for(&completions, 1);
    CHECK(m68k_r16(PB + 16) == 0 && m68k_r16(PB + 42) == 1);               /* asked three times, listed once */
    CHECK(m68k_r8(BUF + 0x105) == 4 && m68k_r8(BUF + 0x106) == 'M');
    const uint32_t addr = m68k_r32(BUF + 0x100);
    CHECK(send_to(addr, skt, "hello") == 0);
    wait_for(&got, 1);
    CHECK(got_size == 16 && !memcmp(got_data, "and hello to you", 16) && got_skt == (int)(addr & 255));
    m68k_w32(PB + 30, (addr & 0xFFFFFF00u) | 77u);                           /* nobody there: ATP gives up */
    m68k_w16(PB + 34, 0); m68k_w32(PB + 40, BUF + 0x600); m68k_w8(PB + 44, 1); m68k_w8(PB + 45, 1); m68k_w8(PB + 47, 0);
    CHECK(control(-11, 255, 0) == -1096);
    m68k_w8(PB + 28, (uint32_t)skt);
    CHECK(control(-10, 247, 0) == 0 && control(-10, 247, 0) == -91);       /* close */
    exit(0);
}

int main(void)
{
    int fd[2];
    if (!getenv("MR_LTOUDP_IF")) setenv("MR_LTOUDP_IF", "127.0.0.1", 1);
    if (pipe(fd)) return 1;
    const pid_t pid = fork();
    if (pid == 0) { close(fd[1]); child(fd[0]); }
    close(fd[0]);
    parent(fd[1], pid);
    return 0;
}
