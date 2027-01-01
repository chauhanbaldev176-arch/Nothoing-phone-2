/*
 * The QCA6490's Bluetooth protocol as plain data: its firmware files, the commands that carry them, the answers.
 * No hardware, no locks; tests/test_pong_bt.c runs it on a host.
 *
 * From HakiOS drivers/board/bt_wcn6750_qca.h (APSL 2.0, LICENSE.APSL-2.0), written there from what Linux's btqca.c
 * does. Changed for pong: the WCN6750's patch configuration left out (btqca.c sends it to that chip only), the file
 * names and the board id of the QCA6490 ("HSP": hpbtfwNN.tlv, hpnvNN[g].BOARD), 3 Mbaud, a stricter NVM walk, and the
 * fixes at the end, which come from hakios-mayfly's logs of the same chip (drivers/bluetooth/hakios.qcabt_shim.c, MIT,
 * THIRD-PARTY-NOTICE).
 */
#ifndef PONG_BT_QCA_H
#define PONG_BT_QCA_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#ifdef KERNEL
#include <libkern/libkern.h>    /* snprintf */
#else
#include <stdio.h>
#endif

#define BT_QCA_SEGMENT          243u    /* the most a segment carries */
#define BT_QCA_TLV_REQUEST      0x1e    /* the sub-command of 0xfc00 that carries a segment */
#define BT_QCA_VERSION_REQUEST  0x19    /* ... that asks for the version */
#define BT_QCA_BOARD_REQUEST    0x23    /* ... that asks for the board id */
#define BT_QCA_OPCODE           0xfc00u /* EDL: Qualcomm's vendor command */
#define BT_QCA_LOGGING_OPCODE   0xfc17u /* the controller's own logging: sub-command 0x14, then 0 (off) */
#define BT_QCA_BAUD_OPCODE      0xfc48u /* the UART's speed: one byte, BT_QCA_BAUD_* */
#define BT_QCA_ADDRESS_OPCODE   0xfc14u /* the BD address, most significant byte first */
#define BT_QCA_COMMAND_MOST     (4 + 2 + BT_QCA_SEGMENT)        /* a segment's H4 command, whole */

/* The UART speeds a Qualcomm controller is told by number (btqca.h, enum qca_baudrate) */
#define BT_QCA_BAUD_115200      0
#define BT_QCA_BAUD_3000000     14

enum bt_qca_kind {
	BT_QCA_NOT_ONE = 0,             /* a file that is none of these, or one that says it is longer than it is */
	BT_QCA_PATCH,                   /* a TLV patch (type 1) */
	BT_QCA_NVM,                     /* a TLV configuration (type 2, or 4 around a 2) */
	BT_QCA_ELF,                     /* an ELF patch (.mbn) */
};

/* Which answers the controller leaves out while a patch's segments come (a TLV patch's download mode) */
#define BT_QCA_ANSWERS_ALL      0       /* none: each segment is answered */
#define BT_QCA_NO_VENDOR_EVENT  1       /* no vendor event */
#define BT_QCA_NO_COMPLETE      2       /* no Command Complete */
#define BT_QCA_NO_EITHER        3       /* neither: the last segment alone is answered */

struct bt_qca_file {
	enum bt_qca_kind kind;
	uint8_t mode;                   /* BT_QCA_ANSWERS_ALL ... BT_QCA_NO_EITHER */
	uint16_t product, rom_build, patch_version;     /* a TLV patch's header says them; 0 otherwise */
};

static inline uint32_t
bt_qca_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/*
 * What DATA, SIZE bytes long, is: a TLV patch or configuration whose header's length is what follows it, or an ELF file
 * of at least its identification. A TLV patch's header (after the word: total size, data length, format version,
 * signature, download mode, reserved, product, ROM build, patch version) is read for the download mode and the
 * versions, which are said in the log.
 */
static inline struct bt_qca_file
bt_qca_identify(const uint8_t *data, uint32_t size)
{
	struct bt_qca_file f = { BT_QCA_NOT_ONE, BT_QCA_ANSWERS_ALL, 0, 0, 0 };
	uint32_t word, length;

	if (data == NULL) {
		return f;
	}
	if (size >= 16 && data[0] == 0x7f && data[1] == 'E' && data[2] == 'L' && data[3] == 'F') {
		f.kind = BT_QCA_ELF;
		f.mode = BT_QCA_NO_EITHER;
		return f;
	}
	if (size < 4) {
		return f;
	}
	word = bt_qca_le32(data);
	length = word >> 8;
	if (length == 0 || length > size - 4) {
		return f;
	}
	switch (word & 0xff) {
	case 1:
		if (length < 22) {
			return f;       /* (no room for the patch's own header) */
		}
		f.kind = BT_QCA_PATCH;
		f.mode = data[4 + 10] <= BT_QCA_NO_EITHER ? data[4 + 10] : BT_QCA_ANSWERS_ALL;
		f.product = (uint16_t)(data[4 + 12] | data[4 + 13] << 8);
		f.rom_build = (uint16_t)(data[4 + 14] | data[4 + 15] << 8);
		f.patch_version = (uint16_t)(data[4 + 16] | data[4 + 17] << 8);
		return f;
	case 2:
	case 4:
		f.kind = BT_QCA_NVM;
		return f;
	default:
		return f;
	}
}

