#!/bin/sh
export GTK_THEME=Adwaita:dark
export GTK2_RC_FILES=/usr/share/themes/Default/gtk-2.0/gtkrc
# a modern-looking shell: wallpaper + menubar on top + rounded dock at the bottom
feh --bg-fill /usr/share/easyos/wallpaper.png
polybar easyos >/dev/ttyS0 2>&1 &
sleep 1
tint2 >/dev/ttyS0 2>&1 &
