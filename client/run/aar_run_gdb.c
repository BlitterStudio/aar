/*
 * The launcher owns one opt-in GDB connection for its claim. Included by
 * aar_run.c, so platform builds link the same launcher sources as before.
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <proto/bsdsocket.h>
#include <sys/filio.h>

#include "aar_gdb_rsp.c"

#define GDB_LOOPBACK 0x7f000001u
#define GDB_WAIT_TICKS 10u

static struct {
    struct Library *base;
    LONG listener;
    LONG peer;
    uint32_t peer_addr;
    uint32_t load_bias;
    struct aar_gdb_rsp rsp;
    uint8_t input[512];
    size_t input_pos;
    size_t input_end;
} gdb;

static void gdb_close(void)
{
    struct Library *SocketBase = gdb.base;

    if (!SocketBase)
        return;
    if (gdb.peer >= 0)
        CloseSocket(gdb.peer);
    if (gdb.listener >= 0)
        CloseSocket(gdb.listener);
    CloseLibrary(SocketBase);
    gdb.base = NULL;
}

/* The debug channel does not need the serving loop to make progress. Bound
 * the wait even if a platform falls over without invalidating the claim. */
static int gdb_command(void *ctx, unsigned op, uint32_t address, uint32_t arg,
                       uint8_t *data, size_t *len)
{
    AARHandle *handle = ctx;
    struct AARDebugInfo q = {0};
    unsigned ticks = 0;
    LONG rc;

    q.size = sizeof(q);
    q.op = op;
    q.address = address;
    q.arg = op == AAR_DBG_READ_MEM ? (ULONG)*len : arg;
    rc = AARDebug(handle, &q);
    if (rc != AAR_OK)
        return (int)rc;
    q.op = 0;
    q.data = data;
    q.bytes = len ? (ULONG)*len : 0;
    while ((rc = AARDebug(handle, &q)) == AAR_E_BUSY && ticks < GDB_WAIT_TICKS) {
        if (break_seen())
            return AAR_E_IO;
        Delay(1);
        ++ticks;
    }
    if (rc == AAR_E_BUSY)
        return AAR_E_TIMEDOUT;
    if (rc != AAR_OK)
        return (int)rc;
    if (len)
        *len = q.bytes;
    return (int)q.result;
}

static int gdb_begin(void)
{
    struct Library *SocketBase;
    struct sockaddr_in local = {0};
    ULONG nonblocking = 1u;
    AARStatusInfo status = {0};
    int rc;

    if (!debug_opts.gdb_port)
        return 1;
    if (AARBase->lib_Version == AAR_LIB_VERSION &&
        AARBase->lib_Revision < AAR_LIB_REVISION_DEBUG) {
        tell("aar-run: GDB needs a newer aar.library.");
        return 0;
    }
    status.size = sizeof(status);
    if (AARStatus(aar_handle, &status) != AAR_OK ||
        status.profile != AAR_PROFILE_A32 || status.load_base.hi) {
        tell("aar-run: GDB requires a loaded A32 app.");
        return 0;
    }
    gdb.load_bias = status.load_base.lo;
    gdb.peer_addr = debug_opts.gdb_peer ? debug_opts.gdb_peer : GDB_LOOPBACK;
    gdb.peer = -1;
    gdb.listener = -1;
    gdb.base = SocketBase = OpenLibrary((CONST_STRPTR)"bsdsocket.library", 3);
    if (!SocketBase) {
        tell("aar-run: GDB needs a TCP/IP stack with bsdsocket.library.");
        return 0;
    }
    local.sin_family = AF_INET;
    local.sin_port = htons(debug_opts.gdb_port);
    local.sin_addr.s_addr = htonl(debug_opts.gdb_peer ? INADDR_ANY : GDB_LOOPBACK);
    gdb.listener = socket(AF_INET, SOCK_STREAM, 0);
    if (gdb.listener < 0 ||
        IoctlSocket(gdb.listener, FIONBIO, (char *)&nonblocking) != 0 ||
        bind(gdb.listener, (struct sockaddr *)&local, sizeof(local)) != 0 ||
        listen(gdb.listener, 1) != 0) {
        printf("aar-run: cannot listen for GDB on port %u (socket error %ld).\n",
               (unsigned)debug_opts.gdb_port, (long)Errno());
        gdb_close();
        return 0;
    }
    rc = gdb_command(aar_handle, AAR_DBG_HALT, 0, 0, NULL, NULL);
    if (rc != AAR_OK) {
        printf("aar-run: runtime did not enable GDB (%d).\n", rc);
        gdb_close();
        return 0;
    }
    printf("aar-run: app will halt at entry; GDB port %u, peer %u.%u.%u.%u.\n",
           (unsigned)debug_opts.gdb_port, (unsigned)(gdb.peer_addr >> 24),
           (unsigned)((gdb.peer_addr >> 16) & 255),
           (unsigned)((gdb.peer_addr >> 8) & 255), (unsigned)(gdb.peer_addr & 255));
    return 1;
}

