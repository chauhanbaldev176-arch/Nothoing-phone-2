/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * The QCA6490's bring-up over a byte line: H4 packets in, the version, the faster line, the patch, the NVM, HCI_Reset,
 * the address. The hardware is behind PongBtIo, so tests/test_pong_bt.c runs all of it against a fake chip.
 * The order is Linux's (hci_qca.c, btqca.c for the WCN6855, the same "HSP" family) as hakios-mayfly ran it on this chip.
 */
#ifndef PONG_BT_CHIP_H
#define PONG_BT_CHIP_H

#include <stddef.h>
#include "bt_hci.h"
#include "PongBtQca.h"

#define PONG_BT_ROM_BAUD        115200u
#define PONG_BT_FAST_BAUD       3000000u
#define PONG_BT_PACKET_MS       200u    /* the rest of a packet, once its first byte is in */

struct pong_bt_io {
	void *context;
	bool (*restart)(void *);                                /* BT_EN low then high, the line at 115200, RX empty */
	bool (*send)(void *, const uint8_t *, unsigned);        /* all of it, or false */
	bool (*byte)(void *, uint8_t *, unsigned ms);           /* the next byte, waiting MS at most */
	bool (*host_baud)(void *, uint32_t baud);               /* our side's speed, RX emptied */
	void (*ready)(void *, bool ready);                      /* RFR: false holds the chip back, and our CTS is ignored */
	void (*sleep_ms)(void *, unsigned ms);
	bool (*load)(void *, const char *name, uint8_t **data, uint32_t *size);        /* a private copy */
	void (*unload)(void *, uint8_t *data, uint32_t size);
	void (*log)(void *, const char *line);
};

struct pong_bt_chip {
	struct bt_qca_version version;
	uint16_t board;
	uint32_t baud;                  /* what the line runs at now */
	char patch[32], nvm[32];        /* what was sent */
	bool lost;                      /* a packet went out in part: the chip's framing is gone, nothing more is sent */
	uint32_t wakes, sleeps, skipped;
	const char *step;               /* the bring-up's, for the console; kept when it fails */
	uint32_t segment, segments;     /* of the file being sent, or the last one */
	uint32_t events, errors;        /* events from the chip; those that said a failure */
	uint16_t error_of;              /* the last failure's opcode, or its event code (< 0x100) */
	uint8_t error_status;
};

__attribute__((format(printf, 2, 3))) static void
pong_bt_say(const struct pong_bt_io *io, const char *format, ...)
{
	char line[224];
	__builtin_va_list list;

	__builtin_va_start(list, format);
	vsnprintf(line, sizeof(line), format, list);
	__builtin_va_end(list);
	io->log(io->context, line);
}

static inline bool
pong_bt_send(const struct pong_bt_io *io, struct pong_bt_chip *chip, const uint8_t *bytes, unsigned n)
{
	if (chip->lost) {
		return false;
	}
	if (!io->send(io->context, bytes, n)) {
		chip->lost = true;
		pong_bt_say(io, "a packet of %u bytes did not go out whole: the chip is sent nothing more", n);
		return false;
	}
	return true;
}

/* What the console says of the chip's answers: how many, and the last failure */
static inline void
pong_bt_note(struct pong_bt_chip *chip, const uint8_t *e, unsigned n)
{
	uint16_t of = 0;
	uint8_t status = 0;

	if (n < 4 || e[0] != BT_H4_EVENT) {
		return;
	}
	chip->events++;
	if (e[1] == 0x0e && n >= 7) {
		of = (uint16_t)(e[4] | e[5] << 8);
		status = e[6];
	} else if (e[1] == 0x0f && n >= 7) {
		of = (uint16_t)(e[5] | e[6] << 8);
		status = e[3];
	} else if (e[1] == 0x03 || e[1] == 0x06 || e[1] == 0x36) {      /* a connection, its authentication, its pairing */
		of = e[1];
		status = e[3];
	}
	if (status != 0) {
		chip->errors++;
		chip->error_of = of;
		chip->error_status = status;
	}
}

/* Out of step: what comes thrown away until the line is quiet for 5 ms */
static inline int
pong_bt_resync(const struct pong_bt_io *io, struct pong_bt_chip *chip)
{
	uint8_t byte;
	unsigned n = 0;

	while (n < 65536 && io->byte(io->context, &byte, 5)) {
		n++;
	}
	chip->skipped += n + 1;
	pong_bt_say(io, "%u bytes thrown away to be in step again", n);
	return -1;
}

