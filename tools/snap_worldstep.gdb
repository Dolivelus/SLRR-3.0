set pagination off
handle SIGSTOP nostop noprint pass
break *0x4a5190
continue
printf "WSTEP this=%x ret=%x dt=%x\n", $ecx, *(unsigned*)($esp), *(unsigned*)($esp+4)
info registers
shell cd /home/claude/slrr-vm/tools && python3 -P procmem.py snap /tmp/claude-0/snap
delete
tbreak *(*(unsigned*)$esp)
continue
printf "AFTER eax=%x\n", $eax
shell cd /home/claude/slrr-vm/tools && python3 -P procmem.py snap /tmp/claude-0/snap_after
detach
