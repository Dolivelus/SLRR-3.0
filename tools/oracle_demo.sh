#!/bin/bash
# Click DEMO on the original's main menu (oracle_session.sh) and wait for the race.
export DISPLAY=:95
xdotool mousemove 455 220; sleep 0.6; xdotool mousedown 1; sleep 0.3; xdotool mouseup 1
n=0; until [ $n -ge ${1:-14} ]; do sleep 5; n=$((n+1)); done
import -window root /tmp/claude-0/demo.png