/* How many segments a file of SIZE bytes goes in */
static inline uint32_t
bt_qca_segments(uint32_t size)
{
	return (size + BT_QCA_SEGMENT - 1) / BT_QCA_SEGMENT;
}

/* A vendor command OPCODE with LENGTH bytes of PARAMETERS, as H4, into COMMAND (ROOM bytes): its length, 0: no room */
static inline unsigned
bt_qca_command(uint8_t *command, unsigned room, uint16_t opcode, const uint8_t *parameters, unsigned length)
{
	if (length > 255 || room < 4 + length) {
		return 0;
	}
	command[0] = 1;                                 /* H4: a command */
	command[1] = (uint8_t)opcode;
	command[2] = (uint8_t)(opcode >> 8);
	command[3] = (uint8_t)length;
	if (length != 0) {
		memcpy(command + 4, parameters, length);
	}
	return 4 + length;
}

/*
 * The H4 command that carries segment NUMBER of DATA (SIZE bytes), into COMMAND (ROOM bytes): its length, 0 when there
 * is no such segment or no room for it.
 */
static inline unsigned
bt_qca_segment(uint8_t *command, unsigned room, const uint8_t *data, uint32_t size, uint32_t number)
{
	uint32_t at = number * BT_QCA_SEGMENT, length;

	if (number >= bt_qca_segments(size)) {
		return 0;
	}
	length = size - at < BT_QCA_SEGMENT ? size - at : BT_QCA_SEGMENT;
	if (room < 6 + length) {
		return 0;
	}
	command[0] = 1;
	command[1] = (uint8_t)BT_QCA_OPCODE;
	command[2] = (uint8_t)(BT_QCA_OPCODE >> 8);
	command[3] = (uint8_t)(2 + length);
	command[4] = BT_QCA_TLV_REQUEST;
	command[5] = (uint8_t)length;
	memcpy(command + 6, data + at, length);
	return 6 + length;
}

/* Is segment NUMBER of a file of SIZE bytes answered, in MODE? (the last always is) */
static inline bool
bt_qca_answered(uint8_t mode, uint32_t size, uint32_t number)
{
	return mode == BT_QCA_ANSWERS_ALL || mode == BT_QCA_NO_COMPLETE || number + 1 >= bt_qca_segments(size);
}

/*
 * The parameters of the controller's answer to a vendor command of Qualcomm's with sub-command REQUEST, in EVENT (an
 * H4 packet of N bytes): the offset of what follows the response code and the request, and the response code in
 * *CODE; 0 when the event is no such answer (another event, which the caller passes over). Two forms: a Command
 * Complete of OPCODE (the WCN3991 on): 04 0e length credits opcode(2) code request ...; and the older chips' vendor
 * event: 04 ff length code request ...
 */
static inline unsigned
bt_qca_answer(const uint8_t *event, unsigned n, uint16_t opcode, uint8_t request, uint8_t *code)
{
	if (n >= 8 && event[0] == 4 && event[1] == 0x0e && event[2] >= 5 && 3u + event[2] <= n &&
	    event[4] == (uint8_t)opcode && event[5] == (uint8_t)(opcode >> 8) && event[7] == request) {
		*code = event[6];
		return 8;
	}
	if (n >= 5 && event[0] == 4 && event[1] == 0xff && event[2] >= 2 && 3u + event[2] <= n && event[4] == request) {
		*code = event[3];
		return 5;
	}
	return 0;
}

/*
 * What the controller's EVENT (an H4 packet of N bytes) says of a segment: 1 taken, -1 refused (its code), 0 not an
 * answer to a segment at all.
 */
