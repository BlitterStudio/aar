/* Network requests from the reference platform. SPDX-License-Identifier: MIT */

static int net_call(uint32_t op, uint32_t flags, uint32_t a0, uint32_t a1, uint32_t a2,
                    uint32_t a3, uint32_t off, uint32_t len, struct comp *c)
{
    uint32_t arg[AAR_ENTRY_ARGS] = {a0, a1, a2, a3};

    return refplat_app_request(SLOT, op, flags, op, arg, len ? refplat_buf_token(SLOT, 0) : 0,
                               off, len) == AAR_OK && wait_comp(c, 200) && c->op == op;
}

static int net_open_case(uint32_t id, uint32_t type, uint32_t flags, struct comp *c)
{
    return net_call(AAR_OP_NET_SOCKET, 0, id, AAR_AF_INET, type, flags, 0, 0, c);
}

static void net_address(uint32_t off, uint16_t port)
{
    static const aar_sockaddr peer = {.family = AAR_AF_INET, .addr = {192, 0, 2, 99}};
    aar_sockaddr addr = peer;

    addr.port = port;
    aar_serve_net_addr_put((uint8_t *)buf(off), &addr);
}

static void net_pollfd(uint32_t off, unsigned i, int32_t id, uint16_t events)
{
    volatile uint8_t *row = buf(off) + i * AAR_NET_POLL_REC_BYTES;

    aar_put_be32(row + AAR_NET_POLL_REC_ID, (uint32_t)id);
    aar_put_be16(row + AAR_NET_POLL_REC_EVENTS, events);
    aar_put_be16(row + AAR_NET_POLL_REC_REVENTS, 0xffffu);
}

static uint16_t net_revents(uint32_t off, unsigned i)
{
    return aar_get_be16(buf(off) + i * AAR_NET_POLL_REC_BYTES + AAR_NET_POLL_REC_REVENTS);
}

static LONG refuse_net(ULONG user, ULONG op, const aar_sockaddr *addr, const char *host)
{
    unsigned *seen = (unsigned *)(uintptr_t)user;

    (*seen)++;
    if (op == AAR_OP_NET_RESOLVE)
        CHECK(!addr && host && strcmp(host, "192.0.2.99") == 0);
    else
        CHECK(!host && addr && addr->family == AAR_AF_INET && addr->port == 2468 && addr->addr[3] == 99);
    return AAR_E_ACCES;
}

static void test_network_policy(void)
{
    struct comp c = {0};
    static unsigned seen;
    unsigned op;
    aar_serve_hooks hooks = {.size = sizeof(hooks), .net_policy = refuse_net};

    setup("net_policy");
    make_serve();
    for (op = AAR_OP_NET_SOCKET; op <= AAR_OP_NET_RESOLVE; op++)
        CHECK(net_call(op, 0, 0, 0, 0, 0, 0, 0, &c) && c.result == AAR_E_ACCES);
    CHECK(hx_net_opened == 0 && hx_net_queries == 0);
    finish();

    setup("net_policy");
    cfg.flags |= AAR_SERVEF_NET;
    cfg.groups = AAR_GROUP_AUDIO;
    make_serve();
    CHECK(net_open_case(3, AAR_SOCK_DGRAM, 0, &c) && c.result == AAR_E_NOSYS);
    CHECK(hx_net_opened == 0);
    finish();

    setup("net_policy");
    cfg.flags |= AAR_SERVEF_NET;
    cfg.groups = AAR_GROUP_NET;
    cfg.hooks = &hooks;
    cfg.user = (ULONG)(uintptr_t)&seen;
    make_serve();
    CHECK(hx_net_opened == 0);
    CHECK(net_open_case(3, AAR_SOCK_DGRAM, 0, &c) && c.result == AAR_OK);
    net_address(0x100, 2468);
    CHECK(net_call(AAR_OP_NET_CONNECT, 0, 3, 0, 0, 0, 0x100, 24, &c) && c.result == AAR_E_ACCES);
    CHECK(net_call(AAR_OP_NET_BIND, 0, 3, 0, 0, 0, 0x100, 24, &c) && c.result == AAR_E_ACCES);
    CHECK(net_call(AAR_OP_NET_SEND, AAR_NET_ENTRY_ADDR, 3, 0, 0, 0, 0x100, 24, &c) && c.result == AAR_E_ACCES);
    put_str(0x100, "192.0.2.99");
    CHECK(net_call(AAR_OP_NET_RESOLVE, 0, 0, 1, 0, 0, 0x100, 24, &c) && c.result == AAR_E_ACCES);
    CHECK(seen == 4 && hx_net_dials == 0 && hx_net_binds == 0 && hx_net_sends == 0 && hx_net_queries == 0);
    /* The field exists in memory but is outside the configured size. */
    hooks.size = offsetof(aar_serve_hooks, net_policy);
    net_address(0x100, 2468);
    CHECK(net_call(AAR_OP_NET_BIND, 0, 3, 0, 0, 0, 0x100, 24, &c) && c.result == AAR_OK);
    CHECK(seen == 4 && hx_net_binds == 1);
    finish();
}

