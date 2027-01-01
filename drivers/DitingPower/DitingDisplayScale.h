/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SM8475 DPU 8.1 QSEED3LITE hardware scaler (720x1608 -> 1080x2412, exact 1.5x upscale).
 * Register layout verified from pong's fdt.dts (qseedv3lite, version 0x3001, VIG+0xa00)
 * and NamiOS/xnu/src/iokit/Kernel/arm/nami/qcom/NamiFramebuffer.cpp:6250-6315.
 * Handles both single-pipe VIG0 (flush=0x1, observed live on pong) and dual-pipe VIG0+VIG1 (flush=0x3).
 * Zero XNU dependencies: host-tested via tests/test_pong_display_scale.py. */
#pragma once
#include "DitingDisplayFlip.h"

namespace DitingDisplay {

struct ScaleIo {
    Io reader;
    bool (*write)(void *, Region, uint32_t, uint32_t);
};

enum ScalePhase { ScaleOff, ScalePrepared, ScaleActive, ScaleFailed };
enum ScaleError {
    ScaleNone = 0,
    ScaleArgs,
    ScaleDisplay,
    ScaleCtl,
    ScaleNoPipe,
    ScaleNotVig,
    ScaleVersion,
    ScaleGeometry,
    ScaleIoError,
    ScaleBusy,
};

struct ScalePipePlan {
    uint32_t index;       /* 0..3 (VIG0..VIG3) */
    uint32_t base;        /* MDP offset (0x5000, 0x7000, ...) */
    uint32_t src_x;       /* crop X in logical buffer */
    uint32_t src_w;       /* crop width fetched by this pipe */
    uint32_t dst_w;       /* output width on glass */
    uint32_t dst_h;       /* output height on glass */
    uint32_t phase_h;     /* Q21 initial horizontal phase */
    uint32_t step_h;      /* Q21 horizontal step */
    uint32_t step_v;      /* Q21 vertical step */
    uint32_t stride_hi;   /* preserved upper 16 bits of SSPP_YSTRIDE0 */
    uint32_t format;      /* SSPP_FORMAT (bit 8 = alpha) */
    uint32_t op_mode;     /* QS_OP_MODE value */
    /* Original values saved before any write, for clean restore(). */
    uint32_t old_src_size, old_src_img, old_src_xy, old_stride, old_qs_op;
    uint32_t old_pe[3][3];
};

struct Scaler {
    static constexpr uint32_t SsppSrcSize  = 0x000u;
    static constexpr uint32_t SsppSrcImg   = 0x004u;
    static constexpr uint32_t SsppSrcXy    = 0x008u;
    static constexpr uint32_t SsppOutSize  = 0x00cu;
    static constexpr uint32_t SsppStride0  = 0x024u;
    static constexpr uint32_t SsppFormat   = 0x030u;
    static constexpr uint32_t SsppPeBase   = 0x100u; /* +0x10*c + 4*r */
    static constexpr uint32_t QsVersion    = 0xa00u;
    static constexpr uint32_t QsOpMode     = 0xa04u;
    static constexpr uint32_t QsStepYH     = 0xa10u;
    static constexpr uint32_t QsStepYV     = 0xa14u;
    static constexpr uint32_t QsStepUvH    = 0xa18u;
    static constexpr uint32_t QsStepUvV    = 0xa1cu;
    static constexpr uint32_t QsPreload    = 0xa20u;
    static constexpr uint32_t QsSrcSize    = 0xa40u;
    static constexpr uint32_t QsSrcSizeUv  = 0xa44u;
    static constexpr uint32_t QsDstSize    = 0xa48u;
    static constexpr uint32_t QsInitYH     = 0xa90u;
    static constexpr uint32_t QsInitYV     = 0xa94u;
    static constexpr uint32_t QsInitUvH    = 0xa98u;
    static constexpr uint32_t QsInitUvV    = 0xa9cu;
    static constexpr uint32_t QsPreloadDef = 0x03040304u; /* H preload=4, V preload=3 */

