/*
 * Copyright (C) 2024-2026, Dimitris Panokostas / BlitterStudio
 * SPDX-License-Identifier: MIT
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "aar_gdb_rsp.h"

struct fixture {
    struct aar_gdb_rsp rsp;
    unsigned calls[AAR_DBG_BREAK_REMOVE + 1];
    unsigned last_op;
    uint32_t address, arg;
    size_t read_capacity, read_length;
    int result;
};

static uint8_t reg_byte(size_t i)
{
    return (uint8_t)(i ^ (i >> 8));
}

static int command(void *ctx, unsigned op, uint32_t address, uint32_t arg,
                   uint8_t *data, size_t *len)
{
    struct fixture *f = ctx;
    size_t i;

    f->calls[op]++;
    f->last_op = op;
    f->address = address;
    f->arg = arg;
    if (f->result != AAR_OK)
        return f->result;
    if (op == AAR_DBG_READ_REGS || op == AAR_DBG_READ_MEM) {
        f->read_capacity = *len;
        for (i = 0; i < *len; i++)
            data[i] = op == AAR_DBG_READ_REGS ? reg_byte(i) : (uint8_t)(address + i);
        if (f->read_length)
            *len = f->read_length;
    } else {
        assert(!data && !len);
    }
    return AAR_OK;
}

static void init(struct fixture *f, uint32_t caps)
{
    struct aar_gdb_target target = { f, command, caps };
    memset(f, 0, sizeof(*f));
    aar_gdb_rsp_init(&f->rsp, &target, 0xffffe000u);
}

static const char digits[] = "0123456789abcdef";

static size_t packet(uint8_t *out, const uint8_t *body, size_t len)
{
    unsigned sum = 0;
    size_t i;
    out[0] = '$';
    for (i = 0; i < len; i++) {
        out[1 + i] = body[i];
        sum += body[i];
    }
    out[1 + len] = '#';
    out[2 + len] = (uint8_t)digits[(sum >> 4) & 15];
    out[3 + len] = (uint8_t)digits[sum & 15];
    return len + 4;
}

static void send_bytes(struct fixture *f, const uint8_t *wire, size_t len)
{
    assert(aar_gdb_rsp_feed(&f->rsp, wire, len) == len);
}

static void send_text(struct fixture *f, const char *wire)
{
    send_bytes(f, (const uint8_t *)wire, strlen(wire));
}

static void send_packet(struct fixture *f, const char *body)
{
    uint8_t wire[AAR_GDB_PACKET_MAX + 4];
    assert(strlen(body) <= AAR_GDB_PACKET_MAX);
    send_bytes(f, wire, packet(wire, (const uint8_t *)body, strlen(body)));
}

static void no_output(struct fixture *f)
{
    size_t len = 99;
    assert(aar_gdb_rsp_peek(&f->rsp, &len) == NULL && len == 0);
}

static void ack_byte(struct fixture *f, uint8_t expected)
{
    size_t len;
    const uint8_t *p = aar_gdb_rsp_peek(&f->rsp, &len);
    assert(p && len == 1 && *p == expected);
    aar_gdb_rsp_advance(&f->rsp, 1);
}

/* Pull the response through short writes and check the checksum over what
 * actually arrived, including the last checksum byte. */
static size_t response(struct fixture *f, char *body)
{
    uint8_t wire[AAR_GDB_PACKET_MAX + 4];
    const uint8_t *p;
    size_t n = 0, len, i;
    unsigned sum = 0;

    while ((p = aar_gdb_rsp_peek(&f->rsp, &len)) != NULL) {
        if (len > 7)
            len = 7;
        assert(n + len <= sizeof(wire));
        memcpy(wire + n, p, len);
        n += len;
        aar_gdb_rsp_advance(&f->rsp, len);
    }
    assert(n >= 4 && wire[0] == '$' && wire[n - 3] == '#');
    for (i = 1; i < n - 3; i++)
        sum += wire[i];
    assert(wire[n - 2] == digits[(sum >> 4) & 15] && wire[n - 1] == digits[sum & 15]);
    memcpy(body, wire + 1, n - 4);
    body[n - 4] = '\0';
    return n - 4;
}

static void expect_response(struct fixture *f, const char *expected)
{
    char body[AAR_GDB_PACKET_MAX + 1];
    size_t n = response(f, body);
    assert(n == strlen(expected) && memcmp(body, expected, n) == 0);
}

static void exchange(struct fixture *f, const char *request, const char *reply)
{
    send_packet(f, request);
    ack_byte(f, '+');
    expect_response(f, reply);
    send_text(f, "+");
    no_output(f);
}