static void test_network_socket_ids_and_end(void)
{
    struct comp c = {0};
    const uint32_t id = AAR_FD_BASE + AAR_MIN_FILES + AAR_MIN_SOCKETS - 1;

    setup("net_ids_end");
    cfg.flags |= AAR_SERVEF_NET;
    data_dir();
    make_serve();
    CHECK(pcall(AAR_OP_FILE_OPEN, "hello.txt", id, AAR_FILE_READ, 0, &c) && c.result == AAR_OK);
    CHECK(net_open_case(id, AAR_SOCK_DGRAM, 0, &c) && c.result == AAR_E_BADF);
    CHECK(call(AAR_OP_FILE_CLOSE, 1, id, 0, 0, 0, 0, 0, &c) && c.result == AAR_OK);
    CHECK(net_call(AAR_OP_NET_SOCKET, 0, id, AAR_AF_INET6, AAR_SOCK_DGRAM, 0, 0, 0, &c) && c.result == AAR_E_NOSYS);
    hx_net_present = 0;
    CHECK(net_open_case(id, AAR_SOCK_DGRAM, 0, &c) && c.result == AAR_E_NOSYS);
    hx_net_present = 1;
    CHECK(net_open_case(id, AAR_SOCK_DGRAM, 0, &c) && c.result == AAR_OK);
    CHECK(hx_net_live == 1 && hx_net_opened == 1);
    CHECK(call(AAR_OP_FILE_CLOSE, 1, id, 0, 0, 0, 0, 0, &c) && c.result == AAR_E_BADF);
    CHECK(pcall(AAR_OP_FILE_OPEN, "hello.txt", id, AAR_FILE_READ, 0, &c) && c.result == AAR_E_BADF);
    hx_net_close_error = -AAR_SERVE_BSD_EIO;
    CHECK(net_call(AAR_OP_NET_CLOSE, 0, id, 0, 0, 0, 0, 0, &c) && c.result == AAR_E_IO);
    CHECK(net_call(AAR_OP_NET_CLOSE, 0, id, 0, 0, 0, 0, 0, &c) && c.result == AAR_E_BADF);
    CHECK(net_open_case(id, AAR_SOCK_DGRAM, 0, &c) && c.result == AAR_OK);
    app_state(H, AAR_STATE_IDLE, AAR_END_EXIT);
    CHECK(tick() == AAR_SERVE_ENDED && hx_net_live == 0);
    finish();

    setup("net_ids_end");
    cfg.flags |= AAR_SERVEF_NET;
    make_serve();
    CHECK(net_open_case(3, AAR_SOCK_DGRAM, 0, &c) && c.result == AAR_OK);
    revoke_notice_cb(NULL);
    CHECK(tick() == AAR_SERVE_LOST && hx_net_live == 0);
    finish();
}

static void net_incoming_data(void *arg)
{
    struct hx_net_socket *k = arg;

    k->queued = 1;
    k->len = 5;
    memcpy(k->bytes, "ABCDE", 5);
    k->sender = (struct aar_serve_net_addr){34567, {203, 0, 113, 1}};
}