/*
 * One whole H4 packet from the chip into P (ROOM bytes), waiting MS for its first byte: its length, 0 when none came, -1
 * when the line was out of step. The in-band sleep bytes (hci_qca.c) between packets are answered here: the chip says
 * WAKE_IND (0xfd) until it gets WAKE_ACK (0xfc), whatever the NVM says. STRAY: single bytes that begin no packet are
 * passed over one by one, as at power-up, where the line breaks once.
 */
static inline int
pong_bt_receive(const struct pong_bt_io *io, struct pong_bt_chip *chip, uint8_t *p, unsigned room, unsigned ms, bool stray)
{
	static const uint8_t wake_ack = 0xfc;
	unsigned have = 1, header, length;

	if (room < 5) {
		return -1;
	}
	for (;;) {
		if (!io->byte(io->context, p, ms)) {
			return 0;
		}
		if (p[0] == 0xfd) {
			chip->wakes++;
			if (!pong_bt_send(io, chip, &wake_ack, 1)) {
				return -1;
			}
		} else if (p[0] == 0xfe) {
			chip->sleeps++;
		} else if (p[0] != 0xfc) {
			header = p[0] == BT_H4_EVENT ? 3 : p[0] == BT_H4_SCO ? 4 : p[0] == BT_H4_ACL || p[0] == BT_H4_ISO ? 5 : 0;
			if (header != 0) {
				break;
			}
			if (!stray || chip->skipped >= 4096) {
				return pong_bt_resync(io, chip);
			}
			chip->skipped++;
		}
	}
	for (length = header; have < length; have++) {
		if (!io->byte(io->context, p + have, PONG_BT_PACKET_MS)) {
			pong_bt_say(io, "a packet cut short after %u bytes", have);
			return pong_bt_resync(io, chip);
		}
		if (have + 1 == header && (length = bt_h4_length(p, header)) > room) {
			pong_bt_say(io, "a packet of %u bytes, room for %u", length, room);
			return pong_bt_resync(io, chip);
		}
	}
	pong_bt_note(chip, p, have);
	return (int)have;
}

/* An answer to OPCODE: a Command Complete or a refusing Command Status of it, or, for a vendor command, a vendor event */
static inline bool
pong_bt_answers(const uint8_t *e, int n, uint16_t opcode)
{
	if (n >= 7 && e[0] == BT_H4_EVENT && e[1] == 0x0e) {
		return (e[4] | e[5] << 8) == opcode;
	}
	if (n >= 7 && e[0] == BT_H4_EVENT && e[1] == 0x0f) {
		return e[3] != 0 && (e[5] | e[6] << 8) == opcode;
	}
	return (opcode >> 10) == 0x3f && n >= 5 && e[0] == BT_H4_EVENT && e[1] == 0xff;
}

/*
 * The next answer to OPCODE into E (258 bytes); other packets (the late answer to the speed, the chip's own log) are
 * passed over, 64 at most. SUB >= 0: for Qualcomm's 0xfc00, only the answer to that request. The length, 0: none.
 */
static inline unsigned
pong_bt_answer(const struct pong_bt_io *io, struct pong_bt_chip *chip, uint16_t opcode, int sub, uint8_t *e, unsigned room, unsigned ms)
{
	for (unsigned tries = 0; tries < 64; tries++) {
		int n = pong_bt_receive(io, chip, e, room, ms, true);
		uint8_t code;

		if (n == 0 || chip->lost) {
			return 0;
		}
		if (n < 0 || !pong_bt_answers(e, n, opcode)) {
			continue;
		}
		/* a refusal in general form (a bare status) is an answer to any request */
		if (sub < 0 || n == 7 || bt_qca_answer(e, (unsigned)n, opcode, (uint8_t)sub, &code) != 0) {
			return (unsigned)n;
		}
	}
	return 0;
}

static inline unsigned
pong_bt_command(const struct pong_bt_io *io, struct pong_bt_chip *chip, uint16_t opcode, const uint8_t *parameters, unsigned length,
    int sub, uint8_t *e, unsigned room, unsigned ms)
{
	uint8_t c[4 + 16];
	unsigned n = bt_qca_command(c, sizeof(c), opcode, parameters, length);

	return n != 0 && pong_bt_send(io, chip, c, n) ? pong_bt_answer(io, chip, opcode, sub, e, room, ms) : 0;
}

static inline bool
pong_bt_version(const struct pong_bt_io *io, struct pong_bt_chip *chip)
{
	static const uint8_t request = BT_QCA_VERSION_REQUEST;
	uint8_t e[1100];

	for (unsigned tries = 0; tries < 3 && !chip->lost; tries++) {
		unsigned n = pong_bt_command(io, chip, BT_QCA_OPCODE, &request, 1, request, e, sizeof(e), 1000);

		if (n != 0 && bt_qca_version_answer(e, n, &chip->version) && chip->version.rom != 0 && chip->version.soc_id != 0) {
			return true;
		}
	}
	return false;
}

