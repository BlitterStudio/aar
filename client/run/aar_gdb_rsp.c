/*
 * Copyright (C) 2024-2026, Dimitris Panokostas / BlitterStudio
 * SPDX-License-Identifier: MIT
 */
#include "aar_gdb_rsp.h"

#include <string.h>

#define REG(n, bits, type) "<reg name=\"" #n "\" bitsize=\"" #bits "\" type=\"" #type "\"/>\n"
#define R(n) REG(r##n, 32, uint32)
#define V(n) REG(d##n, 64, ieee_double)

/* The p register number follows the XML. The g bytes are packed in that order
 * without padding for the obsolete FPA register numbers 16 through 24. */
enum { CPSR_REG = 25, D0_REG = 26, FPSCR_REG = 58 };
static const char target_xml[] =
    "<?xml version=\"1.0\"?>\n<!DOCTYPE target SYSTEM \"gdb-target.dtd\">\n"
    "<target version=\"1.0\">\n<architecture>arm</architecture>\n"
    "<feature name=\"org.gnu.gdb.arm.core\">\n"
    R(0) R(1) R(2) R(3) R(4) R(5) R(6) R(7) R(8) R(9) R(10) R(11) R(12)
    REG(sp, 32, data_ptr) REG(lr, 32, uint32) REG(pc, 32, code_ptr)
    "<reg name=\"cpsr\" bitsize=\"32\" regnum=\"25\"/>\n</feature>\n"
    "<feature name=\"org.gnu.gdb.arm.vfp\">\n"
    V(0)  V(1)  V(2)  V(3)  V(4)  V(5)  V(6)  V(7)
    V(8)  V(9)  V(10) V(11) V(12) V(13) V(14) V(15)
    V(16) V(17) V(18) V(19) V(20) V(21) V(22) V(23)
    V(24) V(25) V(26) V(27) V(28) V(29) V(30) V(31)
    "<reg name=\"fpscr\" bitsize=\"32\" type=\"int\" group=\"float\"/>\n"
    "</feature>\n</target>\n";
#undef V
#undef R
#undef REG

_Static_assert(AAR_DBG_A32_REG_BYTES == 17u * 4u + 32u * 8u + 4u,
               "target XML and A32 snapshot layout must agree");
_Static_assert(AAR_DBG_A32_REG_BYTES <= AAR_DBG_DATA_MAX,
               "register snapshot must fit response workspace");

enum { RX_IDLE, RX_DATA, RX_HIGH, RX_LOW };
enum { STOPPED, RUNNING, HALTING, EXIT_PENDING, ENDING, FINISHED };
static const char hex[] = "0123456789abcdef";