static void test_network_park_recv_timeout_stop(void)
{
    struct comp c = {0};
    uint64_t start;

    setup("net_park_recv");
    cfg.flags |= AAR_SERVEF_NET;
    cfg.poll_us = 0;
    make_serve();
    CHECK(net_open_case(3, AAR_SOCK_DGRAM, AAR_SOCKF_NONBLOCK, &c) && c.result == AAR_OK);
    CHECK(net_call(AAR_OP_NET_RECV, 0, 3, 5, 0, 0, 0x100, 5, &c) && c.result == AAR_E_AGAIN);
    CHECK(net_call(AAR_OP_NET_SET_OPTION, 0, 3, AAR_SO_NONBLOCK, 0, 0, 0, 0, &c) && c.result == AAR_OK);
    CHECK(net_call(AAR_OP_NET_RECV, 0, 3, 5, AAR_NETF_DONTWAIT, 0, 0x100, 5, &c) && c.result == AAR_E_AGAIN);
    CHECK(post(AAR_OP_NET_RECV, 24, 3, 5, 0, 0, 0x100, 5) == AAR_OK);
    CHECK(tick() == AAR_SERVE_CONTINUE && !next_comp(&c));
    start = hx_now;
    hx_sched(2500, net_incoming_data, hx_net_at(HX_NET_FD_BASE));
    CHECK(call(AAR_OP_TIME_UNIX, 25, 0, 0, 0, 0, 0, 0, &c) && c.result == AAR_OK && c.id == 25);
    CHECK(!next_comp(&c));
    CHECK(wait_comp(&c, 5) && c.id == 24 && c.result == AAR_OK && c.out[AAR_R_NET_COUNT] == 5);
    CHECK(memcmp((const void *)buf(0x100), "ABCDE", 5) == 0 && hx_now - start <= 4500u);
    CHECK(net_call(AAR_OP_NET_SET_OPTION, 0, 3, AAR_SO_RCVTIMEO_MS, 7, 0, 0, 0, &c) && c.result == AAR_OK);
    CHECK(post(AAR_OP_NET_RECV, 26, 3, 5, 0, 0, 0x100, 5) == AAR_OK);
    CHECK(tick() == AAR_SERVE_CONTINUE && !next_comp(&c));
    start = hx_now;
    CHECK(wait_comp(&c, 6) && c.id == 26 && c.result == AAR_E_AGAIN && hx_now - start == 7000);
    CHECK(post(AAR_OP_NET_RECV, 27, 3, 5, 0, 0, 0x100, 5) == AAR_OK);
    CHECK(tick() == AAR_SERVE_CONTINUE && !next_comp(&c));
    aar_serve_stop(S);
    CHECK(next_comp(&c) && c.id == 27 && c.result == AAR_E_IO);
    finish();
}

