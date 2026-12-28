"""Bounded R76S.CFG handling for the public R13 installer. Never log input."""
import fcntl
import os
import stat
import struct

SECTOR = 512
START = 16 << 20
END = 528 << 20
SHORT = b'R76S    CFG'


def require(ok):
    if not ok:
        raise ValueError('Invalid R76S.CFG or FAT slot')


def checked(api, data):
    # Validation failures must not expose parser arguments, file contents or partial input.
    try:
        require(type(data) is bytes and len(data) == SECTOR)
        mode, _ = api['validate'](data)
        require(mode in ('none', 'password', 'ssh-ed25519'))
        return mode
    except Exception:
        raise ValueError('Invalid R76S.CFG') from None


def template(api):
    data = api['blank']()
    require(checked(api, data) == 'none' and any(data))
    return data


def expected(slot):
    require(type(slot) is int and slot % SECTOR == 0 and START < slot <= END - SECTOR)
    return slot


def read_at(fd, off, n):
    data = os.pread(fd, n, off)
    require(len(data) == n)
    return data


def unique(fd, start, stop, blank, slot):
    # Check the entire boot partition, including matches across read boundaries.
    overlap, found = b'', 0
    for off in range(start, stop, 4 << 20):
        buf = overlap + read_at(fd, off, min(stop-off, 4 << 20))
        k = buf.find(blank)
        if k != -1:
            require(off - len(overlap) + k == slot and buf.find(blank, k+1) < 0)
            found += 1
        overlap = buf[-(SECTOR-1):]
    require(found == 1)


def u16(buf, p):
    return struct.unpack_from('<H', buf, p)[0]


def u32(buf, p):
    return struct.unpack_from('<I', buf, p)[0]


def locate(fd, blank, *, installer=False):
    """The slot is derived from the filesystem, never a user field or signature search."""
    require(type(blank) is bytes and len(blank) == SECTOR and any(blank))
    label, length = (b'R76S_FLASH', 128 << 20) if installer else (b'R76S_BOOT', 512 << 20)
    part = read_at(fd, 1024, 128)
    require(part[56:128].decode('utf-16le').rstrip('\0').encode('ascii') == label)
    require(struct.unpack_from('<QQQ',part,32) == (32768, (START+length)//SECTOR-1, 4))
    b = read_at(fd, START, SECTOR)
    require(b[510:] == b'\x55\xaa' and b[82:90] == b'FAT32   ' and b[71:82].rstrip() == label)
    require(u16(b,11) == SECTOR and b[13] in (1,2,4,8,16,32,64) and b[16] == 2 and
            u16(b,17) == u16(b,19) == u16(b,22) == u16(b,40) == u16(b,42) == 0)
    reserved, sectors, track = u16(b,14), u32(b,32), u16(b,24)
    count = length//SECTOR
    require(2 <= reserved < count and 1 <= track <= 63 and sectors in (count,count//track*track))
    end = START + sectors*SECTOR
    fat = START + reserved*SECTOR
    n = u32(b,36)*SECTOR
    first = fat + 2*n
    width = b[13]*SECTOR
    last = (end-first)//width + 1
    require(0 < n <= 8 << 20 and first < end and 65525 <= last-1 and (last+1)*4 <= n)
    table = read_at(fd, fat, n)
    require(table == read_at(fd, fat+n, n))
    def sector(cluster):
        require(2 <= cluster <= last)
        pos = first + (cluster-2)*width
        require(first <= pos <= end-width)
        return pos
    def link(cluster):
        return u32(table, cluster*4) & 0x0fffffff

    # Traverse every directory, including long names. A short-name alias, a
    # duplicate entry or a shared data cluster must not redirect the one write.
    todo = [(u32(b,44),True)]
    visited = set()
    heads = []
    target = None
    while todo:
        cluster, root = todo.pop()
        long = {}
        while True:
            require(cluster not in visited and len(visited) < 1024)
            visited.add(cluster)
            data = read_at(fd, sector(cluster), width)
            for at in range(0,len(data),32):
                e = data[at:at+32]
                if e[0] == 0:
                    break
                if e[0] == 0xe5:
                    long.clear()
                    continue
                if e[11] == 15:
                    k = e[0] & 31
                    require(1 <= k <= 20 and k not in long)
                    long[k] = e[1:11]+e[14:26]+e[28:32]
                    continue
                head = (u16(e,20)<<16) | u16(e,26)
                if long:
                    name = b''.join(long[k] for k in sorted(long)).decode('utf-16le').split('\0',1)[0]
                    require(name.casefold().rstrip(' .') != 'r76s.cfg')
                if root and e[:11].upper() == SHORT:
                    require(target is None and not long and e[:11] == SHORT and
                            e[11] in (0,32) and u32(e,28) == SECTOR)
                    target = head
                    sector(head)
                long.clear()
                heads.append(head)
                if e[11] & 16 and e[:11] not in (b'.          ',b'..         '):
                    todo.append((head,False))
            else:
                cluster = link(cluster)
                if cluster < 0x0ffffff8:
                    continue
            break
    require(target is not None and target not in visited and heads.count(target) == 1)
    require(link(target) >= 0x0ffffff8)
    require(all((value & 0x0fffffff) != target for value, in struct.iter_unpack('<I',table)))
    slot = sector(target)
    require(read_at(fd,slot,SECTOR) == blank)
    unique(fd, START, START+length, blank, slot)
    return expected(slot)


def verify_source(fd, api, slot):
    require(locate(fd,template(api)) == expected(slot))


def read_card(path, api):
    try:
        fd = os.open(path, os.O_RDONLY|os.O_NOFOLLOW|os.O_CLOEXEC|os.O_NONBLOCK)
        try:
            st = os.fstat(fd)
            require(stat.S_ISREG(st.st_mode) and st.st_size == SECTOR and st.st_nlink == 1)
            data = read_at(fd,0,SECTOR)
            checked(api,data)
            return data
        finally:
            os.close(fd)
    except Exception:
        raise ValueError('Missing or invalid R76S.CFG') from None


def apply(fd, api, slot, data):
    """Called after successful raw and post-GPT readbacks with the same exclusive fd."""
    mode = checked(api,data)
    blank = template(api)
    offset = locate(fd,blank)
    require(offset == expected(slot))
    if mode == 'none':
        return False
    # Only an independently re-derived data cluster on the *OS* FAT is writable.
    try:
        require(read_at(fd,offset,SECTOR) == blank)
        require(os.pwrite(fd,data,offset) == SECTOR)
        os.fsync(fd)
        fcntl.ioctl(fd,0x1261,0)  # BLKFLSBUF
        require(read_at(fd,offset,SECTOR) == data)
        return True
    except Exception:
        raise ValueError('R76S.CFG write or readback failed') from None


def clear_card(path, api, data):
    """Best effort, only an in-place replacement of the unchanged mounted file."""
    try:
        blank = template(api)
        if checked(api,data) == 'none':
            return True
        fd = os.open(path, os.O_RDWR|os.O_NOFOLLOW|os.O_CLOEXEC|os.O_NONBLOCK)
        try:
            st = os.fstat(fd)
            require(stat.S_ISREG(st.st_mode) and st.st_size == SECTOR and st.st_nlink == 1)
            require(read_at(fd,0,SECTOR) == data)
            require(os.pwrite(fd,blank,0) == SECTOR)
            os.fsync(fd)
        finally:
            os.close(fd)
        return read_card(path,api) == blank
    except Exception:
        return False