static void test_framing(void)
{
    struct fixture f;
    uint8_t big[AAR_GDB_PACKET_MAX + 1], wire[sizeof(big) + 4];
    static const char coalesced[] = "+$qC#B4+$?#3f";
    static const char restart[] = "$x$?#3f";
    size_t i, n;

    init(&f, 0);
    send_text(&f, "$c#00");
    ack_byte(&f, '-');
    send_text(&f, "$c#+-");
    ack_byte(&f, '-');
    no_output(&f);
    assert(f.calls[AAR_DBG_CONTINUE] == 0);

    n = aar_gdb_rsp_feed(&f.rsp, (const uint8_t *)coalesced, sizeof(coalesced) - 1);
    assert(n == 7);
    assert(aar_gdb_rsp_feed(&f.rsp, (const uint8_t *)coalesced + n, 1) == 0);
    ack_byte(&f, '+');
    assert(aar_gdb_rsp_feed(&f.rsp, (const uint8_t *)coalesced + n, 1) == 0);
    expect_response(&f, "QC1");
    send_text(&f, coalesced + n);
    ack_byte(&f, '+');
    expect_response(&f, "T05thread:1;");
    send_text(&f, "+");

    n = aar_gdb_rsp_feed(&f.rsp, (const uint8_t *)restart, sizeof(restart) - 1);
    assert(n == 3);
    ack_byte(&f, '-');
    for (i = n; i < sizeof(restart) - 1; i++)
        send_bytes(&f, (const uint8_t *)restart + i, 1);
    ack_byte(&f, '+');
    expect_response(&f, "T05thread:1;");
    send_text(&f, "+");

    memset(big, 'x', sizeof(big));
    memcpy(big, "qSupported:", 11);
    n = packet(wire, big, sizeof(big));
    send_bytes(&f, wire, n - 1);
    no_output(&f);
    send_bytes(&f, wire + n - 1, 1);
    ack_byte(&f, '-');
    no_output(&f);
    send_bytes(&f, wire, packet(wire, big, sizeof(big) - 1));
    ack_byte(&f, '+');
    expect_response(&f, "PacketSize=400;qXfer:features:read+;vContSupported+");
    send_text(&f, "+");

    /* Inputs may contain NUL or a raw Ctrl-C as packet data. */
    send_bytes(&f, wire, packet(wire, (const uint8_t *)"D\0\x03", 3));
    ack_byte(&f, '+');
    expect_response(&f, "");
    send_text(&f, "+");
    assert(f.calls[AAR_DBG_DETACH] == 0 && f.calls[AAR_DBG_HALT] == 0);
}

static void test_queries(void)
{
    struct fixture f;
    char body[AAR_GDB_PACKET_MAX + 1], xml[4096], query[80];
    size_t offset = 0, n;

    init(&f, 0);
    aar_gdb_rsp_stop(&f.rsp, 2);
    no_output(&f);
    exchange(&f, "?", "T02thread:1;");
    exchange(&f, "qOffsets", "Text=ffffe000;Data=ffffe000;Bss=ffffe000");
    exchange(&f, "qSupportedNot", "");
    exchange(&f, "qSupported:multiprocess+;xmlRegisters=arm",
             "PacketSize=400;qXfer:features:read+;vContSupported+");
    exchange(&f, "QStartNoAckMode", "");
    exchange(&f, "qC", "QC1");
    exchange(&f, "qfThreadInfo", "m1");
    exchange(&f, "qsThreadInfo", "l");
    exchange(&f, "Hc-1", "OK");
    exchange(&f, "Hg0", "OK");
    exchange(&f, "Hg1", "OK");
    exchange(&f, "Hg2", "E02");
    exchange(&f, "T1", "OK");
    exchange(&f, "T0", "E02");
    exchange(&f, "T100000001", "E02");
    exchange(&f, "qXfer:features:read:unknown.xml:0,ff", "");
    exchange(&f, "qXfer:features:read:target.xml:100000000,1", "E02");
    exchange(&f, "qXfer:features:read:target.xml:0,0", "E02");

    do {
        snprintf(query, sizeof(query), "qXfer:features:read:target.xml:%zx,ffff", offset);
        send_packet(&f, query);
        ack_byte(&f, '+');
        n = response(&f, body);
        assert(n > 1 && (body[0] == 'm' || body[0] == 'l'));
        assert(offset + n <= sizeof(xml));
        memcpy(xml + offset, body + 1, n - 1);
        offset += n - 1;
        send_text(&f, "+");
    } while (body[0] == 'm');
    xml[offset] = '\0';
    assert(strstr(xml, "<architecture>arm</architecture>") != NULL);
    assert(strstr(xml, "org.gnu.gdb.arm.core") != NULL);
    assert(strstr(xml, "name=\"cpsr\" bitsize=\"32\" regnum=\"25\"") != NULL);
    assert(strstr(xml, "org.gnu.gdb.arm.vfp") != NULL);
    assert(strstr(xml, "name=\"d31\" bitsize=\"64\"") != NULL);
    assert(strstr(xml, "name=\"fpscr\" bitsize=\"32\"") != NULL);
    snprintf(query, sizeof(query), "qXfer:features:read:target.xml:%zx,1", offset);
    exchange(&f, query, "l");
    exchange(&f, "qXfer:features:read:target.xml:0,1", "m<");
}

