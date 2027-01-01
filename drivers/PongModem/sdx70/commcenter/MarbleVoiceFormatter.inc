/* SPDX-License-Identifier: BSD-2-Clause-Patent */
static void mvFormatCalls(uint8_t *calls,unsigned sub) {
    // QMI VOICE All Call Status TLV 1 has seven bytes per call. Apply the
    // compatibility convention only to ordinary LTE (4) / NR (8) voice-over-IP (2).
    // Emergency, supplementary, non-LTE and other call types keep their fields.
    for (unsigned i = 0; i < calls[0]; ++i) {
        auto *call = calls + 1 + 7 * i;
        if (call[2] != 2 || (call[4] != 4 && call[4] != 8)) continue;
        call[2] = 0;
        call[4] = 2;
        ++native_xigua_call_ui[sub];
    }
}

// The modem ends a call that the OTHER side hung up with reason 390. iOS does not know it (kUnknownError) and says "Call failed"
// (calls-109: 4 of 4 such calls; 29 for our own hang-up is fine). Tell it 145, normal call clearing. Other reasons stay as they are.
static void mvFormatEnd(uint8_t *reasons,unsigned size) {
    if (!reasons || !size || size != 1u+3u*reasons[0]) return;
    for (unsigned i = 0; i < reasons[0]; ++i) {
        auto *code = reasons + 2 + 3 * i;
        if (code[0] == (390 & 0xff) && code[1] == 390 >> 8) { code[0] = 145; code[1] = 0; }
    }
}