/* hci_qca.c, qca_set_speed for the WCN6855: the chip held back while 0xfc48 goes out and both sides move */
static inline bool
pong_bt_speed_up(const struct pong_bt_io *io, struct pong_bt_chip *chip)
{
	static const uint8_t command[] = { BT_H4_COMMAND, 0x48, 0xfc, 1, BT_QCA_BAUD_3000000 };
	bool moved;

	io->ready(io->context, false);
	moved = pong_bt_send(io, chip, command, sizeof(command));
	if (moved) {
		io->sleep_ms(io->context, 10);
		moved = io->host_baud(io->context, PONG_BT_FAST_BAUD);
	}
	io->ready(io->context, true);
	if (!moved || !pong_bt_version(io, chip)) {
		return false;
	}
	chip->baud = PONG_BT_FAST_BAUD;
	return true;
}

/* A firmware file in segments: NULL, or what went wrong */
static inline const char *
pong_bt_download(const struct pong_bt_io *io, struct pong_bt_chip *chip, const uint8_t *data, uint32_t size, uint8_t mode)
{
	uint8_t c[BT_QCA_COMMAND_MOST], e[1100];
	uint32_t count = bt_qca_segments(size);

	chip->segments = count;
	for (uint32_t i = 0; i < count; i++) {
		chip->segment = i + 1;
		unsigned n = bt_qca_segment(c, sizeof(c), data, size, i);

		if (n == 0 || !pong_bt_send(io, chip, c, n)) {
			return "a segment did not go out";
		}
		if (!bt_qca_answered(mode, size, i)) {
			continue;
		}
		n = pong_bt_answer(io, chip, BT_QCA_OPCODE, BT_QCA_TLV_REQUEST, e, sizeof(e), 3000);
		if (n == 0) {
			pong_bt_say(io, "segment %u of %u has no answer", i + 1, count);
			return "a segment has no answer";
		}
		if (bt_qca_segment_answer(e, n) != 1) {
			pong_bt_say(io, "segment %u of %u refused", i + 1, count);
			return "a segment was refused";
		}
	}
	return NULL;
}

static inline const char *
pong_bt_send_patch(const struct pong_bt_io *io, struct pong_bt_chip *chip)
{
	const char *wrong = "the patch file is no TLV patch";
	uint8_t *data;
	uint32_t size;
	struct bt_qca_file f;

	snprintf(chip->patch, sizeof(chip->patch), "hpbtfw%02x.tlv", bt_qca_rom_digits(&chip->version));
	if (!io->load(io->context, chip->patch, &data, &size)) {
		pong_bt_say(io, "no %s in the firmware pack", chip->patch);
		return "the chip's patch is not in the firmware pack";
	}
	f = bt_qca_identify(data, size);
	if (f.kind == BT_QCA_PATCH) {
		pong_bt_say(io, "%s: %u bytes, product %#x, ROM %#x, patch %#x, download mode %u%s", chip->patch, size, f.product,
		    f.rom_build, f.patch_version, f.mode, f.rom_build != chip->version.rom ? " (NOT this chip's ROM version)" : "");
		wrong = pong_bt_download(io, chip, data, size, f.mode);
	}
	io->unload(io->context, data, size);
	return wrong;
}

static inline const char *
pong_bt_send_nvm(const struct pong_bt_io *io, struct pong_bt_chip *chip, const uint8_t address[6], bool clear_coex)
{
	const char *wrong = "the NVM file is not one this driver understands";
	struct bt_qca_nvm_seen seen;
	uint8_t *data = NULL;
	uint32_t size = 0;
	unsigned which;

	for (which = 0; which < BT_QCA_NVM_NAMES; which++) {
		if (!bt_qca_nvm_name(&chip->version, chip->board, which, chip->nvm, sizeof(chip->nvm))) {
			continue;
		}
		if (io->load(io->context, chip->nvm, &data, &size)) {
			break;
		}
		pong_bt_say(io, "no %s in the firmware pack", chip->nvm);
	}
	if (which == BT_QCA_NVM_NAMES) {
		return "no NVM for this chip in the firmware pack";
	}
	if (which == BT_QCA_NVM_NAMES - 1) {
		pong_bt_say(io, "FALLBACK: the generic %s for board %#x", chip->nvm, chip->board);
	}
	if (bt_qca_nvm_fit(data, size, chip->baud == PONG_BT_FAST_BAUD ? BT_QCA_BAUD_3000000 : BT_QCA_BAUD_115200, address, clear_coex,
	    &seen)) {
		pong_bt_say(io, "%s: %u bytes, %u tags, coexistence word %#x%s", chip->nvm, size, seen.tags, seen.coex,
		    clear_coex ? " (bit 17 cleared)" : "");
		wrong = pong_bt_download(io, chip, data, size, BT_QCA_ANSWERS_ALL);
	}
	io->unload(io->context, data, size);
	return wrong;
}