static void test_reads(void)
{
    struct fixture f;
    char body[AAR_GDB_PACKET_MAX + 1];
    size_t i;

    init(&f, 0);
    send_packet(&f, "g");
    ack_byte(&f, '+');
    assert(response(&f, body) == 656);
    assert(f.read_capacity == 328);
    for (i = 0; i < 328; i++) {
        uint8_t value = reg_byte(i);
        assert(body[i * 2] == digits[value >> 4] && body[i * 2 + 1] == digits[value & 15]);
    }
    send_text(&f, "+");
    exchange(&f, "p0", "00010203");
    exchange(&f, "pF", "3c3d3e3f");
    exchange(&f, "p19", "40414243");
    exchange(&f, "p1a", "4445464748494a4b");
    exchange(&f, "p39", "3d3c3f3e41404342");
    exchange(&f, "p3a", "45444746");
    exchange(&f, "p10", "E02");
    exchange(&f, "p3b", "E02");
    exchange(&f, "p100000000", "E02");
    f.read_length = 327;
    exchange(&f, "g", "E01");
    f.read_length = 0;

    exchange(&f, "m0123abfe,4", "feff0001");
    assert(f.address == 0x0123abfeu && f.read_capacity == 4);
    send_packet(&f, "m12340000,200");
    ack_byte(&f, '+');
    assert(response(&f, body) == 1024 && f.read_capacity == 512);
    for (i = 0; i < 512; i++) {
        assert(body[i * 2] == digits[(i >> 4) & 15] && body[i * 2 + 1] == digits[i & 15]);
    }
    send_text(&f, "+");
    exchange(&f, "m10000,201", "E02");
    exchange(&f, "m100000000,1", "E02");
    exchange(&f, "m10000,100000000", "E02");
    exchange(&f, "mfffffffc,8", "E02");
    exchange(&f, "mffffffff,1", "E02");
    exchange(&f, "m10000,0", "E02");
    exchange(&f, "m10000,+1", "E02");
    exchange(&f, "m10000,1extra", "E02");
    assert(f.calls[AAR_DBG_READ_MEM] == 2);
    f.read_length = 2;
    exchange(&f, "m10000,4", "0001");
    f.read_length = 5;
    exchange(&f, "m10000,4", "E01");
    f.result = AAR_E_ACCES;
    exchange(&f, "m10000,4", "E06");
    exchange(&f, "M10000,1:ab", "");
    exchange(&f, "P0=00000000", "");
}

static void test_breakpoints(void)
{
    struct fixture f;

    init(&f, 0);
    exchange(&f, "Z0,1004,4", "E07");
    exchange(&f, "z0,1004,4", "E07");
    assert(f.calls[AAR_DBG_BREAK_ADD] == 0 && f.calls[AAR_DBG_BREAK_REMOVE] == 0);

    init(&f, AAR_DBG_CAP_BREAK);
    exchange(&f, "qSupported:swbreak+;hwbreak+;vContSupported+",
             "PacketSize=400;qXfer:features:read+;vContSupported+");
    send_packet(&f, "Z0,1004,4");
    ack_byte(&f, '+');
    expect_response(&f, "OK");
    send_text(&f, "-");
    expect_response(&f, "OK");
    send_text(&f, "-");
    expect_response(&f, "OK");
    send_packet(&f, "z0,1004,4"); /* new commands cannot bypass an outstanding ACK */
    ack_byte(&f, '-');
    no_output(&f);
    send_packet(&f, "Z0,1004,4"); /* lost ACK for the request */
    ack_byte(&f, '+');
    expect_response(&f, "OK");
    assert(f.last_op == AAR_DBG_BREAK_ADD && f.address == 0x1004 && f.arg == 4);
    assert(f.calls[AAR_DBG_BREAK_ADD] == 1 && f.calls[AAR_DBG_BREAK_REMOVE] == 0);
    send_text(&f, "+");
    exchange(&f, "Z0,1004,4", "OK"); /* identical, but now a new transaction */
    assert(f.calls[AAR_DBG_BREAK_ADD] == 2);
    exchange(&f, "z0,1004,4", "OK");
    assert(f.last_op == AAR_DBG_BREAK_REMOVE);
    exchange(&f, "Z1,2000,4", "");
    exchange(&f, "z1,2000,4", "");
    exchange(&f, "Z2,1004,4", "");
    exchange(&f, "Z0,1004,0", "E02");
    exchange(&f, "Z0,1004,2", "E02");
    exchange(&f, "Z0,1004,3", "E02");
    exchange(&f, "Z0,1002,4", "E02");
    exchange(&f, "Z0,100000000,4", "E02");
    assert(f.calls[AAR_DBG_BREAK_ADD] == 2 && f.calls[AAR_DBG_BREAK_REMOVE] == 1);
    f.result = AAR_E_NOSYS;
    exchange(&f, "Z0,1004,4", "E07");
}

