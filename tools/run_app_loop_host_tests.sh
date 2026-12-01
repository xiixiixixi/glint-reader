#!/bin/sh
set -eu
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  -Itools/app_loop_stubs -Imain/app -Imain/ui -Itools/ui_gesture_stubs \
  tools/app_loop_host_test.c main/app/app_loop.c main/ui/ui_gesture.c -o "$out/test"
"$out/test"
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  -Itools/app_loop_stubs -Imain/app -Imain/ui -Itools/ui_gesture_stubs \
  tools/ui_menu_host_test.c main/ui/ui_menu.c -o "$out/menu"
"$out/menu"
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  -Imain/app -Imain/ui -Imain -Itools/app_loop_stubs -Imain/font \
  tools/font_pick_host_test.c -o "$out/font_pick"
"$out/font_pick"
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  -Imain/ui -Imain/app -Imain/font -Icomponents/read_pico_pmu/include -Itools/pmu_host_stubs -Itools/app_loop_stubs \
  tools/ui_battery_host_test.c -o "$out/battery"
"$out/battery"