/* Preserve partly sent packets; feed only bytes the protocol can consume.
 * One send and one receive per serving pass bounds time spent on the socket. */
static int gdb_send(void)
{
    struct Library *SocketBase = gdb.base;
    const uint8_t *out;
    size_t len;
    LONG sent;

    out = aar_gdb_rsp_peek(&gdb.rsp, &len);
    if (!len)
        return 1;
    sent = send(gdb.peer, (void *)out, (LONG)len, 0);
    if (sent > 0) {
        aar_gdb_rsp_advance(&gdb.rsp, (size_t)sent);
        return (size_t)sent == len;
    }
    return sent < 0 && Errno() == EWOULDBLOCK ? 0 : -1;
}

static int gdb_receive(void)
{
    struct Library *SocketBase = gdb.base;
    LONG got;

    if (gdb.input_pos == gdb.input_end) {
        got = recv(gdb.peer, gdb.input, sizeof(gdb.input), 0);
        if (got <= 0)
            return got < 0 && Errno() == EWOULDBLOCK;
        gdb.input_pos = 0;
        gdb.input_end = (size_t)got;
    }
    gdb.input_pos += aar_gdb_rsp_feed(&gdb.rsp, gdb.input + gdb.input_pos,
                                     gdb.input_end - gdb.input_pos);
    return 1;
}

static void gdb_disconnect(void)
{
    int rc = gdb_command(aar_handle, AAR_DBG_DETACH, 0, 0, NULL, NULL);

    gdb_close();
    if (rc != AAR_OK) {
        say("aar-run: GDB connection lost and the app could not detach. Stopping it.");
        (void)aar_serve_stop(g_serve);
    }
}

static void gdb_step(void)
{
    struct Library *SocketBase = gdb.base;
    struct AARDebugInfo status = {0};
    int sent;

    if (!SocketBase)
        return;
    status.size = sizeof(status);
    if (AARDebug(aar_handle, &status) != AAR_OK) {
        gdb_disconnect();
        return;
    }
    if (gdb.peer < 0) {
        struct sockaddr_in remote = {0};
        struct aar_gdb_target target = {
            .ctx = aar_handle, .command = gdb_command, .caps = status.caps
        };
        ULONG nonblocking = 1;
        LONG len = sizeof(remote);
        LONG fd;

        if (!status.signal)
            return;
        fd = accept(gdb.listener, (struct sockaddr *)&remote, &len);
        if (fd < 0) {
            if (Errno() != EWOULDBLOCK)
                gdb_disconnect();
            return;
        }
        if (len < (LONG)sizeof(remote) || remote.sin_family != AF_INET ||
            ntohl(remote.sin_addr.s_addr) != gdb.peer_addr ||
            IoctlSocket(fd, FIONBIO, (char *)&nonblocking) != 0) {
            CloseSocket(fd);
            return;
        }
        gdb.peer = fd;
        CloseSocket(gdb.listener);
        gdb.listener = -1;
        aar_gdb_rsp_init(&gdb.rsp, &target, gdb.load_bias);
        aar_gdb_rsp_stop(&gdb.rsp, (uint8_t)status.signal);
    } else if (status.signal && aar_gdb_rsp_running(&gdb.rsp)) {
        aar_gdb_rsp_stop(&gdb.rsp, (uint8_t)status.signal);
    }
    sent = gdb_send();
    if (sent < 0 || (sent && !gdb_receive()))
        gdb_disconnect();
    else if (aar_gdb_rsp_finished(&gdb.rsp))
        gdb_close();
}

static void gdb_end(LONG ended)
{
    struct aar_serve_result result = {0};
    unsigned ticks;

    if (!gdb.base || gdb.peer < 0)
        return;
    result.size = sizeof(result);
    if (ended != AAR_SERVE_ENDED || aar_serve_result(g_serve, &result) != AAR_OK)
        aar_gdb_rsp_terminate(&gdb.rsp, 9); /* target disappeared */
    else if (result.end_reason == AAR_END_EXIT)
        aar_gdb_rsp_exit(&gdb.rsp, (uint8_t)result.exit_code);
    else
        aar_gdb_rsp_terminate(&gdb.rsp, result.end_reason == AAR_END_USER_FAULT ? 11 : 9);
    for (ticks = 0; ticks < GDB_WAIT_TICKS && !aar_gdb_rsp_finished(&gdb.rsp); ++ticks) {
        int sent = gdb_send();

        if (sent < 0 || (sent && !gdb_receive()))
            break;
        if (!aar_gdb_rsp_finished(&gdb.rsp))
            Delay(1);
    }
}