    uint32_t phase = ScaleOff, error = ScaleNone;
    uint32_t src_w = 0, src_h = 0, dst_w = 0, dst_h = 0, stride = 0;
    uint32_t ctl = 0, flush = 0, pipe_count = 0, qs_version = 0;
    ScalePipePlan pipes[2]{};

    static inline bool allowedOffset(uint32_t ctlOff, uint32_t off) {
        if (off == ctlOff) return true;
        for (unsigned i = 0; i < 4; ++i) {
            const uint32_t b = Pipe[i];
            if (off < b || off >= b + 0xb00u) continue;
            const uint32_t r = off - b;
            if (r == SsppSrcSize || r == SsppSrcImg || r == SsppSrcXy || r == SsppStride0 ||
                (r >= SsppPeBase && r < SsppPeBase + 0x2cu && ((r - SsppPeBase) % 0x10u) < 0x0cu) ||
                r == QsOpMode || (r >= QsStepYH && r <= QsPreload) ||
                (r >= QsSrcSize && r <= QsDstSize) || (r >= QsInitYH && r <= QsInitUvV)) {
                return true;
            }
        }
        return false;
    }

    bool fail(uint32_t why) { phase = ScaleFailed; error = why; return false; }

    /* Strictly read-only pre-flight. Writes ZERO registers. */
    bool prepare(const Board &board, const Snapshot &s, const ScaleIo &io,
                 uint32_t fb_phys, uint32_t panel_w, uint32_t panel_h, uint32_t want_w, uint32_t want_h) {
        if (phase != ScaleOff) return phase == ScalePrepared || phase == ScaleActive;
        if (!want_w || !want_h || want_w > panel_w || want_h > panel_h || want_w * 4u > 0xffffu) {
            return fail(ScaleArgs);
        }
        if (refreshMismatch(board, s)) return fail(ScaleDisplay);
        ctl = flush = pipe_count = qs_version = 0;
        for (unsigned i = 0; i < 6; ++i) {
            if (s.ctl[i][2] == 2) {
                if (ctl) return fail(ScaleCtl);
                ctl = Ctl[i] + 0x18u;
                if (s.ctl[i][1]) return fail(ScaleBusy);
            }
        }
        if (!ctl) return fail(ScaleCtl);
        /* Find every live pipe fetching the boot framebuffer. Must all be VIG (0..3). */
        uint32_t live_idx[2]{}, live_dw[2]{}, live_dh[2]{}, live_ver[2]{}, live_fmt[2]{}, live_str[2]{};
        for (unsigned i = 0; i < 8; ++i) {
            const uint32_t addr = s.pipe[i][1];
            if (!s.pipe[i][0] || addr < fb_phys || addr - fb_phys >= panel_w * 4u) continue;
            if (i >= 4u) return fail(ScaleNotVig); /* DMA pipe has no QSEED3LITE */
            if (pipe_count >= 2u) return fail(ScaleGeometry);
            uint32_t out_sz = 0, ver = 0;
            if (!io.reader.read(io.reader.cookie, Mdp, Pipe[i] + SsppOutSize, &out_sz) ||
                !io.reader.read(io.reader.cookie, Mdp, Pipe[i] + QsVersion, &ver)) {
                return fail(ScaleIoError);
            }
            if (ver < 0x2000u) return fail(ScaleVersion);
            live_idx[pipe_count] = i;
            live_dw[pipe_count]  = out_sz & 0xffffu;
            live_dh[pipe_count]  = out_sz >> 16;
            live_ver[pipe_count] = ver;
            live_fmt[pipe_count] = s.pipe[i][3];
            live_str[pipe_count] = s.pipe[i][2];
            pipe_count++;
        }
        if (!pipe_count) return fail(ScaleNoPipe);
        uint32_t total_dw = 0;
        const uint32_t dh = live_dh[0];
        for (unsigned p = 0; p < pipe_count; ++p) {
            if (live_ver[p] != live_ver[0]) return fail(ScaleVersion);
            if (!live_dw[p] || live_dh[p] != dh) return fail(ScaleGeometry);
            total_dw += live_dw[p];
        }
        if (total_dw != panel_w || dh != panel_h) return fail(ScaleGeometry);
        /* Verify aspect ratio matches closely (exact 3:2 for 720x1608 -> 1080x2412). */
        if ((uint64_t)want_w * panel_h != (uint64_t)want_h * panel_w) return fail(ScaleArgs);

        qs_version = live_ver[0];
        src_w = want_w; src_h = want_h;
        dst_w = panel_w; dst_h = panel_h;
        stride = want_w * 4u;

        const uint64_t step_x = ((1ULL << 21) * want_w + (panel_w / 2u)) / panel_w;
        const uint64_t step_y = ((1ULL << 21) * want_h + (panel_h / 2u)) / panel_h;
        if (step_x == 0 || step_x > 0xffffffULL || step_y == 0 || step_y > 0xffffffULL) {
            return fail(ScaleArgs);
        }

        uint32_t dst_x = 0;
        for (unsigned p = 0; p < pipe_count; ++p) {
            ScalePipePlan &pl = pipes[p];
            pl.index = live_idx[p];
            pl.base = Pipe[pl.index];
            pl.dst_w = live_dw[p];
            pl.dst_h = dh;
            pl.step_h = (uint32_t)step_x;
            pl.step_v = (uint32_t)step_y;
            pl.stride_hi = live_str[p] & 0xffff0000u;
            pl.format = live_fmt[p];
            const uint64_t pos = (uint64_t)dst_x * step_x;
            pl.src_x = (uint32_t)(pos >> 21);
            pl.phase_h = (uint32_t)(pos & 0x1fffffu);
            const uint32_t end_col = (uint32_t)((pos + (uint64_t)(pl.dst_w - 1u) * step_x) >> 21);
            pl.src_w = (pipe_count == 1u) ? want_w : (end_col - pl.src_x + 2u);
            if (pl.src_x + pl.src_w > want_w) pl.src_w = want_w - pl.src_x;
            /* QSEED3LITE bilinear: EN(0) | DIR_EN(3<<16) | 8BIT(14) | BLEND_CFG(31), plus alpha if SRCC3_EN(8). */
            pl.op_mode = 1u | (3u << 16) | (1u << 14) | (1u << 31);
            if (pl.format & (1u << 8)) pl.op_mode |= (1u << 10) | (1u << 29);
            /* Snapshot originals for restore(). */
            if (!io.reader.read(io.reader.cookie, Mdp, pl.base + SsppSrcSize, &pl.old_src_size) ||
                !io.reader.read(io.reader.cookie, Mdp, pl.base + SsppSrcImg,  &pl.old_src_img) ||
                !io.reader.read(io.reader.cookie, Mdp, pl.base + SsppSrcXy,   &pl.old_src_xy) ||
                !io.reader.read(io.reader.cookie, Mdp, pl.base + SsppStride0, &pl.old_stride) ||
                !io.reader.read(io.reader.cookie, Mdp, pl.base + QsOpMode,    &pl.old_qs_op)) {
                return fail(ScaleIoError);
            }
            for (unsigned c = 0; c < 3; ++c) {
                for (unsigned r = 0; r < 3; ++r) {
                    if (!io.reader.read(io.reader.cookie, Mdp, pl.base + SsppPeBase + 0x10u * c + 4u * r, &pl.old_pe[c][r])) {
                        return fail(ScaleIoError);
                    }
                }
            }
            flush |= 1u << PipeFlushBit[pl.index];
            dst_x += pl.dst_w;
        }
        phase = ScalePrepared;
        return true;
    }

