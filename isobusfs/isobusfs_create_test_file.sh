#!/bin/bash
# SPDX-License-Identifier: LGPL-2.0-only
# SPDX-FileCopyrightText: 2023 Oleksij Rempel <linux@rempel-privat.de>

# Arguments: path to the file and the file size
FILEPATH=$1
FILESIZE=$2

# Write FILESIZE / 4 increasing 32-bit numbers, each XORed with 0xdeadbeef,
# in big-endian byte order.
perl -e 'print pack("N*", map { $_ ^ 0xdeadbeef } 0 .. int($ARGV[0] / 4) - 1)' \
	"$FILESIZE" > "$FILEPATH"