/* The address the chip says it has (Read_BD_ADDR), most significant byte first */
static inline bool
pong_bt_read_address(const struct pong_bt_io *io, struct pong_bt_chip *chip, uint8_t address[6])
{
	uint8_t e[1100];
	unsigned n = pong_bt_command(io, chip, 0x1009, NULL, 0, -1, e, sizeof(e), 1000);

	if (n < 13 || e[1] != 0x0e || e[6] != 0) {
		return false;
	}
	for (unsigned i = 0; i < 6; i++) {
		address[i] = e[12 - i];
	}
	return true;
}

/*
 * From power-off to HCI ready. ADDRESS NULL: only identified (version and board id). BAUD: PONG_BT_FAST_BAUD, or
 * PONG_BT_ROM_BAUD to stay there; a chip that does not follow is restarted and left at 115200. NULL, or what went wrong.
 */
static inline const char *
pong_bt_bring_up(const struct pong_bt_io *io, struct pong_bt_chip *chip, uint32_t baud, const uint8_t *address, bool clear_coex)
{
	static const uint8_t board_request = BT_QCA_BOARD_REQUEST, quiet[] = { 0x14, 0x00 };
	uint8_t e[1100], now[6];
	const char *wrong;
	unsigned n;

	for (;;) {
		memset(chip, 0, sizeof(*chip));
		chip->baud = PONG_BT_ROM_BAUD;
		chip->step = "power";
		if (!io->restart(io->context)) {
			return "the chip was not powered";
		}
		chip->step = "version at 115200";
		if (!pong_bt_version(io, chip)) {
			return "the chip does not say its version";
		}
		chip->step = "baud change";
		if (address == NULL || baud != PONG_BT_FAST_BAUD || pong_bt_speed_up(io, chip)) {
			break;
		}
		pong_bt_say(io, "FALLBACK: the chip does not follow to %u baud: restarted, staying at %u", PONG_BT_FAST_BAUD,
		    PONG_BT_ROM_BAUD);
		baud = PONG_BT_ROM_BAUD;
	}
	pong_bt_say(io, "THE CHIP ANSWERS: product %#x, SoC %#x, ROM %#x, patch %#x, line %u baud", chip->version.product,
	    chip->version.soc_id, chip->version.rom, chip->version.patch, chip->baud);
	chip->step = "board id";
	n = pong_bt_command(io, chip, BT_QCA_OPCODE, &board_request, 1, board_request, e, sizeof(e), 1000);
	if (n == 0 || !bt_qca_board_answer(e, n, &chip->board)) {
		chip->board = 0;
		pong_bt_say(io, "the chip does not say its board id");
	} else {
		pong_bt_say(io, "board id %#x", chip->board);
	}
	if (address == NULL) {
		chip->step = "identified";
		return NULL;
	}
	chip->step = "patch";
	if ((wrong = pong_bt_send_patch(io, chip)) != NULL) {
		return wrong;
	}
	io->sleep_ms(io->context, 10);          /* (btqca.c: time to be ready for the NVM) */
	chip->step = "NVM";
	if ((wrong = pong_bt_send_nvm(io, chip, address, clear_coex)) != NULL) {
		return wrong;
	}
	io->sleep_ms(io->context, 10);
	/* the chip's own log off, as btqca.c does for this family; bt_hci.h drops what still comes */
	if (pong_bt_command(io, chip, BT_QCA_LOGGING_OPCODE, quiet, sizeof(quiet), -1, e, sizeof(e), 1000) == 0) {
		pong_bt_say(io, "the chip's own log was not turned off");
	}
	chip->step = "HCI reset";
	n = pong_bt_command(io, chip, 0x0c03, NULL, 0, -1, e, sizeof(e), 2000);
	if (n == 0 || e[1] != 0x0e || e[6] != 0) {
		return "HCI_Reset failed after the firmware";
	}
	chip->step = "address check";
	if (!pong_bt_read_address(io, chip, now)) {
		return "the chip does not say its address";
	}
	if (memcmp(now, address, 6) != 0) {
		/* the NVM's address was not taken: the command for it, then asked again */
		(void)pong_bt_command(io, chip, BT_QCA_ADDRESS_OPCODE, address, 6, -1, e, sizeof(e), 1000);
		if (!pong_bt_read_address(io, chip, now) || memcmp(now, address, 6) != 0) {
			return "the chip does not take its address";
		}
	}
	chip->step = "done";
	return NULL;
}

#endif