static inline int
bt_qca_segment_answer(const uint8_t *event, unsigned n)
{
	uint8_t code = 0xff;

	if (bt_qca_answer(event, n, BT_QCA_OPCODE, BT_QCA_TLV_REQUEST, &code) == 0) {
		/* a Command Complete of 0xfc00 with nothing after its status: the older chips' plain answer */
		if (n == 7 && event[0] == 4 && event[1] == 0x0e && event[2] == 4 && event[4] == (uint8_t)BT_QCA_OPCODE &&
		    event[5] == (uint8_t)(BT_QCA_OPCODE >> 8)) {
			return event[6] == 0 ? 1 : -1;
		}
		return 0;
	}
	return code == 0 ? 1 : -1;
}

struct bt_qca_version {
	uint32_t product, soc_id;
	uint16_t patch, rom;
};

/*
 * The answer to the version request (0xfc00, 0x19): true and *V when EVENT is it. In a Command Complete (the WCN3991
 * on) one byte more comes before the version (btqca.c: rlen + 1, edl->data + 1) -- a WCN6750 says 0x0c there.
 */
static inline bool
bt_qca_version_answer(const uint8_t *event, unsigned n, struct bt_qca_version *v)
{
	uint8_t code = 0xff;
	unsigned at = bt_qca_answer(event, n, BT_QCA_OPCODE, BT_QCA_VERSION_REQUEST, &code);

	if (at == 8) {
		at++;
	}
	if (at == 0 || code != 0 || n < at + 12) {
		return false;
	}
	v->product = bt_qca_le32(event + at);
	v->patch = (uint16_t)(event[at + 4] | event[at + 5] << 8);
	v->rom = (uint16_t)(event[at + 6] | event[at + 7] << 8);
	v->soc_id = bt_qca_le32(event + at + 8);
	return true;
}

/* The two hexadecimal digits of the firmware's file names (msbtfw%02x.mbn, msnv%02x.bin), from the ROM version */
static inline uint8_t
bt_qca_rom_digits(const struct bt_qca_version *v)
{
	return (uint8_t)(((v->rom & 0x0f00) >> 4) | (v->rom & 0x000f));
}

/* The board id's answer (0xfc00, 0x23): btqca.c, qca_read_fw_board_id: a length byte, then the id, high byte first */
static inline bool
bt_qca_board_answer(const uint8_t *event, unsigned n, uint16_t *board)
{
	uint8_t code = 0xff;
	unsigned at = bt_qca_answer(event, n, BT_QCA_OPCODE, BT_QCA_BOARD_REQUEST, &code);

	if (at == 0 || code != 0 || n < at + 3) {
		return false;
	}
	*board = (uint16_t)(event[at + 1] << 8 | event[at + 2]);
	return true;
}

/*
 * The NVM file names to try for a chip, best first: WHICH 0, 1, 2; false when there is no such one. "g" is the
 * GlobalFoundries chip (SoC id 0x..12..). The exact board (btqca.c's "%x"), the same as a one-byte id ("b%02x", the
 * vendor's names), then the generic one.
 */
#define BT_QCA_NVM_NAMES        3u

static inline bool
bt_qca_nvm_name(const struct bt_qca_version *v, uint16_t board, unsigned which, char *name, unsigned room)
{
	const char *g = (v->soc_id & 0xff00) == 0x1200 ? "g" : "";
	uint8_t rom = bt_qca_rom_digits(v);

	switch (which) {
	case 0:
		if (board == 0) {
			return false;
		}
		snprintf(name, room, "hpnv%02x%s.%x", rom, g, board);
		return true;
	case 1:
		if (board == 0 || board > 0xff) {
			return false;
		}
		snprintf(name, room, "hpnv%02x%s.b%02x", rom, g, board);
		return true;
	case 2:
		snprintf(name, room, "hpnv%02x%s.bin", rom, g);
		return true;
	default:
		return false;
	}
}

struct bt_qca_nvm_seen {
	uint32_t tags;                  /* how many tags the file has */
	uint8_t fitted;                 /* bit 0: tag 2 (address), 1: tag 17 (transport), 2: tag 27 (deep sleep) */
	uint32_t coex;                  /* tag 161's first word, as the file had it */
};
#define BT_QCA_FIT_ADDRESS      0x1u
#define BT_QCA_FIT_TRANSPORT    0x2u
#define BT_QCA_FIT_SLEEP        0x4u
#define BT_QCA_FIT_ALL          0x7u

/*
 * NVM (SIZE bytes, a copy) made fit for this host: tag 17 in-band sleep off and the UART's speed BAUD (BT_QCA_BAUD_*:
 * the phone's files say 0x11, 3.2 Mbaud), tag 27 deep sleep off, tag 2 the address ADDRESS (most significant byte
 * first; the phone's files have the placeholder 00:00:00:00:5a:ad). CLEAR_COEX: bit 17 of tag 161 cleared -- on a
 * WCN6750 that bit stopped ath11k joining at 5 GHz; the QCA6490's files have it too, whether it matters here is not
 * known. False, and nothing changed, when the file is no whole NVM or lacks one of the three tags.
 */
