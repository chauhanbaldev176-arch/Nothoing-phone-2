/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Between the QCA6490's driver (PongBluetooth27.cpp) and the side bluetoothd talks to (PongBtHost.c).
 * From HakiOS include/board/bt.h.
 */
#ifndef PONG_BT_H
#define PONG_BT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct pong_bt_controller {
	const char *name;
	/* one whole H4 packet to the controller: 0, or an errno */
	int (*send)(const uint8_t *h4, unsigned length);
	/* one whole H4 packet from it, waiting WAIT_MS at most for its first byte: its length; 0 when none came (or the
	 * wait was cut short by kick); < 0 when what came was not one, and was thrown away */
	int (*receive)(uint8_t *h4, unsigned room, unsigned wait_ms);
	/* a receive that waits is to come back at once: bluetoothd has written something */
	void (*kick)(void);
};

/* 0 off, 1 coming up, 2 bluetoothd has it, 3 checked and powered off again, -1 failed: sysctl kern.hakios.bt_state (PongBtHost.c) */
extern int pong_bt_state;
/* boot-arg pong_bt=1|2|3 (0, the default: nothing is touched) */
void pong_bt_start(void);
/* Its lock and sysctls: once, before all else. 0, or an errno */
int pong_bt_host_init(void);
/* The kernel control bluetoothd connects to, made before the service that sends it there and kept for good: a connect
 * waits for the bring-up's end. 0, or an errno */
int pong_bt_host_listen(void);
/* The rest of the Darwin side made, and a thread carrying packets for good: 0, or an errno (nothing is made then) */
int pong_bt_host_start(const struct pong_bt_controller *controller);
/* The IORegistry service bluetoothd finds the controller by, made before the chip is up: 0, or an errno; and taken away */
int pong_bt_publish(void);
void pong_bt_unpublish(void);

/* The console's `bluetooth`, bluetoothd's side of it: written into OUT (ROOM bytes), its length */
unsigned pong_bt_host_text(char *out, unsigned room);

#ifdef __cplusplus
}
#endif
#endif
