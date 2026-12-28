// SPDX-License-Identifier: GPL-2.0-only
/* A bounded, local /dev/kmsg copy for first-time firmware trials.
 * Requires no journald socket, never clears the ring and never feeds a watchdog.
 * The only files created are one private directory and one file per boot.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#define MAX_RECORDS 16
#define MAX_BYTES (2U*1024*1024)
#define FLOOR_BYTES (128ULL*1024*1024)
#define LIMIT_MS (90LL*1000)
#define DIRNAME "/var/log/r76s-trials"
#define KMSG "/dev/kmsg"
#define FILENAME 42
#define MISSING "R76S omitted overwritten kernel records\n"

static int64_t now_ms(void)
{
    struct timespec ts;
    return clock_gettime(CLOCK_BOOTTIME,&ts) ? -1 : ts.tv_sec*1000LL+ts.tv_nsec/1000000;
}

static int read_small(const char *path, char *buf, size_t room)
{
    int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if (fd<0) return -1;
    ssize_t n=read(fd,buf,room);
    close(fd);
    if (n<1 || (size_t)n==room || memchr(buf,0,n)) return -1;
    buf[n]=0;
    return (int)n;
}

static bool trial_request(char *cmd)
{
    int seen=0;
    for (char *s=strtok(cmd," \n\t");s;s=strtok(NULL," \n\t")) {
        if (!strcmp(s,"--")) break;
        if (strncmp(s,"r76s.trial=",11)) continue;
        s+=11;
        if (strcmp(s,"stock") && strcmp(s,"turbo") && strcmp(s,"bsp") && strcmp(s,"open"))
            return false;
        seen++;
    }
    return seen==1;
}

static bool boot_name(char *buf, size_t n)
{
    if (n!=37 || buf[36]!='\n') return false;
    for (size_t i=0;i<36;i++) {
        if (i==8 || i==13 || i==18 || i==23) {
            if (buf[i]!='-') return false;
        } else if (!strchr("0123456789abcdef",buf[i])) return false;
    }
    memcpy(buf+36,".kmsg",6);
    return true;
}

static int write_all(int fd,const char *buf,size_t n)
{
    while (n) {
        ssize_t i=write(fd,buf,n);
        if (i<0 && errno==EINTR) continue;
        if (i<=0) return -1;
        buf+=i;
        n-=(size_t)i;
    }
    return 0;
}

static int create_log(int dfd,const char *name)
{
    struct stat st;
    struct statvfs usage;
    if (fstat(dfd,&st) || st.st_uid!=0 || !S_ISDIR(st.st_mode) || (st.st_mode&077)) return -1;
    if (fstatvfs(dfd,&usage) || !usage.f_frsize || usage.f_bavail < (FLOOR_BYTES+MAX_BYTES)/usage.f_frsize)
        return -1;
    int copy=openat(dfd,".",O_DIRECTORY|O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if (copy<0) return -1;
    DIR *dir=fdopendir(copy);
    if (!dir) { close(copy); return -1; }
    unsigned count=0;
    errno=0;
    for (struct dirent *e;(e=readdir(dir));)
        if (strcmp(e->d_name,".") && strcmp(e->d_name,"..")) count++;
    bool failed=errno || count>=MAX_RECORDS;
    closedir(dir);
    if (failed) return -1;
    int fd=openat(dfd,name,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW|O_DSYNC,0600);
    if (fd<0) return -1;
    if (fsync(dfd)) { close(fd);return -1; }
    return fd;
}

static int collect(int src,int dst,int64_t until)
{
    static char buf[131072];
    size_t total=0;
    unsigned writes=0;
    while (total<MAX_BYTES && writes<1024) {
        int64_t now=now_ms();
        if (now<0) return -1;
        if (now>=until) return 0;
        struct pollfd p={.fd=src,.events=POLLIN};
        int r=poll(&p,1,500);
        if (r<0 && errno==EINTR) continue;
        if (r<0 || (p.revents&POLLNVAL)) return -1;
        if (access("/run/r76s-trial-ok",F_OK)==0) return 0;
        if (!r) continue;
        size_t used=0;
        while (used+32768<=sizeof buf) {
            ssize_t n=read(src,buf+used,sizeof buf-used);
            if (n<0 && errno==EINTR) continue;
            if (n<0 && errno==EAGAIN) break;
            if (n<0 && errno==EPIPE) {
                memcpy(buf+used,MISSING,sizeof(MISSING)-1);
                used+=sizeof(MISSING)-1;
                continue;
            }
            if (n<=0) return -1;
            used+=(size_t)n;
        }
        if (!used) continue;
        if (used>MAX_BYTES-total) used=MAX_BYTES-total;
        if (write_all(dst,buf,used)) return -1;
        total+=used;
        writes++;
        /* Early boot is most important. Bound synchronous writes during noise. */
        const struct timespec delay={.tv_nsec=(now<15000?25L:200L)*1000000L};
        nanosleep(&delay,NULL);
    }
    return 0;
}

#ifndef R76S_RECORD_UNIT
int main(void)
{
    char cmd[4096],name[FILENAME];
    int64_t t=now_ms();
    umask(077);
    if (read_small("/proc/cmdline",cmd,sizeof cmd)<0 || !trial_request(cmd)) return 0;
    if (t<0 || t>=LIMIT_MS) return 0;
    int n=read_small("/proc/sys/kernel/random/boot_id",name,sizeof name);
    if (n<0 || !boot_name(name,(size_t)n)) return 1;
    int src=open(KMSG,O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
    if (src<0) {perror("R76S cannot read kernel ring");return 1;}
    int dfd=open(DIRNAME,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    int dst=dfd<0?-1:create_log(dfd,name);
    if (dst<0) {
        fputs("R76S trial record unavailable. Check free space, mode and limit of 16 files.\n",stderr);
        return 1;
    }
    int rc=collect(src,dst,LIMIT_MS);
    if (close(dst)) rc=-1;
    close(dfd);
    close(src);
    if (rc) fputs("R76S trial capture interrupted. Preserve the partial log.\n",stderr);
    return rc?1:0;
}
#endif