static void test_network_connect_accept_poll(void)
{
    struct comp c = {0};
    struct hx_net_socket *dial, *listener;
    const uint32_t off = 0x100;

    setup("net_connect_listen_poll");
    cfg.flags |= AAR_SERVEF_NET;
    make_serve();
    CHECK(net_open_case(3, AAR_SOCK_STREAM, AAR_SOCKF_NONBLOCK, &c) && c.result == AAR_OK);
    dial = hx_net_at(HX_NET_FD_BASE);
    hx_net_linger_connect = 1;
    net_address(off, 2468);
    CHECK(net_call(AAR_OP_NET_CONNECT, 0, 3, 0, 0, 0, off, 24, &c) && c.result == AAR_E_INPROGRESS);
    CHECK(net_call(AAR_OP_NET_CONNECT, 0, 3, 0, 0, 0, off, 24, &c) && c.result == AAR_E_ALREADY);
    /* The connect fails just after WaitSelect found no ready descriptor. */
    dial->error_after_select = AAR_SERVE_BSD_ECONNREFUSED;
    CHECK(net_call(AAR_OP_NET_GET_OPTION, 0, 3, AAR_SO_ERROR, 0, 0, 0, 0, &c) &&
          c.result == AAR_OK && c.out[AAR_R_NET_VALUE] == 0);
    net_pollfd(off, 0, 3, AAR_POLL_OUT);
    net_pollfd(off, 1, 123, 0);
    net_pollfd(off, 2, -1, AAR_POLL_IN);
    net_pollfd(off, 3, 3, 0);
    CHECK(net_call(AAR_OP_NET_POLL, 0, 4, 0, 0, 0, off, 32, &c) && c.result == AAR_OK && c.out[AAR_R_NET_COUNT] == 3);
    CHECK(net_revents(off, 0) == (AAR_POLL_OUT | AAR_POLL_ERR));
    CHECK(net_revents(off, 1) == AAR_POLL_NVAL && net_revents(off, 2) == 0);
    CHECK(net_revents(off, 3) == AAR_POLL_ERR);
    CHECK(net_call(AAR_OP_NET_GET_OPTION, 0, 3, AAR_SO_ERROR, 0, 0, 0, 0, &c) && c.result == AAR_OK &&
          (int32_t)c.out[AAR_R_NET_VALUE] == AAR_E_CONNREFUSED);
    CHECK(net_call(AAR_OP_NET_GET_OPTION, 0, 3, AAR_SO_ERROR, 0, 0, 0, 0, &c) && c.result == AAR_OK && c.out[AAR_R_NET_VALUE] == 0);
    CHECK(net_call(AAR_OP_NET_SET_OPTION, 0, 3, AAR_SO_NONBLOCK, 0, 0, 0, 0, &c) && c.result == AAR_OK);
    CHECK(net_call(AAR_OP_NET_SET_OPTION, 0, 3, AAR_SO_SNDTIMEO_MS, 3, 0, 0, 0, &c) && c.result == AAR_OK);
    net_address(off, 2468);
    CHECK(post(AAR_OP_NET_CONNECT, 100, 3, 0, 0, 0, off, 24) == AAR_OK);
    CHECK(tick() == AAR_SERVE_CONTINUE && !next_comp(&c));
    CHECK(wait_comp(&c, 5) && c.id == 100 && c.result == AAR_E_TIMEDOUT);
    CHECK(net_open_case(4, AAR_SOCK_STREAM, AAR_SOCKF_NONBLOCK, &c) && c.result == AAR_OK);
    listener = hx_net_at(HX_NET_FD_BASE + 1);
    net_address(off, 2468);
    CHECK(net_call(AAR_OP_NET_BIND, 0, 4, 0, 0, 0, off, 24, &c) && c.result == AAR_OK);
    CHECK(net_call(AAR_OP_NET_LISTEN, 0, 4, 2, 0, 0, 0, 0, &c) && c.result == AAR_OK);
    CHECK(net_call(AAR_OP_NET_ACCEPT, 0, 4, 6, 0, 0, off, 24, &c) && c.result == AAR_E_AGAIN);
    listener->incoming = 1;
    listener->peer = (struct aar_serve_net_addr){34567, {203, 0, 113, 1}};
    net_pollfd(off, 0, 4, AAR_POLL_IN);
    CHECK(net_call(AAR_OP_NET_POLL, 0, 1, 0, 0, 0, off, 8, &c) && c.result == AAR_OK && c.out[AAR_R_NET_COUNT] == 1);
    CHECK(net_revents(off, 0) == AAR_POLL_IN);
    CHECK(net_call(AAR_OP_NET_ACCEPT, 0, 4, 6, 0, 0, off, 24, &c) && c.result == AAR_OK);
    CHECK(aar_get_be16(buf(off)) == AAR_AF_INET && aar_get_be16(buf(off) + 2) == 34567 && buf(off)[8] == 203);
    CHECK(net_call(AAR_OP_NET_NAME, 0, 6, AAR_NAME_LOCAL, 0, 0, off, 24, &c) && c.result == AAR_OK &&
          aar_get_be16(buf(off) + 2) == 2468);
    CHECK(net_call(AAR_OP_NET_GET_OPTION, 0, 6, AAR_SO_NONBLOCK, 0, 0, 0, 0, &c) &&
          c.result == AAR_OK && c.out[AAR_R_NET_VALUE] == 0);
    hx_net_at(HX_NET_FD_BASE + 2)->eof = 1;
    net_pollfd(off, 0, 6, AAR_POLL_IN);
    CHECK(net_call(AAR_OP_NET_POLL, 0, 1, 0, 0, 0, off, 8, &c) && c.result == AAR_OK &&
          net_revents(off, 0) == (AAR_POLL_IN | AAR_POLL_HUP));
    CHECK(net_call(AAR_OP_NET_RECV, AAR_NET_ENTRY_ADDR, 6, 5, 0, 0, off, 29, &c) &&
          c.result == AAR_OK && c.out[AAR_R_NET_COUNT] == 0);
    CHECK(aar_get_be16(buf(off) + 2) == 34567 && aar_get_be32(buf(off) + 8) == 0xcb007101u);
    CHECK(net_call(AAR_OP_NET_SEND, 0, 6, 1, 0, 0, off, 1, &c) &&
          c.result == AAR_OK && c.out[AAR_R_NET_COUNT] == 1);
    CHECK(net_call(AAR_OP_NET_SHUTDOWN, 0, 6, AAR_SHUT_WR, 0, 0, 0, 0, &c) && c.result == AAR_OK);
    CHECK(net_call(AAR_OP_NET_SEND, 0, 6, 1, 0, 0, off, 1, &c) && c.result == AAR_E_CONNRESET);
    /* Empty poll is a timer, with no mapped buffer. */
    CHECK(post(AAR_OP_NET_POLL, 101, 0, 300, 0, 0, 0, 0) == AAR_OK);
    CHECK(tick() == AAR_SERVE_CONTINUE && !next_comp(&c));
    {
        uint64_t start = hx_now;

        CHECK(wait_comp(&c, 5) && c.result == AAR_OK && c.id == 101 && c.out[AAR_R_NET_COUNT] == 0);
        CHECK(hx_now - start == 300u);
    }
    finish();
}

