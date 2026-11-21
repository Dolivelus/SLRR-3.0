#!/usr/bin/env python3
"""Sample SLRR's cache counters straight out of the running process.

The compile-button route needs the options menu, so it cannot observe anything
while a scene is loaded. But the counters live at known absolute addresses in
the PE's .data, and Wine maps the image at its preferred base with no ASLR, so
/proc/<pid>/mem can be read directly.

    0x0065C234  cfg_mem_texture_current
    0x0065BD44  cfg_mem_vertex_current
    0x00765F60  cfg_mem_instance_current
    0x00618D54  cfg_mem_texture_max      (static, as a sanity check)
    0x00618D4C  cfg_mem_vertex_max       (static)

If the max values read back as 1048576000 the mapping is right; if they do not,
the addresses are not where this assumes and the current values are noise.
"""
import os
import struct
import sys
import time

ADDRS = [
    ('texture_current',  0x0065C234),
    ('vertex_current',   0x0065BD44),
    ('instance_current', 0x00765F60),
    ('texture_max',      0x00618D54),
    ('vertex_max',       0x00618D4C),
]


def find_pid(name='Slrr_GI.exe'):
    """Exact match on /proc/<pid>/comm.

    Substring-matching cmdline matches this harness's own shell, whose command
    line quotes the executable name -- the same trap as 'pkill -f Slrr_GI'.
    comm is the process's own name and cannot collide that way.
    """
    hits = []
    for d in os.listdir('/proc'):
        if not d.isdigit():
            continue
        try:
            comm = open('/proc/%s/comm' % d).read().strip()
        except OSError:
            continue
        # comm is truncated to 15 chars by the kernel
        if comm == name[:15]:
            hits.append(int(d))
    if not hits:
        return None
    if len(hits) > 1:
        print('warning: %d matching processes %s, using first' % (len(hits), hits))
    return hits[0]


def read_u32(fd, addr):
    try:
        return struct.unpack('<I', os.pread(fd, 4, addr))[0]
    except OSError:
        return None


def main():
    interval = float(sys.argv[1]) if len(sys.argv) > 1 else 15.0
    count = int(sys.argv[2]) if len(sys.argv) > 2 else 40
    pid = find_pid()
    if not pid:
        print('Slrr_GI.exe not running')
        return 1
    print('pid %d' % pid)
    fd = os.open('/proc/%d/mem' % pid, os.O_RDONLY)

    # sanity: the static caps must read back as 1000 MiB
    tmax = read_u32(fd, 0x00618D54)
    vmax = read_u32(fd, 0x00618D4C)
    if tmax != 1048576000 or vmax != 1048576000:
        print('mapping check FAILED: texture_max=%s vertex_max=%s' % (tmax, vmax))
        print('the addresses are not where this assumes; values would be noise')
        return 1
    print('mapping check ok: both caps read 1048576000 (1000 MiB)\n')

    print('%-8s %12s %12s %10s %10s' %
          ('t_sec', 'texture_KiB', 'vertex_KiB', 'instances', 'rss_MiB'))
    t0 = time.time()
    for _ in range(count):
        tex = read_u32(fd, 0x0065C234)
        vtx = read_u32(fd, 0x0065BD44)
        ins = read_u32(fd, 0x00765F60)
        if tex is None:
            break
        try:
            rss = int(open('/proc/%d/statm' % pid).read().split()[1]) * 4 // 1024
        except OSError:
            break
        print('%-8.0f %12d %12d %10d %10d'
              % (time.time() - t0, tex // 1024, vtx // 1024, ins, rss))
        sys.stdout.flush()
        time.sleep(interval)
    return 0


if __name__ == '__main__':
    sys.exit(main())