static int hex_digit(uint8_t c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int parse_u32(const uint8_t **at, const uint8_t *end, uint32_t *value)
{
    const uint8_t *p = *at;
    uint32_t v = 0;

    while (p != end) {
        int digit = hex_digit(*p);
        if (digit < 0)
            break;
        if (v > (UINT32_MAX >> 4))
            return 0;
        v = (v << 4) | (unsigned)digit;
        p++;
    }
    if (p == *at)
        return 0;
    *at = p;
    *value = v;
    return 1;
}

static int parse_pair(const uint8_t *p, const uint8_t *end, uint32_t *a, uint32_t *b)
{
    return parse_u32(&p, end, a) && p != end && *p++ == ',' &&
           parse_u32(&p, end, b) && p == end;
}

static int is_thread(const uint8_t *p, const uint8_t *end, int allow_any)
{
    uint32_t n;
    if (allow_any && end - p == 2 && p[0] == '-' && p[1] == '1')
        return 1;
    return parse_u32(&p, end, &n) && p == end && (n == 1 || (allow_any && n == 0));
}

static uint8_t *put_text(uint8_t *out, const char *literal)
{
    size_t len = strlen(literal);
    memcpy(out, literal, len);
    return out + len;
}

static uint8_t *put_u32(uint8_t *out, uint32_t value)
{
    unsigned shift = 28;
    while (shift && (value >> shift) == 0)
        shift -= 4;
    for (;;) {
        *out++ = (uint8_t)hex[(value >> shift) & 15u];
        if (shift == 0)
            return out;
        shift -= 4;
    }
}

/* Payload has already been encoded in reply[1..len]. */
static void frame(struct aar_gdb_rsp *r, size_t len)
{
    size_t i;
    uint8_t sum = 0;

    r->reply[0] = '$';
    for (i = 1; i <= len; i++)
        sum = (uint8_t)(sum + r->reply[i]);
    r->reply[len + 1] = '#';
    r->reply[len + 2] = (uint8_t)hex[sum >> 4];
    r->reply[len + 3] = (uint8_t)hex[sum & 15u];
    r->reply_len = len + 4;
    r->sent = 0;
}

static void text_reply(struct aar_gdb_rsp *r, const char *literal)
{
    frame(r, (size_t)(put_text(r->reply + 1, literal) - (r->reply + 1)));
}

static void byte_reply(struct aar_gdb_rsp *r, uint8_t code, uint8_t value)
{
    size_t len = 3;
    r->reply[1] = code;
    r->reply[2] = (uint8_t)hex[value >> 4];
    r->reply[3] = (uint8_t)hex[value & 15u];
    if (code == 'T') {
        static const char thread[] = "thread:1;";
        memcpy(r->reply + 4, thread, sizeof(thread) - 1);
        len += sizeof(thread) - 1;
    }
    frame(r, len);
}

static void error_reply(struct aar_gdb_rsp *r, int rc)
{
    byte_reply(r, 'E', (uint8_t)(0u - (unsigned)rc));
}

static void status_reply(struct aar_gdb_rsp *r, int rc)
{
    if (rc == AAR_OK)
        text_reply(r, "OK");
    else
        error_reply(r, rc);
}

/* The raw callback data can live in the upper half of the reply buffer:
 * forward expansion writes only over source bytes already consumed. */
static uint8_t *read_space(struct aar_gdb_rsp *r)
{
    return r->reply + 1 + AAR_DBG_DATA_MAX;
}

static void hex_reply(struct aar_gdb_rsp *r, const uint8_t *data, size_t len)
{
    uint8_t *out = r->reply + 1;
    size_t i;
    for (i = 0; i < len; i++) {
        uint8_t b = data[i];
        *out++ = (uint8_t)hex[b >> 4];
        *out++ = (uint8_t)hex[b & 15u];
    }
    frame(r, 2 * len);
}

static int action(struct aar_gdb_rsp *r, unsigned op, uint32_t addr, uint32_t arg)
{
    return r->target.command(r->target.ctx, op, addr, arg, NULL, NULL);
}

static void resume_reply(struct aar_gdb_rsp *r, const uint8_t *p, const uint8_t *end,
                         int vcont)
{
    unsigned op = 0;
    int signal = 0;

    while (p != end) {
        const uint8_t *next = vcont ? memchr(p, ';', (size_t)(end - p)) : NULL;
        const uint8_t *limit = next ? next : end;
        uint8_t mode = *p++;
        int sig = 0, match = 1;

        if (mode == 'C' || mode == 'S') {
            int hi, lo;

            if (limit - p < 2 || (hi = hex_digit(p[0])) < 0 ||
                (lo = hex_digit(p[1])) < 0)
                goto invalid;
            sig = (hi << 4) | lo;
            p += 2;
        } else if (mode != 'c' && mode != 's') {
            goto invalid;
        }
        if (p != limit) {
            uint32_t thread;

            if (!vcont || *p++ != ':')
                goto invalid; /* no arbitrary PC writes */
            if (limit - p == 2 && p[0] == '-' && p[1] == '1')
                p = limit;
            else if (!parse_u32(&p, limit, &thread) || p != limit || thread == 0)
                goto invalid;
            else
                match = thread == 1;
        }
        /* GDB can send "vCont;s:1;c". Use the first action for our sole thread. */
        if (match && !op) {
            op = mode == 's' || mode == 'S' ? AAR_DBG_STEP : AAR_DBG_CONTINUE;
            signal = sig;
        }
        if (!next)
            break;
        p = next + 1;
        if (p == end)
            goto invalid;
    }

    if (op) {
        int rc = signal || (op == AAR_DBG_STEP && !(r->target.caps & AAR_DBG_CAP_STEP))
               ? AAR_E_NOSYS : action(r, op, 0, 0);

        if (rc == AAR_OK)
            r->state = RUNNING;
        else
            error_reply(r, rc);
        return;
    }

invalid:
    error_reply(r, AAR_E_INVAL);
}

static void regs_reply(struct aar_gdb_rsp *r, const uint8_t *p, const uint8_t *end,
                       int whole)
{
    size_t len = AAR_DBG_A32_REG_BYTES, offset = 0, count = len;
    uint8_t *raw = read_space(r);
    int rc;

    if (!whole) {
        uint32_t reg;
        if (!parse_u32(&p, end, &reg) || p != end) {
            error_reply(r, AAR_E_INVAL);
            return;
        }
        if (reg < 16) {
            offset = 4 * reg;
            count = 4;
        } else if (reg == CPSR_REG) {
            offset = 16 * 4;
            count = 4;
        } else if (reg >= D0_REG && reg < FPSCR_REG) {
            offset = 17 * 4 + 8 * (reg - D0_REG);
            count = 8;
        } else if (reg == FPSCR_REG) {
            offset = AAR_DBG_A32_REG_BYTES - 4;
            count = 4;
        } else {
            error_reply(r, AAR_E_INVAL);
            return;
        }
    }
    rc = r->target.command(r->target.ctx, AAR_DBG_READ_REGS, 0, 0, raw, &len);
    if (rc != AAR_OK)
        error_reply(r, rc);
    else if (len != AAR_DBG_A32_REG_BYTES)
        error_reply(r, AAR_E_IO);
    else
        hex_reply(r, raw + offset, count);
}

static void mem_reply(struct aar_gdb_rsp *r, const uint8_t *p, const uint8_t *end)
{
    uint32_t addr, count;
    size_t len;
    uint8_t *raw = read_space(r);
    int rc;

    if (!parse_pair(p, end, &addr, &count) || count == 0 || count > AAR_DBG_DATA_MAX ||
        count > UINT32_MAX - addr) {
        error_reply(r, AAR_E_INVAL);
        return;
    }
    len = count;
    rc = r->target.command(r->target.ctx, AAR_DBG_READ_MEM, addr, 0, raw, &len);
    if (rc != AAR_OK)
        error_reply(r, rc);
    else if (len == 0 || len > count)
        error_reply(r, AAR_E_IO);
    else
        hex_reply(r, raw, len);
}

static void break_reply(struct aar_gdb_rsp *r, const uint8_t *p, const uint8_t *end)
{
    uint32_t addr, kind;
    unsigned op = p[0] == 'Z' ? AAR_DBG_BREAK_ADD : AAR_DBG_BREAK_REMOVE;

    if (end - p < 2 || p[1] != '0') {
        frame(r, 0); /* no Z1 hardware breakpoints or watchpoints */
    } else if (end - p < 3 || p[2] != ',' ||
               !parse_pair(p + 3, end, &addr, &kind) || kind != 4 ||
               (addr & 3u) != 0u) {
        error_reply(r, AAR_E_INVAL);
    } else if (!(r->target.caps & AAR_DBG_CAP_BREAK)) {
        error_reply(r, AAR_E_NOSYS);
    } else {
        status_reply(r, action(r, op, addr, kind));
    }
}

static void feature_reply(struct aar_gdb_rsp *r, const uint8_t *p, const uint8_t *end)
{
    uint32_t offset, count;
    size_t left, n = 0;
    uint8_t *out = r->reply + 2;

    if (!parse_pair(p, end, &offset, &count) || count == 0) {
        error_reply(r, AAR_E_INVAL);
        return;
    }
    left = offset < sizeof(target_xml) - 1 ? sizeof(target_xml) - 1 - offset : 0;
    while (n < left && n < count) {
        uint8_t b = (uint8_t)target_xml[offset + n];
        int escape = b == '$' || b == '#' || b == '}' || b == '*';
        if (out + escape >= r->reply + 1 + AAR_GDB_PACKET_MAX)
            break;
        if (escape) {
            *out++ = '}';
            b ^= 0x20;
        }
        *out++ = b;
        n++;
    }
    r->reply[1] = n == left ? 'l' : 'm';
    frame(r, (size_t)(out - (r->reply + 1)));
}

/* p points to a non-NUL-terminated packet; only the literal is a C string. */
static int starts_with(const uint8_t *p, size_t len, const char *literal)
{
    size_t n = strlen(literal);
    return len >= n && memcmp(p, literal, n) == 0;
}

static int equals(const uint8_t *p, size_t len, const char *literal)
{
    size_t n = strlen(literal);
    return len == n && memcmp(p, literal, n) == 0;
}

static void query_reply(struct aar_gdb_rsp *r, const uint8_t *p, size_t len)
{
    static const char features[] = "qXfer:features:read:target.xml:";
    uint8_t *out = r->reply + 1;

    if (equals(p, len, "qSupported") || starts_with(p, len, "qSupported:")) {
        out = put_text(out, "PacketSize=");
        out = put_u32(out, AAR_GDB_PACKET_MAX);
        out = put_text(out, ";qXfer:features:read+;vContSupported+");
    } else if (starts_with(p, len, features)) {
        feature_reply(r, p + sizeof(features) - 1, p + len);
        return;
    } else if (equals(p, len, "qOffsets")) {
        out = put_u32(put_text(out, "Text="), r->load_bias);
        out = put_u32(put_text(out, ";Data="), r->load_bias);
        out = put_u32(put_text(out, ";Bss="), r->load_bias);
    } else if (equals(p, len, "qC")) {
        out = put_text(out, "QC1");
    } else if (equals(p, len, "qfThreadInfo")) {
        out = put_text(out, "m1");
    } else if (equals(p, len, "qsThreadInfo")) {
        out = put_text(out, "l");
    }
    frame(r, (size_t)(out - (r->reply + 1)));
}

static void dispatch(struct aar_gdb_rsp *r)
{
    const uint8_t *p = r->input;
    size_t len = r->request_len;
    const uint8_t *end = p + len;

    if (len == 0) {
        frame(r, 0);
        return;
    }
    switch (p[0]) {
    case '?':
        if (len != 1)
            break;
        byte_reply(r, 'T', r->signal);
        return;
    case 'q':
        query_reply(r, p, len);
        return;
    case 'g':
        if (len != 1)
            break;
        regs_reply(r, end, end, 1);
        return;
    case 'p':
        regs_reply(r, p + 1, end, 0);
        return;
    case 'm':
        mem_reply(r, p + 1, end);
        return;
    case 'H':
        if (len >= 3 && (p[1] == 'c' || p[1] == 'g') && is_thread(p + 2, end, 1))
            text_reply(r, "OK");
        else
            error_reply(r, AAR_E_INVAL);
        return;
    case 'T':
        if (is_thread(p + 1, end, 0))
            text_reply(r, "OK");
        else
            error_reply(r, AAR_E_INVAL);
        return;
    case 'c':
    case 's':
    case 'C':
    case 'S':
        resume_reply(r, p, end, 0);
        return;
    case 'v':
        if (equals(p, len, "vCont?")) {
            text_reply(r, r->target.caps & AAR_DBG_CAP_STEP
                          ? "vCont;c;C;s;S" : "vCont;c;C");
            return;
        }
        if (len <= 6 || !starts_with(p, len, "vCont;"))
            break;
        resume_reply(r, p + 6, end, 1);
        return;
    case 'Z':
    case 'z':
        break_reply(r, p, end);
        return;
    case 'D':
        if (len == 1) {
            int rc = action(r, AAR_DBG_DETACH, 0, 0);
            if (rc == AAR_OK)
                r->state = ENDING;
            status_reply(r, rc);
            return;
        }
        break;
    }
    frame(r, 0);
}

static void frame_start(struct aar_gdb_rsp *r)
{
    r->rx_state = RX_DATA;
    r->rx_len = 0;
    r->checksum = 0;
    r->rx_oversize = 0;
    r->rx_different = 0;
}

static void frame_end(struct aar_gdb_rsp *r, int low)
{
    r->rx_state = RX_IDLE;
    if (r->rx_oversize || r->check_high > 15 || low < 0 ||
        r->checksum != ((r->check_high << 4) | low)) {
        r->ack = '-';
        return;
    }
    if (r->request_open) {
        /* An ACK for our request or a response may have been lost. Only the
         * exact in-flight request can be repeated until its reply is ACKed. */
        if (r->rx_len != r->request_len || r->rx_different) {
            r->ack = '-';
        } else {
            r->ack = '+';
            r->sent = 0;
        }
    } else if (r->reply_len) {
        r->ack = '-'; /* an unsolicited exit is already in flight */
    } else {
        r->ack = '+';
        r->request_len = r->rx_len;
        r->request_open = 1;
        dispatch(r);
    }
}

static void emit_exit(struct aar_gdb_rsp *r)
{
    r->state = ENDING;
    byte_reply(r, r->terminal, r->terminal_value);
}

static void receive_ack(struct aar_gdb_rsp *r, uint8_t ack)
{
    if (!r->reply_len)
        return;
    r->sent = 0;
    if (ack == '+') {
        r->reply_len = 0;
        r->request_open = 0;
        if (r->state == ENDING)
            r->state = FINISHED;
        else if (r->state == EXIT_PENDING)
            emit_exit(r);
    }
}

static void receive(struct aar_gdb_rsp *r, uint8_t b)
{
    /* A raw '$' cannot be in a framed payload; even binary commands escape
     * it. Restart immediately when a truncated frame is followed by it. */
    if (b == '$') {
        if (r->rx_state != RX_IDLE)
            r->ack = '-';
        frame_start(r);
        return;
    }
    switch (r->rx_state) {
    case RX_IDLE:
        if (b == '+' || b == '-')
            receive_ack(r, b);
        else if (b == 3 && r->state == RUNNING && action(r, AAR_DBG_HALT, 0, 0) == AAR_OK)
            r->state = HALTING;
        break;
    case RX_DATA:
        if (b == '#') {
            r->rx_state = RX_HIGH;
        } else if (r->rx_len == AAR_GDB_PACKET_MAX) {
            r->rx_oversize = 1;
        } else {
            if (r->request_open) {
                if (r->rx_len >= r->request_len || b != r->input[r->rx_len])
                    r->rx_different = 1;
            } else {
                r->input[r->rx_len] = b;
            }
            r->rx_len++;
            r->checksum = (uint8_t)(r->checksum + b);
        }
        break;
    case RX_HIGH:
        r->check_high = (uint8_t)hex_digit(b);
        r->rx_state = RX_LOW;
        break;
    case RX_LOW:
        frame_end(r, hex_digit(b));
        break;
    }
}

void aar_gdb_rsp_init(struct aar_gdb_rsp *r, const struct aar_gdb_target *target,
                      uint32_t load_bias)
{
    memset(r, 0, offsetof(struct aar_gdb_rsp, input));
    r->target = *target;
    r->load_bias = load_bias;
    r->signal = 5;
}

size_t aar_gdb_rsp_feed(struct aar_gdb_rsp *r, const uint8_t *data, size_t len)
{
    size_t n = 0;
    while (n < len && !r->ack && r->sent == r->reply_len && r->state != FINISHED)
        receive(r, data[n++]);
    return n;
}

const uint8_t *aar_gdb_rsp_peek(const struct aar_gdb_rsp *r, size_t *len)
{
    if (r->ack) {
        *len = 1;
        return &r->ack;
    }
    *len = r->reply_len - r->sent;
    return *len ? r->reply + r->sent : NULL;
}

void aar_gdb_rsp_advance(struct aar_gdb_rsp *r, size_t len)
{
    if (r->ack) {
        if (len)
            r->ack = 0;
    } else {
        r->sent += len;
    }
}

void aar_gdb_rsp_stop(struct aar_gdb_rsp *r, uint8_t signal)
{
    if (aar_gdb_rsp_running(r)) {
        r->state = STOPPED;
        byte_reply(r, 'T', signal);
    }
    if (r->state == STOPPED)
        r->signal = signal;
}

static void report_exit(struct aar_gdb_rsp *r, uint8_t kind, uint8_t value)
{
    if (r->state >= EXIT_PENDING)
        return;
    r->terminal = kind;
    r->terminal_value = value;
    if (r->reply_len)
        r->state = EXIT_PENDING;
    else
        emit_exit(r);
}

void aar_gdb_rsp_exit(struct aar_gdb_rsp *r, uint8_t status)
{
    report_exit(r, 'W', status);
}

void aar_gdb_rsp_terminate(struct aar_gdb_rsp *r, uint8_t signal)
{
    report_exit(r, 'X', signal);
}

int aar_gdb_rsp_running(const struct aar_gdb_rsp *r)
{
    return r->state == RUNNING || r->state == HALTING;
}

int aar_gdb_rsp_finished(const struct aar_gdb_rsp *r)
{
    return r->state == FINISHED;
}