static void test_network_datagram_wire(void)
{
    struct comp c = {0};
    const uint32_t off = 0x100;

    setup("net_datagram_wire");
    cfg.flags |= AAR_SERVEF_NET;
    make_serve();
    CHECK(net_open_case(3, AAR_SOCK_DGRAM, 0, &c) && c.result == AAR_OK);
    net_address(off, 2468);
    put_str(off + AAR_NET_ADDR_REC_BYTES, "xyz");
    CHECK(net_call(AAR_OP_NET_SEND, AAR_NET_ENTRY_ADDR, 3, 3, 0, 0, off, 26, &c) && c.result == AAR_E_INVAL);
    CHECK(net_call(AAR_OP_NET_SEND, AAR_NET_ENTRY_ADDR, 3, 3, 0, 0, off, 27, &c) && c.result == AAR_OK &&
          c.out[AAR_R_NET_COUNT] == 3);
    CHECK(hx_net_dest.port == 2468 && hx_net_dest.ip[3] == 99 && memcmp(hx_net_sent, "xyz", 3) == 0);
    hx_net_at(HX_NET_FD_BASE)->send_blocked = 1;
    CHECK(net_call(AAR_OP_NET_SEND, AAR_NET_ENTRY_ADDR, 3, 3, AAR_NETF_DONTWAIT, 0, off, 27, &c) &&
          c.result == AAR_E_AGAIN);
    CHECK(net_call(AAR_OP_NET_SET_OPTION, 0, 3, AAR_SO_SNDTIMEO_MS, 4, 0, 0, 0, &c) && c.result == AAR_OK);
    {
        uint64_t start = hx_now;

        CHECK(net_call(AAR_OP_NET_SEND, AAR_NET_ENTRY_ADDR, 3, 3, 0, 0, off, 27, &c) &&
              c.result == AAR_E_AGAIN && hx_now - start >= 4000u);
    }
    hx_net_at(HX_NET_FD_BASE)->send_blocked = 0;
    net_incoming_data(hx_net_at(HX_NET_FD_BASE));
    CHECK(net_call(AAR_OP_NET_RECV, AAR_NET_ENTRY_ADDR, 3, 2, AAR_NETF_PEEK, 0, off, 26, &c) &&
          c.result == AAR_OK && c.out[AAR_R_NET_COUNT] == 2);
    CHECK(net_call(AAR_OP_NET_GET_OPTION, 0, 3, AAR_SO_NREAD, 0, 0, 0, 0, &c) && c.result == AAR_OK && c.out[AAR_R_NET_VALUE] == 5);
    CHECK(net_call(AAR_OP_NET_RECV, AAR_NET_ENTRY_ADDR, 3, 3, 0, 0, off, 27, &c) &&
          c.result == AAR_OK && c.out[AAR_R_NET_COUNT] == 3);
    CHECK(aar_get_be16(buf(off)) == AAR_AF_INET && aar_get_be16(buf(off) + 2) == 34567);
    CHECK(aar_get_be32(buf(off) + 8) == 0xcb007101u && aar_get_be32(buf(off) + 12) == 0);
    CHECK(memcmp((const void *)buf(off + AAR_NET_ADDR_REC_BYTES), "ABC", 3) == 0);
    CHECK(net_call(AAR_OP_NET_RECV, 0, 3, 2, AAR_NETF_DONTWAIT, 0, off, 2, &c) && c.result == AAR_E_AGAIN);

    /* WaitSelect can signal a queued UDP error that the native peek clears. */
    hx_net_at(HX_NET_FD_BASE)->error = AAR_SERVE_BSD_ECONNREFUSED;
    net_pollfd(off, 0, 3, AAR_POLL_IN);
    CHECK(net_call(AAR_OP_NET_POLL, 0, 1, 0, 0, 0, off, 8, &c) &&
          c.result == AAR_OK && net_revents(off, 0) == AAR_POLL_ERR);
    CHECK(net_call(AAR_OP_NET_RECV, 0, 3, 2, AAR_NETF_DONTWAIT, 0, off, 2, &c) &&
          c.result == AAR_E_CONNREFUSED);
    CHECK(net_call(AAR_OP_NET_RECV, 0, 3, 2, AAR_NETF_DONTWAIT, 0, off, 2, &c) &&
          c.result == AAR_E_AGAIN);
    finish();
}

