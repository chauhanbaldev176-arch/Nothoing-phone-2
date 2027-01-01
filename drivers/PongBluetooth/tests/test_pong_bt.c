/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * The QCA6490's files, answers and bring-up (PongBtQca.h, PongBtChip.h) against a fake chip that checks every byte it is
 * sent. Run by run.sh; with arguments, the phone's own files are read instead: test_pong_bt hpnv21.b8c hpbtfw21.tlv ...
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "../PongBtChip.h"

static const uint8_t address[6] = { 0x06, 0x11, 0x22, 0x33, 0x44, 0x55 };

/* ---- files ---- */

static uint8_t patch[2000], nvm[700];
static uint32_t patch_size, nvm_size;

static uint32_t tag(uint8_t *p, unsigned id, const uint8_t *data, unsigned n)
{
	memset(p, 0, 12);
	p[0] = (uint8_t)id; p[2] = (uint8_t)n; p[3] = (uint8_t)(n >> 8);
	memcpy(p + 12, data, n);
	return 12 + n;
}

static void make_files(uint8_t mode)
{
	static const uint8_t t2[] = { 0xad, 0x5a, 0, 0, 0, 0 }, t17[] = { 0x95, 0x11, 0x22, 0, 0x2e, 0 }, t27[] = { 1, 1, 0x0a },
	    t161[] = { 0x03, 0xf0, 0x0f, 0 };
	uint8_t big[400];
	uint32_t at = 4, n;

	patch_size = 1000;                      /* 243 * 4 + 28: a short last segment */
	n = patch_size - 4;
	for (unsigned i = 0; i < patch_size; i++) patch[i] = (uint8_t)(i * 7);
	patch[0] = 1; patch[1] = (uint8_t)n; patch[2] = (uint8_t)(n >> 8); patch[3] = 0;
	patch[14] = mode; patch[16] = 0x13; patch[17] = 0; patch[18] = 0x01; patch[19] = 0x02;
	memset(big, 0xa5, sizeof(big));
	at += tag(nvm + at, 2, t2, 6); at += tag(nvm + at, 17, t17, 6); at += tag(nvm + at, 200, big, sizeof(big));
	at += tag(nvm + at, 27, t27, 3); at += tag(nvm + at, 161, t161, 4);
	nvm_size = at; n = at - 4;
	nvm[0] = 2; nvm[1] = (uint8_t)n; nvm[2] = (uint8_t)(n >> 8); nvm[3] = 0;
}

/* ---- the fake chip ---- */

static struct chip {
	/* what is wrong with it */
	bool dead, refuses_speed, refuses_segment, silent_segment, ignores_nvm_address, ignores_address, no_board, stuck_line, no_patch_file;
	const char *nvm_file;
	uint32_t soc_id;
	uint16_t board;
	/* what it is */
	uint32_t chip_baud, host_baud;
	unsigned restarts, acks, resets, loads, unloads;
	bool held, quiet;
	uint8_t got_patch[2000], got_nvm[700], bd[6];
	uint32_t got_patch_size, got_nvm_size;
	uint8_t out[8192];
	unsigned in, at;
} f;

static void say(const void *bytes, unsigned n)
{
	assert(f.in + n <= sizeof(f.out));
	memcpy(f.out + f.in, bytes, n);
	f.in += n;
}
static void complete(uint16_t op, const uint8_t *ret, unsigned n)
{
	uint8_t e[80] = { 4, 0x0e, (uint8_t)(3 + n), 1, (uint8_t)op, (uint8_t)(op >> 8) };

	memcpy(e + 6, ret, n);
	say(e, 6 + n);
}

static bool io_restart(void *c)
{
	(void)c;
	f.restarts++;
	f.chip_baud = f.host_baud = 115200;
	f.in = f.at = 0;
	f.got_patch_size = f.got_nvm_size = 0;
	memcpy(f.bd, "\0\0\0\0\x5a\xad", 6);
	say("\0\xff\xfd", 3);           /* the line breaks as the chip starts, and it asks to be awake */
	return true;
}

