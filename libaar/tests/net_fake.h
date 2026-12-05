/* SPDX-License-Identifier: MIT */
#ifndef AAR_TEST_NET_FAKE_H
#define AAR_TEST_NET_FAKE_H

#include <string.h>
#include "aar/app.h"

#define TEST_SOCKET 40
#define TEST_PEER   41

static const aar_sockaddr test_v4 = {
    .family = AAR_AF_INET, .port = 8080, .addr = { 192, 0, 2, 1 }
};
static const aar_sockaddr test_v6 = {
    .family = AAR_AF_INET6, .port = 9000, .scope_id = 5,
    .addr = { 0xfe, 0x80, [15] = 1 }
};
static uint32_t test_options[AAR_TCP_NODELAY + 1];
static int test_connect_rc;
static int test_close_rc;
static uint32_t test_poll_timeout;
static uint64_t test_slept;

static int fake_net_socket(uint32_t family, uint32_t type, uint32_t flags)
{
    if (family != AAR_AF_INET || type != AAR_SOCK_STREAM)
        return AAR_E_NOSYS;
    test_options[AAR_SO_NONBLOCK] = (flags & AAR_SOCKF_NONBLOCK) != 0;
    return TEST_SOCKET;
}

static int fake_net_close(int fd)
{
    return fd == TEST_SOCKET || fd == TEST_PEER ? test_close_rc : AAR_E_BADF;
}

static int fake_net_connect(int fd, const aar_sockaddr *addr)
{
    if (fd != TEST_SOCKET || memcmp(addr, &test_v4, sizeof test_v4))
        return AAR_E_INVAL;
    return test_connect_rc;
}

static int fake_net_bind(int fd, const aar_sockaddr *addr)
{
    return fd == TEST_SOCKET && memcmp(addr, &test_v6, sizeof test_v6) == 0 ?
           AAR_OK : AAR_E_INVAL;
}

static int fake_net_listen(int fd, uint32_t backlog)
{
    return fd == TEST_SOCKET && backlog == 7 ? AAR_OK : AAR_E_INVAL;
}

static int fake_net_accept(int fd, aar_sockaddr *addr)
{
    if (fd != TEST_SOCKET)
        return AAR_E_BADF;
    if (addr)
        *addr = test_v4;
    return TEST_PEER;
}

static int fake_net_send(int fd, const void *buf, uint32_t len, uint32_t flags,
                         const aar_sockaddr *to, uint32_t *out)
{
    if (fd != TEST_PEER || len != 3 || memcmp(buf, "abc", 3))
        return AAR_E_INVAL;
    if (to && (flags != AAR_NETF_DONTWAIT || memcmp(to, &test_v4, sizeof test_v4)))
        return AAR_E_INVAL;
    *out = 2;
    return AAR_OK;
}

static int fake_net_recv(int fd, void *buf, uint32_t len, uint32_t flags,
                         aar_sockaddr *from, uint32_t *out)
{
    if (fd != TEST_PEER || len < 2 || (from && flags != AAR_NETF_PEEK))
        return AAR_E_INVAL;
    memcpy(buf, "xy", 2);
    if (from)
        *from = test_v4;
    *out = 2;
    return AAR_OK;
}

static int fake_net_shutdown(int fd, uint32_t how)
{
    return fd == TEST_PEER && how == AAR_SHUT_WR ? AAR_OK : AAR_E_INVAL;
}

static int fake_net_name(int fd, uint32_t which, aar_sockaddr *out)
{
    if (fd != TEST_PEER)
        return AAR_E_BADF;
    *out = which == AAR_NAME_LOCAL ? test_v6 : test_v4;
    return AAR_OK;
}

static int fake_net_set_option(int fd, uint32_t option, uint32_t value)
{
    if (fd != TEST_SOCKET || !option || option > AAR_TCP_NODELAY ||
        option == AAR_SO_ERROR || option == AAR_SO_NREAD)
        return AAR_E_INVAL;
    test_options[option] = value;
    return AAR_OK;
}

static int fake_net_get_option(int fd, uint32_t option, uint32_t *out)
{
    if (fd != TEST_SOCKET || !option || option > AAR_TCP_NODELAY)
        return AAR_E_INVAL;
    *out = test_options[option];
    if (option == AAR_SO_ERROR)
        test_options[option] = 0;
    return AAR_OK;
}

static int (*test_file_seek)(int, int64_t, int, int64_t *);
static int test_busy_file = -1;

static int fake_net_file_seek(int fd, int64_t off, int whence, int64_t *pos)
{
    return fd == test_busy_file ? AAR_E_BUSY : test_file_seek(fd, off, whence, pos);
}

static void fake_net_sleep(uint32_t us)
{
    test_slept += us;
}

static int fake_net_poll(aar_pollfd *fds, uint32_t n, uint32_t timeout, uint32_t *out)
{
    test_poll_timeout = timeout;
    if (n == 0u)
        return AAR_E_ACCES; /* NET is off; empty POSIX waits must still work. */
    *out = 0;
    for (uint32_t i = 0; i < n; i++) {
        fds[i].revents = fds[i].id == TEST_SOCKET ? (fds[i].events & AAR_POLL_IN) :
                         fds[i].id == TEST_PEER ? AAR_POLL_HUP : AAR_POLL_NVAL;
        *out += fds[i].revents != 0;
    }
    return AAR_OK;
}

static int fake_net_resolve(const char *host, uint32_t family, aar_sockaddr *out,
                            uint32_t max, uint32_t *n)
{
    if (!max)
        return AAR_E_INVAL;
    if (strcmp(host, "example.test") != 0)
        return AAR_E_NOHOST;
    out[0] = family == AAR_AF_INET6 ? test_v6 : test_v4;
    out[0].port = 0;
    *n = 1;
    return AAR_OK;
}

static void install_test_net(aar_api *api)
{
    test_file_seek = api->file_seek;
    api->net_socket = fake_net_socket;
    api->net_close = fake_net_close;
    api->net_connect = fake_net_connect;
    api->net_bind = fake_net_bind;
    api->net_listen = fake_net_listen;
    api->net_accept = fake_net_accept;
    api->net_send = fake_net_send;
    api->net_recv = fake_net_recv;
    api->net_shutdown = fake_net_shutdown;
    api->net_name = fake_net_name;
    api->net_set_option = fake_net_set_option;
    api->net_get_option = fake_net_get_option;
    api->net_poll = fake_net_poll;
    api->file_seek = fake_net_file_seek;
    api->sleep_us = fake_net_sleep;
    api->net_resolve = fake_net_resolve;
}

#endif
