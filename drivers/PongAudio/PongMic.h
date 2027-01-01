// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * The bottom microphone up to the audio DSP: AMIC1 -> WCD938x ADC1 -> SoundWire (VA master, port 2) -> TX macro decimator 0
 * -> codec DMA TX3, one channel, 48 kHz. Order and register values are UniXNU_marble's (package/audio/MarbleVoiceSwr.h,
 * MarbleVoiceMic.h, MarbleVoicePorts.h, MarbleMicFrame.h, MarbleVoiceLpass.h at 5b99cfb, Copyright (c) 2026, UniXNU
 * contributors, BSD-2-Clause-Patent; SM7475 with the same codec), reduced to this one path. They were compared with
 * pong's device tree and vendor modules: docs/audio.md.
 *
 * Registers only: no samples pass here. The caller holds the DSP's votes for the LPASS macros, the codec block and the TX
 * core clock from before start() until after stop(); without them these registers must not be touched.
 * Io: read(bank, offset), write(bank, offset, value), codecReset(asserted), delay(microseconds).
 */
#ifndef PONG_MIC_H
#define PONG_MIC_H
#include <stdint.h>

enum PongMicBank : unsigned {PongMicVa, PongMicTx, PongMicSwr, PongMicLpi, PongMicSlew, PongMicBanks};
struct PongMicWindow {uint64_t address; uint32_t bytes;};
constexpr PongMicWindow kPongMicWindows[PongMicBanks] = {
    {0x033f0000, 0x1000}, {0x03220000, 0x1000}, {0x033b0000, 0x2000}, {0x03440000, 0xf000}, {0x034da000, 0x1000}};