static void segment(const uint8_t *d, unsigned n)
{
	bool is_patch = f.got_patch_size < patch_size, last;
	uint8_t mode = is_patch ? (f.got_patch_size ? f.got_patch[14] : d[14]) : 0;
	const uint8_t event[] = { 4, 0xff, 3, f.refuses_segment ? 1 : 0, 0x1e, 0 }, done[] = { f.refuses_segment ? 1 : 0, 0x1e };

	if (is_patch) {
		memcpy(f.got_patch + f.got_patch_size, d, n);
		last = (f.got_patch_size += n) == patch_size;
	} else {
		assert(f.got_nvm_size + n <= nvm_size);
		memcpy(f.got_nvm + f.got_nvm_size, d, n);
		last = (f.got_nvm_size += n) == nvm_size;
		if (last && !f.ignores_nvm_address) for (int i = 0; i < 6; i++) f.bd[i] = f.got_nvm[16 + 5 - i];
	}
	if (f.silent_segment || (is_patch && mode == 3 && !last)) return;
	if (is_patch) say(event, sizeof(event)); else complete(0xfc00, done, 2);
}

static bool io_send(void *c, const uint8_t *p, unsigned n)
{
	uint16_t op;

	(void)c;
	if (f.stuck_line) return false;
	if (f.dead) return true;
	if (n == 1) { assert(p[0] == 0xfc); f.acks++; return true; }
	assert(p[0] == 1 && n >= 4 && n == 4u + p[3]);
	if (f.chip_baud != f.host_baud) return true;     /* it hears garbage */
	op = (uint16_t)(p[1] | p[2] << 8);
	if (op == 0xfc00 && p[4] == 0x19) {
		uint8_t v[] = { 0, 0x19, 0x0c, 0x13, 0, 0, 0, 0x34, 0x12, 0x01, 0x02, 0, 0, 0, 0 };
		for (int i = 0; i < 4; i++) v[11 + i] = (uint8_t)(f.soc_id >> (8 * i));
		complete(op, v, sizeof(v));
	} else if (op == 0xfc48) {
		assert(f.held && p[4] == 14);
		if (!f.refuses_speed) f.chip_baud = 3000000;
		complete(op, (const uint8_t[]){ 0 }, 1);
	} else if (op == 0xfc00 && p[4] == 0x23) {
		if (f.no_board) complete(op, (const uint8_t[]){ 1 }, 1);
		else complete(op, (const uint8_t[]){ 0, 0x23, 2, (uint8_t)(f.board >> 8), (uint8_t)f.board }, 5);
	} else if (op == 0xfc00 && p[4] == 0x1e) {
		assert(p[3] == p[5] + 2 && p[5] <= 243);
		segment(p + 6, p[5]);
	} else if (op == 0xfc17) {
		say("\x02\xdc\x2e\x02\x00zz", 7);        /* its own log, in between */
		f.quiet = true;
		complete(op, (const uint8_t[]){ 0, 0x14 }, 2);
	} else if (op == 0x0c03) {
		assert(f.got_nvm_size == nvm_size && f.got_patch_size == patch_size);
		f.resets++;
		complete(op, (const uint8_t[]){ 0 }, 1);
	} else if (op == 0x1009) {
		complete(op, (const uint8_t[]){ 0, f.bd[5], f.bd[4], f.bd[3], f.bd[2], f.bd[1], f.bd[0] }, 7);
	} else if (op == 0xfc14) {
		assert(p[3] == 6);
		if (!f.ignores_address) memcpy(f.bd, p + 4, 6);
		complete(op, (const uint8_t[]){ 0 }, 1);
	} else {
		assert(!"a command the chip does not know");
	}
	return true;
}
static bool io_byte(void *c, uint8_t *b, unsigned ms)
{
	(void)c; (void)ms;
	if (f.at == f.in || f.chip_baud != f.host_baud) return false;
	*b = f.out[f.at++];
	return true;
}
static bool io_baud(void *c, uint32_t baud) { (void)c; f.host_baud = baud; f.at = f.in; return true; }
static void io_ready(void *c, bool on) { (void)c; f.held = !on; }
static void io_sleep(void *c, unsigned ms) { (void)c; (void)ms; }
static bool io_load(void *c, const char *name, uint8_t **d, uint32_t *n)
{
	bool is_patch = strcmp(name, "hpbtfw21.tlv") == 0;

	(void)c;
	if (is_patch ? f.no_patch_file : strcmp(name, f.nvm_file) != 0) return false;
	*n = is_patch ? patch_size : nvm_size;
	*d = malloc(*n);                        /* exactly its size, for ASan */
	memcpy(*d, is_patch ? patch : nvm, *n);
	f.loads++;
	return true;
}
static void io_unload(void *c, uint8_t *d, uint32_t n) { (void)c; (void)n; free(d); f.unloads++; }
static void io_log(void *c, const char *l) { (void)c; if (getenv("V")) printf("    %s\n", l); }
static const struct pong_bt_io io = { NULL, io_restart, io_send, io_byte, io_baud, io_ready, io_sleep, io_load, io_unload, io_log };

