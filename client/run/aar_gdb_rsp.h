/*
 * All-stop GDB Remote Serial Protocol for one A32 app. No transport or host I/O.
 * Copyright (C) 2024-2026, Dimitris Panokostas / BlitterStudio
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_GDB_RSP_H
#define AAR_GDB_RSP_H

#include <stddef.h>
#include <stdint.h>

#include <aar/debug.h>

#define AAR_GDB_PACKET_MAX (2u * AAR_DBG_DATA_MAX)

struct aar_gdb_target {
    void *ctx;
    /* Synchronous, bounded, and must not reenter the engine. Return AAR_OK or
     * negative AAR_E_*. The op is one of AAR_DBG_* in <aar/debug.h>.
     * For READ_REGS, data has capacity AAR_DBG_A32_REG_BYTES: return r0..r15,
     * CPSR, d0..d31, FPSCR in little-endian order (328 bytes, no FPA slots).
     * For READ_MEM, address is an app VA and *len is the requested capacity
     * (1..AAR_DBG_DATA_MAX). Both reads set *len to the bytes actually read.
     * Other ops take NULL data and len. Breakpoint ops take an app VA and the
     * GDB kind in arg (2 Thumb, 3 Thumb-2, 4 ARM); otherwise arg is zero.
     * Address is zero when not used. HALT, CONTINUE and STEP accept the action;
     * the corresponding stop or exit is reported separately. The callback
     * must enforce the selected app's address space and permissions. */
    int (*command)(void *ctx, unsigned op, uint32_t address, uint32_t arg,
                   uint8_t *data, size_t *len);
    unsigned can_step; /* advertise vCont;s only when the target supports step */
};

/* Caller-owned storage. Treat all fields as private. */
struct aar_gdb_rsp {
    struct aar_gdb_target target;
    uint32_t load_bias;
    size_t rx_len, request_len, reply_len, sent;
    uint8_t state, signal, terminal, terminal_value;
    uint8_t rx_state, checksum, check_high, ack;
    uint8_t rx_oversize, rx_different, request_open;
    uint8_t input[AAR_GDB_PACKET_MAX], reply[AAR_GDB_PACKET_MAX + 4u];
};

/* Starts stopped with GDB SIGTRAP (5). load_bias is the ELF relocation delta. */
void aar_gdb_rsp_init(struct aar_gdb_rsp *rsp, const struct aar_gdb_target *target,
                      uint32_t load_bias);

/* Consume through the next output boundary; retain and retry any unconsumed
 * input once output drains. Returns zero if output already waits. All calls
 * on a session must be serialized by the caller. */
size_t aar_gdb_rsp_feed(struct aar_gdb_rsp *rsp, const uint8_t *data, size_t len);

/* The current output span, or NULL with *len = 0. ACK and response may be
 * separate spans. Advance by the number of bytes written (at most *len). */
const uint8_t *aar_gdb_rsp_peek(const struct aar_gdb_rsp *rsp, size_t *len);
void aar_gdb_rsp_advance(struct aar_gdb_rsp *rsp, size_t len);

/* Use GDB signal numbers (nonzero), not host signal numbers. While running,
 * stop completes the pending resume; while stopped it updates the '?' reply.
 * Exit/terminate sends a final W/X reply, after any response already in flight.
 * Exit status is the low 8 bits of the app's normal exit code. */
void aar_gdb_rsp_stop(struct aar_gdb_rsp *rsp, uint8_t signal);
void aar_gdb_rsp_exit(struct aar_gdb_rsp *rsp, uint8_t status);
void aar_gdb_rsp_terminate(struct aar_gdb_rsp *rsp, uint8_t signal);

/* Running includes the interval after accepting HALT but before a stop/exit.
 * Finished means the final exit or successful detach response was ACKed. */
int aar_gdb_rsp_running(const struct aar_gdb_rsp *rsp);
int aar_gdb_rsp_finished(const struct aar_gdb_rsp *rsp);

#endif
