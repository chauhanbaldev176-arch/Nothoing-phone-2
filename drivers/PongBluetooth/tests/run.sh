#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Host tests, under ASan and UBSan. Arguments: the phone's own hpbtfw*/hpnv* files, to be parsed too.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
for t in test_pong_bt bt_hci_test bt_queue_test; do
    "${CC:-cc}" -std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
        "$here/$t.c" -o "$out/$t"
done
"$out/test_pong_bt"
for t in bt_hci_test bt_queue_test; do
    list=$("$out/$t"); [ -n "$list" ]
    for scenario in $list; do "$out/$t" "$scenario"; done
done
[ $# -eq 0 ] || "$out/test_pong_bt" "$@"
