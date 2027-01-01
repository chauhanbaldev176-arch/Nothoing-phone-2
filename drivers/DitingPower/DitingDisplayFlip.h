/* SPDX-License-Identifier: BSD-2-Clause-Patent */
// pong_flip: a second scanout buffer behind the first in the boot loader's display-reserved memory. Only the source address of the live
// pipes and their flush bits are written; format, stride, routing and timing stay the boot loader's. No waiting here: the caller polls.
#pragma once
#include "DitingDisplayPresentation.h"

namespace DitingDisplay {
// SSPP bits of CTL_FLUSH in Pipe[] order: VIG0..3, DMA0..3 (Linux dpu_hw_ctl.c).
constexpr uint8_t PipeFlushBit[8] = {0, 1, 2, 18, 11, 12, 24, 25};
struct FlipIo { Io reader; bool (*write)(void *, Region, uint32_t, uint32_t); };
enum FlipPhase { FlipOff, FlipReady, FlipFailed };
enum FlipError { FlipNone, FlipDisplay, FlipCtl, FlipNoPipe, FlipBusy, FlipChanged, FlipIoError, FlipLate, FlipPlugin };
struct Flip {
    static constexpr uint32_t Bytes = 0xa00000;            // from one buffer to the next, more than one 1080x2412 frame
    static constexpr uint32_t Source = 0x14, Live = 0xa4;  // SSPP_SRC0_ADDR (what we ask for) and SSPP_CURRENT_SRC0_ADDR (what is fetched)
    uint32_t phase = FlipOff, error = FlipNone, shown = 0, base = 0, ctl = 0, flush = 0, source[8]{};

    bool fail(uint32_t why) {phase = FlipFailed; error = why; return false;}
    bool at(const FlipIo &io, uint32_t reg, uint32_t slot) const {
        for (unsigned i = 0; i < 8; ++i) if (source[i]) {
            uint32_t value = 0;
            if (!io.reader.read(io.reader.cookie, Mdp, Pipe[i] + reg, &value) || value != source[i] + slot * Bytes) return false;
        }
        return true;
    }
    // Reads only. Every condition is a fact the later writes rest on; the picture must be coming from the first buffer now.
    bool arm(const Board &board, const Snapshot &s, const FlipIo &io, uint32_t framebuffer, uint32_t stride) {
        if (phase != FlipOff) return phase == FlipReady;
        if (refreshMismatch(board, s)) return fail(FlipDisplay);
        base = framebuffer; ctl = flush = shown = 0;
        for (unsigned i = 0; i < 6; ++i) if (s.ctl[i][2] == 2) {
            if (ctl) return fail(FlipCtl);
            ctl = Ctl[i] + 0x18;
            if (s.ctl[i][1]) return fail(FlipBusy);
        }
        for (unsigned i = 0; i < 8; ++i) {
            uint32_t live = 0; source[i] = 0;
            const uint32_t address = s.pipe[i][1];
            // A split picture may start its right half within the first row.
            if (!s.pipe[i][0] || address < base || address - base >= stride) continue;
            if (!io.reader.read(io.reader.cookie, Mdp, Pipe[i] + Live, &live)) return fail(FlipIoError);
            if (live != address) continue;
            source[i] = address; flush |= 1u << PipeFlushBit[i];
        }
        if (!flush) return fail(FlipNoPipe);
        phase = FlipReady; return true;
    }
    bool put(const FlipIo &io, uint32_t slot) {
        for (unsigned i = 0; i < 8; ++i)
            if (source[i] && !io.write(io.reader.cookie, Mdp, Pipe[i] + Source, source[i] + slot * Bytes)) return false;
        return io.write(io.reader.cookie, Mdp, ctl, flush);
    }
    bool post(const FlipIo &io, uint32_t slot) {
        uint32_t pending = 0;
        if (!io.reader.read(io.reader.cookie, Mdp, ctl, &pending)) return fail(FlipIoError);
        if (pending) return fail(FlipBusy);
        if (!at(io, Source, shown)) return fail(FlipChanged);  // somebody else drives the pipes
        return put(io, slot) || fail(FlipIoError);
    }
    // Non-blocking mailbox overwrite when a newer frame finishes before the prior pending flip latched (0 us wait).
    bool supersede(const FlipIo &io, uint32_t prevSlot, uint32_t newSlot) {
        if (!at(io, Source, prevSlot)) return false;
        return put(io, newSlot) || fail(FlipIoError);
    }
    // The flush bit alone does not say that the address was taken, so the fetch address must agree.
    bool latched(const FlipIo &io, uint32_t slot) {
        uint32_t pending = 0;
        if (!io.reader.read(io.reader.cookie, Mdp, ctl, &pending) || (pending & flush) || !at(io, Live, slot)) return false;
        shown = slot; return true;
    }
    // After a failure every picture is drawn in the first buffer; asks for it again until the pipes really fetch it.
    void restore(const FlipIo &io) {
        if (phase != FlipFailed || !flush || latched(io, 0)) return;
        put(io, 0);
    }
};
}
