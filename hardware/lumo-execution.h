/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Host-only application observations in the ARM translator (target/arm/tcg).
 * sx7-execution.patch calls sx7b_observe_entry() at the start of each
 * translation block. Blocks whose page prefix matches an entry of the
 * runtime table in lumo-markers.h get host flag and counter updates in the
 * video observation page. With no table loaded nothing is generated.
 * Never change an ARM register, memory access, instruction, interrupt or the
 * result of a guest operation. */
#ifndef LUMO_SX7B_EXECUTION_H
#define LUMO_SX7B_EXECUTION_H

#include "hw/misc/lumo-markers.h"

extern uint8_t *sx7b_observation_page;
extern uint8_t *sx7a_tls_page;

/* Restrict shared-library observations to the normal-world local API
 * server while its certificate read is active. Keep this process-local
 * comparison token outside all guest and host observation pages. The
 * server does its single synchronous read before spawning workers. */
static uint64_t sx7a_reader_context, sx7a_helper_context;

static TCGv_i32 sx7a_match_reader(const SX7BMarker *m)
{
    bool helper = m->kind == SX7_TLS_GATE || m->kind == SX7_TLS_BEGIN || m->kind == SX7_TLS_END;
    bool start = m->kind == SX7_PEM_BEGIN || m->kind == SX7_TLS_BEGIN;
    TCGv_ptr active = tcg_constant_ptr(helper ? &sx7a_helper_context : &sx7a_reader_context);
    if (m->kind == SX7_PEM_END || m->kind == SX7_TLS_END) {
        tcg_gen_st_i64(tcg_constant_i64(0), active, 0);
    }
    if (m->kind != SX7_PEM_READER && m->kind != SX7_TLS_GATE && !start) {
        return tcg_constant_i32(1);
    }
    TCGv_i64 context = tcg_temp_new_i64();
    tcg_gen_ld_i64(context, tcg_env, offsetof(CPUARMState, cp15.ttbr0_ns));
    tcg_gen_addi_i64(context, context, 1);
    if (start) {
        tcg_gen_st_i64(context, active, 0);
        return tcg_constant_i32(1);
    }
    TCGv_i64 reader = tcg_temp_new_i64();
    TCGv_i32 match = tcg_temp_new_i32();
    tcg_gen_ld_i64(reader, active, 0);
    tcg_gen_setcond_i64(TCG_COND_EQ, reader, reader, context);
    tcg_gen_extrl_i64_i32(match, reader);
    return match;
}

static void sx7b_observe_entry(DisasContext *dc, CPUARMState *env)
{
    DisasContextBase *base = &dc->base;
    unsigned offset = base->pc_first & 4095;
    const uint8_t *host = base->host_addr[0];

    /* Only the first instruction of a normal user block on a RAM page.
     * Do not request another guest access or follow a guest pointer. */
    if (!sx7b_marker_count || !sx7b_observation_page || !dc->user || base->pc_first != base->pc_next ||
        !host || ((uintptr_t)host & 4095) != offset || arm_is_secure(env)) {
        return;
    }
    g_autofree char *digest = NULL;
    for (unsigned i = 0; i < sx7b_marker_count; i++) {
        const SX7BMarker *m = &sx7b_markers[i];
        if (m->offset != offset) {
            continue;
        }
        /* The private installed card and recovery runs never opt in. */
        if (m->kind != SX7_ENTRY && !sx7a_tls_page) {
            continue;
        }
        if (!digest) {
            digest = g_compute_checksum_for_data(G_CHECKSUM_SHA256, host - offset, 256);
        }
        if (!digest || strcmp(m->sha256, digest)) {
            continue;
        }
        /* Translation alone cannot set a flag. As in QEMU's inline plugin
         * counters, find the executing core at runtime. A shared block can
         * run on multiple threads. Each of the four cores owns one byte. */
        TCGv_i32 index = tcg_temp_new_i32();
        TCGv_ptr slot = tcg_temp_new_ptr();
        uint8_t *group = sx7b_observation_page + SX7B_FIRST + i * 4;

        tcg_gen_ld_i32(index, tcg_env, offsetof(CPUState, cpu_index) - sizeof(CPUState));
        tcg_gen_andi_i32(index, index, 3);
        tcg_gen_ext_i32_ptr(slot, index);
        tcg_gen_add_ptr(slot, slot, tcg_constant_ptr(group));
        /* Keep sticky startup flags separate from wrapping per-core counts. */
        TCGv_i32 hit = sx7a_match_reader(m);
        TCGv_i32 flag = tcg_temp_new_i32();
        tcg_gen_ld8u_i32(flag, slot, 0);
        tcg_gen_or_i32(flag, flag, hit);
        tcg_gen_st8_i32(flag, slot, 0);
        TCGv_i32 count = tcg_temp_new_i32();
        tcg_gen_ld8u_i32(count, slot, 2048);
        tcg_gen_add_i32(count, count, hit);
        tcg_gen_st8_i32(count, slot, 2048);
        if (m->kind == SX7_FILE_RESULT) {
            /* Only the two fixed fwrite/fclose returns in normal user
             * mode. Count a zero return without saving the return value,
             * reading a file, following a pointer or changing guest state. */
            TCGv_i32 zero = tcg_temp_new_i32();
            tcg_gen_setcondi_i32(TCG_COND_EQ, zero, cpu_R[0], 0);
            tcg_gen_ld8u_i32(count, slot, 1024);
            tcg_gen_add_i32(count, count, zero);
            tcg_gen_st8_i32(count, slot, 1024);
        }
        break;
    }
}
#endif
