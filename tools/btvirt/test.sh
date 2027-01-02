#!/bin/bash
# test.sh [ROUNDS]: host tests of btv.c and btv_up.c, no macOS and no adapter needed. CC, OPT and SAN choose compiler, optimisation and
# checks; FIRMWARE=folder: btv_up.c with the real btfw_*.c and real files too; MUTANTS=1: do the tests catch planted mistakes (3 min)
cd "$(dirname "$0")" && o=$(mktemp -d "${TMPDIR:-/tmp}/btv.XXXXXX") || exit 1; S=(); D=(); trap 'rm -f "${S[@]}" "${D[@]}" "$o/ms" "$o/a" "$o/g" "$o/s" "$o/w" "$o/t" "$o/b.o" "$o/b.su" "$o/up" "$o/upm"; rmdir "$o"' EXIT
python3 check_table.py || exit 1
F=../../AnathemaBTFirmware
I="-isystem sbc/encoder/include -isystem sbc/decoder/include"
c() { ${CC:-clang} -std=gnu2x ${OPT:--O1} -g -Wall -Wextra -Werror ${SAN--fsanitize=address,undefined -fno-sanitize-recover} -I. $I "$@"; }
# the coder as it is upstream: with -fwrapv, see sbc/README.md, and without our warnings
for f in sbc/*/srce/*.c; do ${CC:-clang} -w ${OPT:--O1} -g ${SAN--fsanitize=address,undefined -fno-sanitize-recover} -fwrapv $I -c "$f" -o "$o/$(basename "$f" .c).o" || exit 1; S+=("$o/$(basename "$f" .c).o"); done
c msbc.c test_msbc.c "${S[@]}" -lm -o "$o/ms" && "$o/ms" "${1:-300}" || exit 1
c "${SRC:-btv.c}" test_btv.c msbc.c "${S[@]}" -o "$o/t" && "$o/t" "${1:-300}" || exit 1
c test_bac.c -o "$o/a" && "$o/a" "${1:-300}" || exit 1
c test_gone.c -o "$o/g" && "$o/g" || exit 1
for f in $F/AnathemaBTFirmware.cpp ../../AnathemaBTVirt/AnathemaBTVirt.cpp; do  # both drivers start from the same value and ask once
	[ "$(grep -B9 'PE_parse_boot_argn("anbtvirt"' $f | grep -cE '^\s*uint32_t (virt|on) = BTWAY_DEFAULT;')" = 1 ] && [ "$(grep -c 'PE_parse_boot_argn("anbtvirt"' $f)" = 1 ] || { echo "FAILED: $f and BTWAY_DEFAULT"; exit 1; }
done
c test_way.c -o "$o/w" && "$o/w" && python3 mutants_way.py || exit 1
c test_sound.c -o "$o/s" && "$o/s" || exit 1
c -I$F btv_up.c test_up.c -o "$o/up" && "$o/up" || exit 1
c -I$F -I$F/test -DMODEL -Wno-format-truncation btv_up.c test_up.c $F/test/model.c $F/btfw.c $F/btfw_{intel,rtl,mtk,qca}.c -o "$o/upm" && "$o/upm" ${FIRMWARE:+"$FIRMWARE"} || exit 1
# how deep the stack gets, the coder included: all in one object, as the kext is built
for f in btv.c msbc.c sbc/*/srce/*.c; do n=$o/d-$(basename "$f" .c); D+=("$n.o" "$n.su"); clang -w -std=gnu2x -O2 -fwrapv -fno-stack-protector -c -fstack-usage -I. $I "$f" -o "$n.o" || exit 1; done
ld -r "$o"/d-*.o -o "$o/b.o" && cat "$o"/d-*.su > "$o/b.su" && python3 depth.py "$o/b.o" 1000 || exit 1
[ -z "$MUTANTS" ] || python3 mutants.py 40