static void test_network_resolve_worker(void)
{
    struct comp c = {0};
    uint64_t start;
    const uint32_t off = 0x100;

    setup("net_resolve_worker");
    cfg.flags |= AAR_SERVEF_NET;
    cfg.poll_us = 0;
    make_serve();
    put_str(off, "192.0.2.99");
    CHECK(net_call(AAR_OP_NET_RESOLVE, 0, 0, 1, 0, 0, off, 48, &c) && c.result == AAR_OK && c.out[AAR_R_NET_COUNT] == 1);
    CHECK(aar_get_be32(buf(off) + 8) == 0xc0000263u && aar_get_be16(buf(off) + 2) == 0 && hx_net_queries == 0);
    put_str(off, "::ffff:192.0.2.99");
    CHECK(net_call(AAR_OP_NET_RESOLVE, 0, AAR_AF_INET6, 1, 0, 0, off, 48, &c) && c.result == AAR_OK && c.out[AAR_R_NET_COUNT] == 1);
    CHECK(aar_get_be16(buf(off)) == AAR_AF_INET6 && aar_get_be16(buf(off) + 18) == 0xffff &&
          aar_get_be32(buf(off) + 20) == 0xc0000263u && hx_net_queries == 0);
    put_str(off, "aar.example");
    CHECK(post(AAR_OP_NET_RESOLVE, 44, 0, 2, 0, 0, off, 48) == AAR_OK);
    CHECK(tick() == AAR_SERVE_CONTINUE && !next_comp(&c));
    start = hx_now;
    /* Dispatch another request without signalling the worker or advancing time. */
    CHECK(post(AAR_OP_TIME_UNIX, 45, 0, 0, 0, 0, 0, 0) == AAR_OK);
    CHECK(aar_serve_step(S, 0) == AAR_SERVE_CONTINUE && next_comp(&c) && c.id == 45 && c.result == AAR_OK);
    put_str(0x200, "aar.example");
    CHECK(post(AAR_OP_NET_RESOLVE, 47, 0, 1, 0, 0, 0x200, 24) == AAR_OK);
    CHECK(aar_serve_step(S, 0) == AAR_SERVE_CONTINUE && next_comp(&c) && c.id == 47 && c.result == AAR_E_BUSY);
    CHECK(wait_comp(&c, 3) && c.id == 44 && c.result == AAR_OK && c.out[AAR_R_NET_COUNT] == 2);
    CHECK(hx_now - start == hx_net_dns_delay && hx_net_queries == 1);
    CHECK(aar_get_be32(buf(off) + 8) == 0xc0000201u && aar_get_be32(buf(off) + 32) == 0xc0000202u);
    put_str(off, "nohost.example");
    CHECK(net_call(AAR_OP_NET_RESOLVE, 0, 0, 1, 0, 0, off, 48, &c) && c.result == AAR_E_NOHOST);
    hx_net_dns_delay = 30000000;
    CHECK(post(AAR_OP_NET_RESOLVE, 46, 0, 2, 0, 0, off, 48) == AAR_OK);
    CHECK(tick() == AAR_SERVE_CONTINUE && !next_comp(&c));
    start = hx_now;
    aar_serve_stop(S);
    CHECK(next_comp(&c) && c.id == 46 && c.result == AAR_E_IO);
    finish();
    CHECK(hx_now - start < 1000);
}
