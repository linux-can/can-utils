#!/bin/bash
# SPDX-License-Identifier: LGPL-2.0-only
# SPDX-FileCopyrightText: 2023 Oleksij Rempel <linux@rempel-privat.de>

# Usage: isobusfs_create_test_dirs.sh [manufacturer code, default 0]
#
# Builds the volumes for the selftest of isobusfs-cli in the current
# directory, which should be empty:
#
#   isobusfs-srv -i vcan0 -a 80 -v vol1:<this directory> \
#	-v vol2:<this directory>/vol2 -d vol1
#   isobusfs-cli -i vcan0 -a 90 -r 80, then the command "selftest"
#
# With two volumes, the server needs the default volume -d. Write the two
# volume paths without a trailing "/", or the server sees two different
# paths and selftest 10 cannot catch a shared handle. A second run with
# both paths ending in "/" checks that a trailing "/" does not open the
# manufacturer-specific directories of selftest 6.
#
# A client without a NAME has manufacturer code 0. To check that "~"
# follows the NAME of the client, build the volume with code 1234 and run
# the client with a NAME of that code:
#
#   isobusfs_create_test_dirs.sh 1234
#   j1939acd -r 0x90 0xa0a082019a400002 vcan0 &
#   isobusfs-cli -i vcan0 -n 0xa0a082019a400002 -r 80

mkdir -p dir1/dir2/dir3/dir4
mkdir -p dir1/dir2/dir3/dir5
# the manufacturer-specific directory of the client, the target of "~"
mkdir -p "$(printf 'MCMC%04u' "$((10#${1:-0}))")"/msd_dir1/msd_dir2/~/~tilde_dir
mkdir -p dir1/~/~
# the manufacturer-specific directories of other manufacturers, 9999 and
# 0 (1 for code 0), and plain directories: five or three digits, not
# digits, text after the dot, MCMD, one in dir1 and one named vol2MCMC9999
code=$((10#${1:-0}))
other=$(printf 'MCMC%04u' "$((code ? 0 : 1))")
for d in MCMC9999 mcmc9999 "$other" MCMC99999 MCMC999 MCMCabcd MCMC9999.x \
	MCMD9999 dir1/MCMC9999 vol2MCMC9999; do
	mkdir -p "$d"
	echo "hello" > "$d"/file0
done
# A plain directory "~" in the root, addressed by "\~\".
mkdir '~'

echo "hello" > dir1/dir2/file0
# vol2 lies inside vol1: its file0 is also \\vol1\vol2\file0
mkdir vol2
echo "hello" > vol2/file0
# another manufacturer's directory at the root of vol2
mkdir vol2/MCMC9999
echo "hello" > vol2/MCMC9999/file0

"$(dirname "$0")"/isobusfs_create_test_file.sh dir1/dir2/file1k 1024
"$(dirname "$0")"/isobusfs_create_test_file.sh dir1/dir2/file1m 1048576

# File and directory names testing
mkdir 'dir1/dir2/special_chars_*?/'
touch 'dir1/dir2/back\slash'
touch 'dir1/dir2/star*'
touch 'dir1/dir2/question?'
touch $'dir1/dir2/control\001'
touch $'dir1/dir2/delete\177'
touch 'dir1/dir2/with space'
mkdir 'dir1/dir2/unicode_名字'

# Define the long suffix for the filenames
long_suffix="abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnop"

# Loop to create 300 files with long names
for count in {1..300}; do
    touch "long_name_${count}_${long_suffix}"
done

touch dir1/dir2/hidden_file
touch dir1/dir2/readonly_file
touch dir1/dir2/executable_file
touch dir1/dir2/no_read_permission_file

# Setting permissions
chmod 444 dir1/dir2/readonly_file  # Read-only file
chmod +x dir1/dir2/executable_file  # Executable file
chmod 000 dir1/dir2/no_read_permission_file  # No read permission for anyone

# Create directories for date problems
mkdir "dir1/dir2/y2000_problem"
mkdir "dir1/dir2/y2038_problem"
mkdir "dir1/dir2/y1979_problem"
mkdir "dir1/dir2/y1980_problem"
mkdir "dir1/dir2/y2107_problem"
mkdir "dir1/dir2/y2108_problem"

# Change timestamps to reflect specific years
# Year 2000
touch -d '2000-01-01 00:00:00' dir1/dir2/y2000_problem

# Year 2038 - beyond 19 January 2038, Unix timestamp issue
touch -d '2038-01-20 00:00:00' dir1/dir2/y2038_problem

# Year 1980 - minimal year supported
touch -d '1979-12-31 23:59:59' dir1/dir2/y1979_problem
touch -d '1980-01-01 00:00:00' dir1/dir2/y1980_problem

# Year 2107 - max year 1980+127
touch -d '2107-12-31 23:59:59' dir1/dir2/y2107_problem
touch -d '2108-01-01 00:00:00' dir1/dir2/y2108_problem

