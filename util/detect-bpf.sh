#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
#
# Copyright (c) 2026 Oracle.  All Rights Reserved.
# Author: Darrick J. Wong <djwong@kernel.org>

# Detect if the given clang and bpftool can compile a BPF object, and emit
# the path to the vmlinux.h file that BPF programs need.

if [ -z "$1" ] || [ "$1" = "--help" ]; then
	echo "Usage: $0 clang_path bpftool_path [path to vmlinux.h]"
	exit 1
fi

clang_prog="$1"
bpftool_prog="$2"
incfile="$3"

source_file="$(mktemp -u)"

cat > "${source_file}.c" << ENDL
#include <vmlinux.h>
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>

char LICENSE[] SEC("license") = "GPL v2";

SEC("struct_ops/hooba")
int BPF_PROG(moocow, unsigned long long arg)
{
    return arg + 1;
}
ENDL

trap 'rm -f "${source_file}".[coh]' TERM INT EXIT QUIT

# Detect vmlinux.h location
# RHEL
locations=("/usr/src/kernels/$(uname -r)/vmlinux.h")
# Debian
locations+=("/usr/include/$(gcc -print-multiarch)/linux/bpf/vmlinux.h")

if [ -n "${incfile}" ]; then
	locations=("${incfile}")
fi

include=
for path in "${locations[@]}"; do
	if [ -s "${path}" ]; then
		include="$(dirname "${path}")"
		break;
	fi
done

"${clang_prog}" --target=bpf -I "${include}" -c "${source_file}.c" -o "${source_file}.o" || exit
"${bpftool_prog}" gen skeleton "${source_file}.o" > "${source_file}.h" || exit

test -s "${source_file}.h" && echo "${include}"