    /* Programs VIG pipe(s) + QSEED3LITE and triggers CTL_FLUSH. Idempotent once ScaleActive. */
    bool apply(const ScaleIo &io) {
        if (phase == ScaleActive) return true;
        if (phase != ScalePrepared) return false;
        const uint32_t img = (src_h << 16) | src_w;
        for (unsigned p = 0; p < pipe_count; ++p) {
            const ScalePipePlan &pl = pipes[p];
            const uint32_t b = pl.base;
            const uint32_t src = (src_h << 16) | pl.src_w;
            const uint32_t dst = (pl.dst_h << 16) | pl.dst_w;
            if (!io.write(io.reader.cookie, Mdp, b + SsppStride0, pl.stride_hi | stride) ||
                !io.write(io.reader.cookie, Mdp, b + SsppSrcImg,  img) ||
                !io.write(io.reader.cookie, Mdp, b + SsppSrcXy,   pl.src_x) ||
                !io.write(io.reader.cookie, Mdp, b + SsppSrcSize, src)) return fail(ScaleIoError);
            for (unsigned c = 0; c < 3; ++c) {
                if (!io.write(io.reader.cookie, Mdp, b + SsppPeBase + 0x10u * c + 0u, 0u) ||
                    !io.write(io.reader.cookie, Mdp, b + SsppPeBase + 0x10u * c + 4u, 0u) ||
                    !io.write(io.reader.cookie, Mdp, b + SsppPeBase + 0x10u * c + 8u, src)) return fail(ScaleIoError);
            }
            if (!io.write(io.reader.cookie, Mdp, b + QsStepYH,    pl.step_h) ||
                !io.write(io.reader.cookie, Mdp, b + QsStepUvH,   pl.step_h) ||
                !io.write(io.reader.cookie, Mdp, b + QsStepYV,    pl.step_v) ||
                !io.write(io.reader.cookie, Mdp, b + QsStepUvV,   pl.step_v) ||
                !io.write(io.reader.cookie, Mdp, b + QsInitYH,    pl.phase_h) ||
                !io.write(io.reader.cookie, Mdp, b + QsInitUvH,   pl.phase_h) ||
                !io.write(io.reader.cookie, Mdp, b + QsInitYV,    0u) ||
                !io.write(io.reader.cookie, Mdp, b + QsInitUvV,   0u) ||
                !io.write(io.reader.cookie, Mdp, b + QsPreload,   QsPreloadDef) ||
                !io.write(io.reader.cookie, Mdp, b + QsSrcSize,   src) ||
                !io.write(io.reader.cookie, Mdp, b + QsSrcSizeUv, src) ||
                !io.write(io.reader.cookie, Mdp, b + QsDstSize,   dst) ||
                !io.write(io.reader.cookie, Mdp, b + QsOpMode,    pl.op_mode)) return fail(ScaleIoError);
        }
        if (!io.write(io.reader.cookie, Mdp, ctl, flush)) return fail(ScaleIoError);
        phase = ScaleActive;
        return true;
    }