static struct pong_bt_chip chip;

static void fresh(void)
{
	memset(&f, 0, sizeof(f));
	f.soc_id = 0x400c0210; f.board = 0xb8c; f.nvm_file = "hpnv21.b8c";
	make_files(3);
}
static const char *up(const uint8_t *a)
{
	const char *wrong = pong_bt_bring_up(&io, &chip, PONG_BT_FAST_BAUD, a, false);

	assert(f.loads == f.unloads && !f.held);
	return wrong;
}

static void bring_up(void)
{
	for (uint8_t mode = 0; mode <= 3; mode += 3) {         /* every segment answered, and only the last */
		fresh();
		make_files(mode);
		assert(up(address) == NULL);
		assert(f.restarts == 1 && f.resets == 1 && f.acks == 1 && f.quiet && chip.baud == 3000000 && chip.board == 0xb8c);
		assert(memcmp(f.got_patch, patch, patch_size) == 0 && memcmp(f.bd, address, 6) == 0);
		assert(f.got_nvm[34] == 0x15 && f.got_nvm[35] == 14);           /* in-band sleep off, 3 Mbaud */
	}
	fresh(); assert(up(NULL) == NULL && f.loads == 0 && chip.board == 0xb8c && chip.baud == 115200);      /* identified only */
	fresh(); f.refuses_speed = true; assert(up(address) == NULL && f.restarts == 2 && chip.baud == 115200 && f.got_nvm[35] == 0);
	fresh(); f.ignores_nvm_address = true; assert(up(address) == NULL && memcmp(f.bd, address, 6) == 0);
	fresh(); f.nvm_file = "hpnv21.bin"; assert(up(address) == NULL && strcmp(chip.nvm, "hpnv21.bin") == 0);
	fresh(); f.board = 0x0a; f.nvm_file = "hpnv21.b0a"; assert(up(address) == NULL);
	fresh(); f.no_board = true; f.nvm_file = "hpnv21.bin"; assert(up(address) == NULL && chip.board == 0);
	fresh(); f.soc_id = 0x400c1211; f.nvm_file = "hpnv21g.b8c"; assert(up(address) == NULL);
}

static void failures(void)
{
	fresh(); f.dead = true; assert(up(address) != NULL);
	fresh(); f.stuck_line = true; assert(up(address) != NULL && chip.lost);
	fresh(); f.no_patch_file = true; assert(up(address) != NULL && f.resets == 0 && strcmp(chip.step, "patch") == 0);
	fresh(); f.nvm_file = "none"; assert(up(address) != NULL && f.resets == 0);
	fresh(); f.refuses_segment = true; assert(up(address) != NULL && f.resets == 0 && chip.segment == chip.segments);
	fresh(); f.silent_segment = true; assert(up(address) != NULL && f.resets == 0);
	fresh(); f.ignores_nvm_address = f.ignores_address = true; assert(up(address) != NULL);
	fresh(); nvm_size--; assert(up(address) != NULL && f.got_nvm_size == 0);       /* cut short: nothing of it sent */
}