template <class Io> struct PongMic {
    enum : unsigned {
        Frame50x2 = ((9600000 * 2 / (50 * 2 * 4000) - 1) << 16) | (1 << 3),        // idle bus, bank 0
        Frame50x16 = ((9600000 * 2 / (50 * 16 * 4000) - 1) << 16) | (1 << 3) | 7,  // bank 1 carries the microphone
        FrameMask = 0xff07ff, FifoBusy = 0x1f1f00, BankSwitchDone = 0x100000,
        IrqStatus = 0x200, IrqClear = 0x208, IrqEnable = 0x210, FifoWrite = 0x31c, FifoRead = 0x320, FifoStatus = 0x328,
        FifoData = 0x334, SlaveStatus = 0x1090, BankStatus = 0x104c, Link = 0x14, Decimator = 0x400,
        AnalogGain = 14,  // Android's "ADC1 Volume" for the speaker microphone, 1.5 dB steps
        MicBias = 35,     // 2750 mV, (mV - 1000) / 50
    };
    Io &io;
    const char *doing = "off";
    unsigned slot = 0, tag = 0, reg = 0, corner = 0;  // reg: the last codec register, for the log
    unsigned pins[4] = {}, slew = 0;
    bool clocked = false, attached = false;

    constexpr explicit PongMic(Io &access) : io(access) {}
    unsigned get(PongMicBank bank, unsigned offset) {return io.read(bank, offset);}
    bool set(PongMicBank bank, unsigned offset, unsigned mask, unsigned value, bool check = true) {
        const unsigned old = get(bank, offset);
        if (old == UINT32_MAX) return false;
        io.write(bank, offset, (old & ~mask) | value);
        return !check || (get(bank, offset) & mask) == value;
    }

    /* ---- the codec, through the SoundWire command FIFO ---- */

    bool ready() {
        return slot && (get(PongMicSwr, Link) & 1) && get(PongMicSwr, SlaveStatus) == 1u << (2 * slot) &&
               !(get(PongMicSwr, IrqStatus) & ~6u) && !(get(PongMicSwr, FifoStatus) & FifoBusy);
    }
    bool codecRead(unsigned r, unsigned &value) {
        reg = r;
        if (!ready()) return false;
        tag = tag == 14 ? 1 : tag + 1;
        io.delay(100);
        io.write(PongMicSwr, FifoRead, 1u << 24 | slot << 20 | tag << 16 | r);
        io.delay(250);
        for (unsigned i = 0; i < 30; ++i) {
            const unsigned waiting = (get(PongMicSwr, FifoStatus) >> 16) & 31;
            if (!waiting) {io.delay(500); continue;}
            const unsigned word = get(PongMicSwr, FifoData);
            value = word & 255;
            return waiting == 1 && ((word >> 8) & 15) == tag;
        }
        return false;
    }
    bool codecWrite(unsigned r, unsigned value) {
        reg = r;
        if (!ready()) return false;
        tag = tag == 14 ? 1 : tag + 1;
        io.write(PongMicSwr, FifoWrite, value << 24 | slot << 20 | tag << 16 | r);
        io.delay(150);
        for (unsigned i = 0; i < 20 && (get(PongMicSwr, FifoStatus) & FifoBusy); ++i) io.delay(100);
        return ready();
    }
    bool codec(unsigned r, unsigned mask, unsigned value) {
        unsigned old = 0, now = 0;
        if (!codecRead(r, old)) return false;
        if ((old & mask) == value) return true;
        return codecWrite(r, (old & ~mask) | value) && codecRead(r, now) && (now & mask) == value;
    }

    /* ---- clocks and the bus ---- */

    bool clocks() {
        doing = "macro clocks";
        // Never take over a clock or a bus somebody else runs.
        if ((get(PongMicVa, 0) & 1) || (get(PongMicVa, 4) & 3) || (get(PongMicVa, 8) & 3) || (get(PongMicTx, 0) & 1) ||
            (get(PongMicTx, 4) & 1) || (get(PongMicTx, Decimator) & 0x20)) return false;
        clocked = true;
        if (!set(PongMicVa, 0, 1, 1) || !set(PongMicVa, 4, 3, 3, false) || !set(PongMicVa, 4, 3, 1) ||
            !set(PongMicVa, 0x80, 2, 2) || !set(PongMicVa, 8, 3, 1)) return false;
        for (unsigned divider = 0xd0; divider <= 0xd8; divider += 4) if (!set(PongMicVa, divider, 0xee, 0xcc)) return false;
        io.delay(20);
        doing = "SoundWire master is not version 1.7";
        if (get(PongMicSwr, 0) != 0x01070000) return false;
        doing = "SoundWire master is in use";
        return !(get(PongMicSwr, 4) & 3) && !(get(PongMicSwr, Link) & 1);
    }
    void busReset() {
        const unsigned control = get(PongMicVa, 8) & ~3u;
        io.write(PongMicVa, 8, control);
        io.write(PongMicVa, 8, control | 2);
        io.write(PongMicVa, 8, control | 3);
        io.write(PongMicVa, 8, control | 1);
        io.delay(50);
    }
    bool bus() {
        constexpr unsigned lane[4] = {0, 1, 2, 14};
        doing = "SoundWire pins";
        io.codecReset(true);
        io.delay(100);
        io.codecReset(false);
        io.delay(2000);
        for (unsigned i = 0; i < 4; ++i) pins[i] = get(PongMicLpi, lane[i] * 0x1000);
        slew = get(PongMicSlew, 0);
        attached = true;
        for (unsigned i = 0; i < 4; ++i)  // function 1, 2 mA, the data lanes with bus hold
            if (!set(PongMicLpi, lane[i] * 0x1000, 0x3ff, i ? 6 : 4)) return false;
        if (!set(PongMicSlew, 0, 0xff, 0x55)) return false;
        doing = "SoundWire master set-up";
        busReset();
        io.write(PongMicSwr, IrqEnable, 0);  // polled: no interrupt handler here
        if (get(PongMicSwr, SlaveStatus)) return false;
        constexpr struct {uint16_t offset; uint32_t mask, value;} setup[] = {
            {0x101c, FrameMask, Frame50x2}, {0x500, 1, 1}, {0x1048, 0x3e0000, 0x3e0000}, {0x314, 0x80000007, 3},
            {0x18, 3, 1}, {0x1044, 7, 4}, {4, 3, 2}, {4, 3, 3}};
        for (const auto &step : setup) {
            io.delay(50);
            if (!set(PongMicSwr, step.offset, step.mask, step.value)) return false;
        }
        doing = "SoundWire link";
        for (unsigned i = 0; !(get(PongMicSwr, Link) & 1); ++i) {if (i == 100) return false; io.delay(500);}
        if (!set(PongMicSwr, 0x314, 0x80000007, 0x80000003)) return false;
        doing = "codec did not answer on SoundWire";
        for (unsigned i = 0; i < 100 && !slot; ++i) {
            io.delay(1000);
            const unsigned status = get(PongMicSwr, SlaveStatus);
            for (unsigned d = 1; d <= 5; ++d)
                if (((status >> (2 * d)) & 3) == 1 && get(PongMicSwr, 0x530 + 8 * d) == 0x01170223 &&
                    (get(PongMicSwr, 0x534 + 8 * d) & 0xffff) == 0x0d) slot = d;  // device tree: wcd938x-tx-slave
        }
        if (!slot) return false;
        doing = "SoundWire errors";
        if (get(PongMicSwr, IrqStatus) & 8) io.write(PongMicSwr, IrqClear, 8);  // the clash a starting link latches once
        io.delay(600);
        return ready();
    }
    bool selectBank(unsigned bank) {
        if (!ready() || (get(PongMicSwr, 0x101c + 0x40 * bank) & FrameMask) != (bank ? Frame50x16 : Frame50x2)) return false;
        // Broadcast to the one slave on this bus: SCP frame control of the bank to use next.
        io.write(PongMicSwr, FifoWrite, ((bank ? Frame50x16 : Frame50x2) & 255) << 24 | 0xff0000u | (0x60 + 0x10 * bank));
        io.delay(10000);
        for (unsigned i = 0; i < 40; ++i) {
            if (get(PongMicSwr, IrqStatus) & BankSwitchDone) io.write(PongMicSwr, IrqClear, BankSwitchDone);
            unsigned codecBank = 0;
            if ((get(PongMicSwr, BankStatus) & 1) == bank && ready())
                return codecRead(0x44, codecBank) && ((codecBank >> 6) & 1) == bank;
            io.delay(250);
        }
        return false;
    }

    /* ---- the path ---- */

    bool decimator() {
        doing = "TX macro";
        corner = get(PongMicTx, Decimator + 4) & 0x60;
        return set(PongMicTx, 0, 1, 1) && set(PongMicTx, 4, 1, 1) && set(PongMicTx, 0x42c, 0x3f, 0x0a) &&
               set(PongMicTx, Decimator, 0x3f, 0x14) &&            // 48 kHz, muted
               set(PongMicTx, 0x100, 15, 5) && set(PongMicTx, 0x104, 3, 1) &&  // SWR_MIC4, a SoundWire microphone
               set(PongMicTx, Decimator + 4, 0xe6, 0x40);          // high-pass at 150 Hz while the bias settles
    }
    bool codecInit() {
        doing = "codec start-up";
        unsigned trim = 0;
        if (!codec(0x3103, 0x0e, 0x0e) || !codec(0x3103, 0x80, 0x80)) return false;
        io.delay(1000);
        if (!codec(0x3103, 0x40, 0x40)) return false;
        io.delay(1000);
        if (!codec(0x312a, 0x10, 0) || !codec(0x3029, 0xf0, 0x80) || !codec(0x3001, 0x80, 0x80) || !codec(0x3001, 0x40, 0x40)) return false;
        io.delay(10000);
        constexpr struct {uint16_t r; uint8_t mask, value;} steps[] = {
            {0x3001, 0x40, 0}, {0x345b, 2, 2}, {0x31e1, 0xff, 0x14}, {0x31df, 0x1f, 8},
            {0x34d0, 0xff, 0x55}, {0x34d1, 0xff, 0x44}, {0x34d2, 0xff, 0x11}, {0x34d3, 0xff, 0}, {0x34d4, 0xff, 0},
            {0x306b, 0xe0, 0xe0}, {0x306e, 0xe0, 0xe0}, {0x3071, 0xe0, 0xe0}, {0x3074, 0xe0, 0xe0}, {0x308f, 1, 0}};
        for (const auto &step : steps) if (!codec(step.r, step.mask, step.value)) return false;
        return codecRead(0x34ce, trim) && codec(0x3103, 0x0e, (trim & 7) << 1);
    }
    bool stream() {
        doing = "SoundWire stream";
        // Bus clock 9.6 MHz: codec port 1 and master port 2 at interval 2, offset 0, lane 1 (device tree, use case 0).
        return codec(0x3405, 0xf0, 0) && codec(0x132, 0xff, 1) && codec(0x134, 0xff, 0) && codec(0x138, 0xff, 1) &&
               codec(0x130, 0xff, 1) && set(PongMicSwr, 0x1264, UINT32_MAX, 1u << 24 | 1) && set(PongMicSwr, 0x127c, 0xff, 0) &&
               set(PongMicSwr, 0x1268, 7, 1) && set(PongMicSwr, 0x1274, 0xff, 0xf0, false) &&  // reads as zero on SM7475
               set(PongMicSwr, 0x105c, FrameMask, Frame50x16) && decimatorOn() && selectBank(1);
    }
    bool decimatorOn() {
        if (!set(PongMicTx, Decimator, 0x20, 0x20)) return false;
        io.write(PongMicTx, Decimator + 12, 0);  // 0 dB, taken over only while the decimator runs
        return latchFilter(6000);
    }
    bool latchFilter(unsigned settle) {
        if (!set(PongMicTx, Decimator + 24, 3, 2)) return false;
        io.delay(20);
        const bool ok = set(PongMicTx, Decimator + 24, 3, 1);
        io.delay(settle);
        return ok;
    }
    bool analog() {
        doing = "microphone bias";
        constexpr struct {uint16_t r; uint8_t mask, value;} steps[] = {
            {0x3022, 0x3f, MicBias}, {0x3409, 0xf0, 0xf0}, {0x3408, 0x10, 0x10}, {0x3417, 1, 1},
            {0x306c, 1, 1}, {0x306f, 1, 1}, {0x3072, 1, 1}, {0x3075, 1, 1}, {0x3022, 0xc0, 0x40},
            {0x3408, 0x18, 0x18}, {0x3457, 3, 2},
            {0x300f, 0x40, 0x40}, {0x3410, 15, 3}, {0x300f, 0x40, 0}, {0x300e, 0x1f, AnalogGain}};
        for (const auto &step : steps) if (!codec(step.r, step.mask, step.value)) return false;
        return true;
    }

    // Everything up to the muted decimator. After false: doing says where, and stop() is still needed.
    bool start() {
        slot = tag = reg = 0;
        if (!clocks() || !bus() || !decimator() || !codecInit() || !stream() || !analog()) return false;
        doing = "on";
        return true;
    }
    // 300 ms after start(), with the DSP's graph running.
    bool unmute() {
        return ready() && set(PongMicTx, Decimator + 4, 0x60, corner) && latchFilter(0) && set(PongMicTx, Decimator, 0x10, 0);
    }
    void mute() {if (clocked) set(PongMicTx, Decimator, 0x10, 0x10, false);}
    // Always leaves the codec without bias and in reset, whatever start() reached. False: a clock did not stop.
    bool stop() {
        mute();
        if (attached) {
            if (slot) {codec(0x3022, 0xc0, 0); codec(0x3410, 15, 0);}
            io.codecReset(true);  // the bias generator is part of the codec: this turns it off even without the bus
            io.delay(2000);
            io.write(PongMicSwr, 0x1264, 0);
            set(PongMicSwr, 4, 3, 0, false);
            for (unsigned i = 0; i < 50 && (get(PongMicSwr, Link) & 1); ++i) io.delay(500);
            io.write(PongMicSwr, IrqClear, get(PongMicSwr, IrqStatus));
            io.write(PongMicSwr, 8, 1);
            io.write(PongMicSwr, 8, 1);  // twice, as UniXNU_marble found necessary on version 1.7
            io.delay(100);
            busReset();
            constexpr unsigned lane[4] = {0, 1, 2, 14};
            for (unsigned i = 0; i < 4; ++i) io.write(PongMicLpi, lane[i] * 0x1000, pins[i]);
            io.write(PongMicSlew, 0, slew);
        }
        bool ok = true;
        if (clocked) {
            constexpr struct {PongMicBank bank; uint16_t offset; uint8_t mask;} off[] = {
                {PongMicTx, Decimator, 0x20}, {PongMicTx, 4, 1}, {PongMicTx, 0, 1}, {PongMicVa, 8, 3}, {PongMicVa, 0x80, 2},
                {PongMicVa, 4, 3}, {PongMicVa, 0, 1}};
            for (const auto &o : off) if (!set(o.bank, o.offset, o.mask, 0)) ok = false;
        }
        clocked = attached = false;
        slot = 0;
        return ok;
    }
};
#endif
