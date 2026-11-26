#!/bin/bash
# SLRR 3.0, on the PC's side (copied to checks\): the whole-state check's runs for a list of rewrites.
#   det_jobs.sh LIST PREFIX [MODE]
# writes checks\jobs.txt: PREFIX_<script> (with the test harness, template tpl-harness) and
# PREFIX_<script>n (without) on all 12 scripts, LIST native. MODE: shots (the check build,
# default) or record (the release build). The translation's runs are b_<script> and b_<script>n
# (LIST "none"); det_diff.py compares each run with them.
L=$1; P=$2; M=${3:-shots}; : > jobs.txt
for t in drive garage caynon damage deadisland drag drift mpidrift nevada physiclab testtrack topgear; do
  s=$t.args; f=4800; [ $t = drive ] && s=drive_script.args; [ $t = garage ] && { s=garage_script.args; f=3300; }
  cp -f $L ${P}_$t.list; cp -f $L ${P}_${t}n.list
  printf "${P}_$t $s $f $M 200 det tpl-harness\r\n${P}_${t}n $s $f $M 200 det\r\n" >> jobs.txt
done