/* what the console says of the answers */
static void notes(void)
{
	fresh(); f.chip_baud = f.host_baud = 115200;
	assert(up(address) == NULL && strcmp(chip.step, "done") == 0 && chip.errors == 0 && chip.events > 5);
	uint8_t p[64];
	say("\x04\x0e\x04\x01\x0c\x20\x0c", 7); say("\x04\x0f\x04\x00\x01\x05\x04", 7);
	assert(pong_bt_receive(&io, &chip, p, sizeof(p), 1, false) == 7 && pong_bt_receive(&io, &chip, p, sizeof(p), 1, false) == 7);
	assert(chip.errors == 1 && chip.error_of == 0x200c && chip.error_status == 0x0c);
	say("\x04\x36\x07\x05\x01\x02\x03\x04\x05\x06", 10);
	assert(pong_bt_receive(&io, &chip, p, sizeof(p), 1, false) == 10 && chip.error_of == 0x36 && chip.error_status == 5);
}

static void framing(void)
{
	uint8_t p[64], *big;
	unsigned n = 0;

	fresh(); f.chip_baud = f.host_baud = 115200;
	memset(&chip, 0, sizeof(chip));
	say("\xfe\xfd\x04\x0e\x01\x55", 6);
	say("\x02\x01\x20\x03\x00" "abc", 8);
	say("\x03\x01\x00\x02" "xy", 6);
	assert(pong_bt_receive(&io, &chip, p, sizeof(p), 1, false) == 4 && p[3] == 0x55 && chip.sleeps == 1 && f.acks == 1);
	assert(pong_bt_receive(&io, &chip, p, sizeof(p), 1, false) == 8 && p[7] == 'c');
	assert(pong_bt_receive(&io, &chip, p, sizeof(p), 1, false) == 6);
	assert(pong_bt_receive(&io, &chip, p, sizeof(p), 1, false) == 0);
	say("\x04\x0e\x05\x01", 4);                     /* cut short */
	assert(pong_bt_receive(&io, &chip, p, sizeof(p), 1, false) == -1);
	say("\x02\x01\x20\x00\x04rest", 9);              /* longer than the room */
	assert(pong_bt_receive(&io, &chip, p, sizeof(p), 1, false) == -1);
	say("\x77\x04\x0e\x00", 4);                      /* no packet type: thrown away with what follows */
	assert(pong_bt_receive(&io, &chip, p, sizeof(p), 1, false) == -1);
	assert(pong_bt_receive(&io, &chip, p, 4, 1, false) == -1);

	/* anything at all: never past the room (ASan holds it to that), never for ever */
	srand(1);
	for (unsigned round = 0; round < 20000; round++) {
		unsigned length = (unsigned)rand() % 40, room = 5 + (unsigned)rand() % 20;

		f.in = f.at = 0;
		for (n = 0; n < length; n++) {
			uint8_t b = (uint8_t)(rand() % 3 ? rand() % 6 : rand());
			say(&b, 1);
		}
		big = malloc(room);
		for (n = 0; f.at < f.in; n++) {
			assert(n < 100);
			assert(pong_bt_receive(&io, &chip, big, room, 1, round & 1) <= (int)room);
		}
		free(big);
	}
}