static void test_run_control(void)
{
    struct fixture f;
    static const uint8_t ctrl_c[] = { 3, 3 };
    static const uint8_t framed[] = { '$', 'X', 3, '#', '5', 'b' };

    init(&f, AAR_DBG_CAP_BREAK);
    exchange(&f, "vCont?", "vCont;c;C");
    exchange(&f, "s", "E07");
    exchange(&f, "vCont;s", "E07");
    assert(!aar_gdb_rsp_running(&f.rsp) && f.calls[AAR_DBG_STEP] == 0);

    init(&f, AAR_DBG_CAP_STEP);
    exchange(&f, "vCont?", "vCont;c;C;s;S");
    exchange(&f, "Z0,1004,4", "E07");
    exchange(&f, "vCont;s:2", "E02");
    exchange(&f, "vCont;s:1;", "E02");
    exchange(&f, "vCont;S05:1;c", "E07");
    exchange(&f, "c1234", "E02");
    f.result = AAR_E_BUSY;
    exchange(&f, "s", "E04");
    assert(!aar_gdb_rsp_running(&f.rsp));
    f.result = AAR_OK;

    send_packet(&f, "c");
    assert(aar_gdb_rsp_running(&f.rsp));
    ack_byte(&f, '+');
    no_output(&f);
    send_packet(&f, "c");
    ack_byte(&f, '+');
    no_output(&f);
    assert(f.calls[AAR_DBG_CONTINUE] == 1);
    send_bytes(&f, framed, sizeof(framed));
    ack_byte(&f, '-');
    assert(f.calls[AAR_DBG_HALT] == 0);
    send_bytes(&f, ctrl_c, sizeof(ctrl_c));
    assert(f.calls[AAR_DBG_HALT] == 1 && aar_gdb_rsp_running(&f.rsp));
    no_output(&f);
    aar_gdb_rsp_stop(&f.rsp, 2);
    assert(!aar_gdb_rsp_running(&f.rsp));
    expect_response(&f, "T02thread:1;");
    send_text(&f, "-");
    expect_response(&f, "T02thread:1;");
    send_text(&f, "+");
    exchange(&f, "?", "T02thread:1;");

    send_packet(&f, "vCont;s:1;c");
    assert(f.calls[AAR_DBG_STEP] == 2 && aar_gdb_rsp_running(&f.rsp));
    aar_gdb_rsp_stop(&f.rsp, 5); /* event may arrive before the request ACK is sent */
    ack_byte(&f, '+');
    expect_response(&f, "T05thread:1;");
    send_text(&f, "+");
    send_packet(&f, "vCont;C00:-1");
    ack_byte(&f, '+');
    no_output(&f);
    aar_gdb_rsp_exit(&f.rsp, 0xab);
    assert(!aar_gdb_rsp_running(&f.rsp) && !aar_gdb_rsp_finished(&f.rsp));
    expect_response(&f, "Wab");
    send_text(&f, "+");
    assert(aar_gdb_rsp_finished(&f.rsp));
}

static void test_terminal(void)
{
    struct fixture f;

    init(&f, 0);
    f.result = AAR_E_BUSY;
    exchange(&f, "D", "E04");
    assert(!aar_gdb_rsp_finished(&f.rsp));
    f.result = AAR_OK;
    send_packet(&f, "D");
    ack_byte(&f, '+');
    expect_response(&f, "OK");
    send_packet(&f, "D");
    ack_byte(&f, '+');
    expect_response(&f, "OK");
    assert(f.calls[AAR_DBG_DETACH] == 2 && !aar_gdb_rsp_finished(&f.rsp));
    send_text(&f, "+");
    assert(aar_gdb_rsp_finished(&f.rsp));
    aar_gdb_rsp_exit(&f.rsp, 1);
    no_output(&f);

    init(&f, 0);
    send_packet(&f, "?");
    aar_gdb_rsp_terminate(&f.rsp, 11);
    ack_byte(&f, '+');
    expect_response(&f, "T05thread:1;");
    send_text(&f, "-");
    expect_response(&f, "T05thread:1;");
    send_text(&f, "+");
    expect_response(&f, "X0b");
    send_text(&f, "+");
    assert(aar_gdb_rsp_finished(&f.rsp));
}

int main(void)
{
    test_framing();
    test_queries();
    test_reads();
    test_breakpoints();
    test_run_control();
    test_terminal();
    puts("gdb_rsp_test: OK");
    return 0;
}