static inline bool
bt_qca_nvm_fit(uint8_t *nvm, uint32_t size, uint8_t baud, const uint8_t address[6], bool clear_coex, struct bt_qca_nvm_seen *seen)
{
	uint8_t *at2 = NULL, *at17 = NULL, *at27 = NULL, *at161 = NULL;
	uint32_t word, length, base = 4, i = 0;

	memset(seen, 0, sizeof(*seen));
	if (nvm == NULL || size < 4) {
		return false;
	}
	word = bt_qca_le32(nvm);
	if ((word & 0xff) == 4) {               /* a set: the first of its NVMs, as Linux takes it */
		if (size < 8) {
			return false;
		}
		word = bt_qca_le32(nvm + 4);
		base = 8;
	}
	length = word >> 8;
	if ((word & 0xff) != 2 || length > size - base) {
		return false;
	}
	/* a tag: an id and a length (16 bits each), 8 reserved bytes, then the length's bytes */
	while (i < length) {
		uint8_t *tag = nvm + base + i;
		uint32_t id, n;

		if (length - i < 12) {
			return false;
		}
		id = tag[0] | (uint32_t)tag[1] << 8;
		n = tag[2] | (uint32_t)tag[3] << 8;
		if (n > length - i - 12) {
			return false;
		}
		if (id == 2 && n == 6) {
			at2 = tag + 12;
		} else if (id == 17 && n >= 2) {
			at17 = tag + 12;
		} else if (id == 27 && n >= 1) {
			at27 = tag + 12;
		} else if (id == 161 && n >= 4) {
			at161 = tag + 12;
		}
		seen->tags++;
		i += 12 + n;
	}
	seen->fitted = (uint8_t)((at2 ? BT_QCA_FIT_ADDRESS : 0) | (at17 ? BT_QCA_FIT_TRANSPORT : 0) | (at27 ? BT_QCA_FIT_SLEEP : 0));
	if (at161 != NULL) {
		seen->coex = bt_qca_le32(at161);
	}
	if (seen->fitted != BT_QCA_FIT_ALL) {
		return false;
	}
	for (unsigned k = 0; k < 6; k++) {
		at2[k] = address[5 - k];
	}
	at17[0] &= (uint8_t)~0x80;
	at17[1] = baud;
	at27[0] &= (uint8_t)~0x01;
	if (clear_coex && at161 != NULL) {
		at161[2] &= (uint8_t)~0x02;
	}
	return true;
}

/* An address a controller may use: not zero, not a multicast one, not the NVM's placeholder 00:00:00:00:5a:ad */
static inline bool
pong_bt_address_ok(const uint8_t a[6])
{
	static const uint8_t none[6] = { 0 }, placeholder[6] = { 0, 0, 0, 0, 0x5a, 0xad };

	return !(a[0] & 1) && memcmp(a, none, 6) != 0 && memcmp(a, placeholder, 6) != 0;
}

/*
 * Bluetooth's address from the Wi-Fi's software-assigned one: the same installation's, still marked locally
 * administered, never a vendor's prefix, and not the Wi-Fi's own. False when the Wi-Fi has none.
 */
static inline bool
pong_bt_address_from_wifi(const uint8_t wifi[6], uint8_t out[6])
{
	if (!pong_bt_address_ok(wifi)) {
		return false;
	}
	memcpy(out, wifi, 6);
	out[0] = (uint8_t)((wifi[0] | 0x02) ^ 0x04);
	return true;
}

/*
 * Two standard commands the QCA6490 does not take as bluetoothd sends them (mayfly, seen with iOS 16's bluetoothd):
 * Write LE Host Support (0x0c6d) is refused with 0x11 unless Simultaneous_LE_Host is 0, which Core 4.1 on requires;
 * LE Read Advertising Channel TX Power (0x2007) is answered 0x0c, and becomes 0 dBm.
 */
static inline void
pong_bt_fix_command(uint8_t *c, unsigned n)
{
	if (n == 6 && c[0] == 1 && c[1] == 0x6d && c[2] == 0x0c && c[3] == 2) {
		c[5] = 0;
	}
}

static inline void
pong_bt_fix_event(uint8_t *e, unsigned n)
{
	if (n == 8 && e[0] == 4 && e[1] == 0x0e && e[2] == 5 && e[4] == 0x07 && e[5] == 0x20 && e[6] == 0x0c) {
		e[6] = 0;
		e[7] = 0;
	}
}

#endif /* PONG_BT_QCA_H */