static void nvm_and_answers(void)
{
	struct bt_qca_nvm_seen seen;
	struct bt_qca_version v = { .rom = 0x0200, .soc_id = 0x400c0200 };
	uint8_t copy[700], *exact, out[6];
	uint8_t e[] = { 4, 0x0e, 8, 1, 0, 0xfc, 0, 0x23, 2, 0x0b, 0x8c };
	uint16_t board = 0;
	char name[32];

	make_files(3);
	memcpy(copy, nvm, nvm_size);
	assert(bt_qca_nvm_fit(copy, nvm_size, 14, address, false, &seen) && seen.tags == 5 && seen.coex == 0x000ff003);
	assert(copy[16] == 0x55 && copy[21] == 0x06 && copy[nvm_size - 2] == 0x0f);
	assert(bt_qca_nvm_fit(copy, nvm_size, 14, address, true, &seen) && copy[nvm_size - 2] == 0x0d);
	for (unsigned n = 0; n < nvm_size; n++) {               /* every shorter file refused, and none read past */
		exact = malloc(n ? n : 1); memcpy(exact, nvm, n);
		assert(!bt_qca_nvm_fit(exact, n, 14, address, false, &seen));
		free(exact);
	}
	srand(2);
	for (unsigned round = 0; round < 50000; round++) {
		exact = malloc(nvm_size); memcpy(exact, nvm, nvm_size);
		for (int i = 0; i < 3; i++) exact[rand() % nvm_size] = (uint8_t)rand();
		(void)bt_qca_nvm_fit(exact, nvm_size, 14, address, true, &seen);
		(void)bt_qca_identify(exact, nvm_size);
		free(exact);
	}
	assert(bt_qca_board_answer(e, sizeof(e), &board) && board == 0xb8c && !bt_qca_board_answer(e, 10, &board));
	assert(bt_qca_nvm_name(&v, 0xb8c, 0, name, sizeof(name)) && strcmp(name, "hpnv20.b8c") == 0);

	assert(!pong_bt_address_ok((const uint8_t[6]){ 0 }) && !pong_bt_address_ok((const uint8_t[]){ 0, 0, 0, 0, 0x5a, 0xad }));
	assert(!pong_bt_address_ok((const uint8_t[]){ 1, 2, 3, 4, 5, 6 }) && !pong_bt_address_from_wifi((const uint8_t[6]){ 0 }, out));
	assert(pong_bt_address_from_wifi((const uint8_t[]){ 0x02, 2, 3, 4, 5, 6 }, out) && out[0] == 0x06 && out[5] == 6);
	for (unsigned b = 0; b < 256; b += 2) {                 /* locally administered, unicast, never the Wi-Fi's */
		const uint8_t wifi[] = { (uint8_t)b, 2, 3, 4, 5, 6 };
		assert(pong_bt_address_from_wifi(wifi, out) && (out[0] & 3) == 2 && out[0] != b);
	}

	uint8_t le_host[] = { 1, 0x6d, 0x0c, 2, 1, 1 }, power[] = { 4, 0x0e, 5, 1, 0x07, 0x20, 0x0c, 0 };
	pong_bt_fix_command(le_host, 6); assert(le_host[4] == 1 && le_host[5] == 0);
	pong_bt_fix_event(power, 8); assert(power[6] == 0);
}

/* the phone's files: what they are, and an NVM fitted */
static int real(int argc, char **argv)
{
	int bad = 0;

	for (int i = 1; i < argc; i++) {
		FILE *h = fopen(argv[i], "rb");
		uint8_t *d;
		long n;
		struct bt_qca_nvm_seen seen;
		struct bt_qca_file k;
		bool ok;

		if (h == NULL || fseek(h, 0, SEEK_END) || (n = ftell(h)) <= 0) { printf("FAIL %s: not readable\n", argv[i]); return 1; }
		rewind(h);
		d = malloc((size_t)n);
		assert(d && fread(d, 1, (size_t)n, h) == (size_t)n);
		fclose(h);
		k = bt_qca_identify(d, (uint32_t)n);
		ok = k.kind == BT_QCA_PATCH || (k.kind == BT_QCA_NVM && bt_qca_nvm_fit(d, (uint32_t)n, 14, address, false, &seen));
		if (k.kind == BT_QCA_PATCH) printf("%s: patch, ROM %#x, mode %u, %u segments\n", argv[i], k.rom_build, k.mode, bt_qca_segments((uint32_t)n));
		if (!ok) { printf("FAIL %s: kind %d\n", argv[i], k.kind); bad++; }
		free(d);
	}
	printf("%d files, %d bad\n", argc - 1, bad);
	return bad != 0;
}

int main(int argc, char **argv)
{
	if (argc > 1) return real(argc, argv);
	notes();
	framing();
	nvm_and_answers();
	bring_up();
	failures();
	puts("test_pong_bt: PASS");
	return 0;
}
