#!/bin/bash
# host tests of AnathemaFB, each without optimization, with it (warnings differ) and with the sanitizers; CXX=clang++ for clang
# QUICK=1, for every push: with the sanitizers only and without lock_mutants.py; the long list runs all of it
set -e
cd "$(dirname "$0")"
T=$(mktemp -d); trap 'rm -r "$T"' EXIT
bash ./glue_parts.sh "$T"
# hw_test.cpp brings the bit of IOKit it needs itself
for f in IOKit/IOLib.h IOKit/IOMemoryDescriptor.h IOKit/IOBufferMemoryDescriptor.h IOKit/pci/IOPCIDevice.h IOKit/IOReturn.h IOKit/IOLocks.h IOKit/IOPlatformExpert.h libkern/OSAtomic.h IOKit/IOMessage.h IOKit/IOWorkLoop.h; do
	mkdir -p "$T/kit/${f%/*}"; : > "$T/kit/$f"
done
for f in IOService IOTimerEventSource IODeviceMemory graphics/IOFramebuffer; do mkdir -p "$T/kit/IOKit/graphics"; : > "$T/kit/IOKit/$f.h"; done
mkdir -p "$T/kit/pexpert" "$T/lock"; : > "$T/kit/pexpert/pexpert.h"
bash ./lock_watch.sh "$T"
locks() { local p; for p; do wait "${p% *}" || { cat "$T/${p#* }.out"; exit 1; }; tail -n 1 "$T/${p#* }.out"; done; }
opts=(-O0 -O2 -O3 "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all")
if [ -n "${QUICK:-}" ]; then opts=("${opts[3]}"); fi
for o in "${opts[@]}"; do
	for t in "test.cpp" "gen12_test.cpp -I$T/kit" "xe_twin_test.cpp -I$T/kit -I$T" "virtio_twin_test.cpp -I$T" "svga_test.cpp" "vmrpc_test.cpp" "busymarks_test.cpp" "flip_test.cpp" "panel_pwm_test.cpp" "cached_map_test.cpp" "park_test.cpp" "awake_test.cpp" "sleep_order_test.cpp" "colour_test.cpp" "../shared/tests/colour_table_test.cpp" "intel_colour_test.cpp" "card_read_test.cpp" "paint_asleep_test.cpp" "glue_test.cpp -pthread -I$T" "hw_test.cpp -I$T/kit" "guest_account_test.cpp" "user_copy_test.cpp" "v3d_checks_test.cpp" "idisp_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp idisp_panel.cpp" "idisp_gen9_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp idisp_panel.cpp" "idisp_two_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp idisp_panel.cpp" "idisp_hsw_two_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp idisp_panel.cpp" "idisp_three_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp idisp_panel.cpp" "idisp_modes_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp idisp_panel.cpp" "adisp_test.cpp adisp.cpp" "adisp_edid_test.cpp adisp_edid.cpp -I$T/kit" "amd_test.cpp adisp.cpp adisp_edid.cpp -I$T/kit" "idisp_bdw_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp idisp_panel.cpp" "idisp_bdw_two_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp idisp_panel.cpp"; do
		echo "== ${CXX:-c++} $o ${t%% *}"
		# shellcheck disable=SC2086
		${CXX:-c++} -std=gnu++17 -Wall -Wextra -Werror -Wno-multichar -mno-red-zone $o $t -o "$T/t"
		"$T/t"
	done
	# the checker of VMware's 3D commands (svga3d_mutants.py takes its checks out one by one)
	echo "== ${CXX:-c++} $o svga3d_check_test.cpp svga3d_objects_test.cpp svga3d_card_test.cpp"
	for t in svga3d_check_test.cpp svga3d_objects_test.cpp svga3d_card_test.cpp; do
		# shellcheck disable=SC2086
		${CXX:-c++} -std=gnu++17 -Wall -Wextra -Werror -Wno-address-of-packed-member -Wno-missing-field-initializers $o $t -o "$T/t"
		"$T/t"
	done
	# the exchange of the memory behind macOS's mappings, with xnu's rules for it (hosttest/colour)
	echo "== ${CXX:-c++} $o colour_screen_test.cpp"
	# shellcheck disable=SC2086
	${CXX:-c++} -std=gnu++17 -Wall -Wextra -Werror -Wno-unused-parameter -Ihosttest/colour $o -fno-sanitize=vptr colour_screen_test.cpp -o "$T/t"
	"$T/t"
	# the same with threads: the kernel's text console paints through all of it, holding a spin lock
	echo "== ${CXX:-c++} $o colour_threads_test.cpp"
	# shellcheck disable=SC2086
	${CXX:-c++} -std=gnu++17 -Wall -Wextra -Werror -Wno-unused-parameter -pthread -Ihosttest/colour_threads -Ihosttest/colour $o -fno-sanitize=vptr colour_threads_test.cpp -o "$T/t"
	"$T/t"
	# the display goes off and comes back: what the panel shows, in every order macOS may ask for it
	echo "== ${CXX:-c++} $o console_wake_test.cpp"
	mkdir -p "$T/wake"
	bash ./console_wake_parts.sh "$T/wake"
	# shellcheck disable=SC2086
	${CXX:-c++} -std=gnu++17 -Wall -Wextra -Werror -Wno-multichar -Wno-unused-function -Wno-unused-parameter $o -I"$T/wake" console_wake_test.cpp -o "$T/t"
	"$T/t"
	# the kernel panics: whose screen is shown, what stands there and for how long
	echo "== ${CXX:-c++} $o panic_text_test.cpp"
	mkdir -p "$T/panic"
	bash ./panic_text_parts.sh "$T/panic"
	# shellcheck disable=SC2086
	${CXX:-c++} -std=gnu++17 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function $o -I"$T/panic" panic_text_test.cpp -o "$T/t"
	"$T/t"
	# the virtio driver's own code against a device that is gone, silent or odd, and without memory (hosttest/ stands in for IOKit)
	echo "== ${CXX:-c++} $o virtio_fault_test.cpp"
	# shellcheck disable=SC2086
	${CXX:-c++} -std=gnu++17 -Wall -Werror -Wno-multichar -Wno-address-of-packed-member -Wno-mismatched-tags -Ihosttest $o virtio_fault_test.cpp edid.cpp -o "$T/t"
	"$T/t"
	# its two time limits, each with a case that runs into it
	for c in "endless computed 1 s" "blocked 2 s on the clock"; do
		if out=$("$T/t" "${c%% *}") || [[ $out != "${c%% *}: FAILED, ${c#* }"* ]]; then echo "virtio_fault_test.cpp: the limit for \"${c%% *}\" did not end it: $out"; exit 1; fi
		echo "ended, as it must: $out"
	done
	# what is on the screen around a sleep, for each display driver (lock_watch.h says what is wanted; side by side, they share nothing)
	I="idisp.cpp idisp_edid.cpp idisp_gen9.cpp idisp_panel.cpp"; P=()
	for t in "lock_hsw_test.cpp $I" "lock_bdw_test.cpp $I" "lock_gen9_test.cpp $I" "lock_amd_test.cpp adisp.cpp adisp_edid.cpp" "-Ihosttest lock_virtio_test.cpp edid.cpp" "lock_nv_test.cpp" "lock_firmware_test.cpp" "lock_gen12_test.cpp"; do
		n=lock_${t#*lock_}; n=${n%%.*}
		# shellcheck disable=SC2086
		{ ${CXX:-c++} -std=gnu++17 -Wall -Werror -Wno-multichar -Wno-address-of-packed-member -Wno-mismatched-tags $o $t -I"$T" -I"$T/kit" -o "$T/$n" && "$T/$n"; } > "$T/$n.out" 2>&1 & P+=("$! $n")
		if [ ${#P[@]} = 4 ]; then locks "${P[@]}"; P=(); fi
	done
	echo "== ${CXX:-c++} $o lock_*_test.cpp"
	locks "${P[@]}"
done
# and they must notice a picture that is not painted, painted in half or too late, and a flipped screen that stays
if [ -z "${QUICK:-}" ]; then JOBS=${JOBS:-4} python3 lock_mutants.py "$T/lock"; fi
# that test must notice when the console is not sent aside before an exchange, or nobody waits for the character it paints
mkdir "$T/m"; cp colour_threads_test.cpp colour_screen.h "$T/m/"
for cut in '/^\t\taper->consoleAside();$/s/.*/\t\tbreak;/' 's/if (now >= aper->clearAt) break;/break;/'; do
	sed "$cut" colour_screen.cpp > "$T/m/colour_screen.cpp"
	if cmp -s colour_screen.cpp "$T/m/colour_screen.cpp"; then echo "nothing cut out: $cut"; exit 1; fi
	${CXX:-c++} -std=gnu++17 -w -O2 -pthread -I. -Ihosttest/colour_threads -Ihosttest/colour "$T/m/colour_threads_test.cpp" -o "$T/t"
	if "$T/t"; then echo "colour_threads_test.cpp did not notice: $cut"; exit 1; fi
done
for o in -O2 "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"; do
	echo "== ${CC:-cc} $o edid_modes_test.c"
	# shellcheck disable=SC2086
	${CC:-cc} -std=c11 -Wall -Wextra -Werror $o ../shared/tests/edid_modes_test.c -o "$T/t"
	"$T/t"
done
bash ./panel_pwm_test.sh
bash ./panel_light_test.sh
python3 harness/bdw_look_test.py
echo "all ok"