    /* Restore original 1080x2412 pipe configuration and flush. */
    bool restore(const ScaleIo &io) {
        if (phase != ScaleActive && phase != ScalePrepared) return false;
        for (unsigned p = 0; p < pipe_count; ++p) {
            const ScalePipePlan &pl = pipes[p];
            const uint32_t b = pl.base;
            (void)io.write(io.reader.cookie, Mdp, b + SsppStride0, pl.old_stride);
            (void)io.write(io.reader.cookie, Mdp, b + SsppSrcImg,  pl.old_src_img);
            (void)io.write(io.reader.cookie, Mdp, b + SsppSrcXy,   pl.old_src_xy);
            (void)io.write(io.reader.cookie, Mdp, b + SsppSrcSize, pl.old_src_size);
            for (unsigned c = 0; c < 3; ++c) {
                for (unsigned r = 0; r < 3; ++r) {
                    (void)io.write(io.reader.cookie, Mdp, b + SsppPeBase + 0x10u * c + 4u * r, pl.old_pe[c][r]);
                }
            }
            (void)io.write(io.reader.cookie, Mdp, b + QsOpMode, pl.old_qs_op);
        }
        const bool ok = io.write(io.reader.cookie, Mdp, ctl, flush);
        phase = ScaleOff;
        return ok;
    }
};

} // namespace DitingDisplay
