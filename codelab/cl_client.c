/* SPDX-License-Identifier: MIT
 * Standalone QNX 8.0 codelab client for testing:
 *   --actuate <val>            send CL_DCMD_ACTUATE to /dev/codelab/actuator
 *   --read                     map SHM_ANON handle PROT_READ and read 3 ticks
 *   --try-write                attempt PROT_READ|PROT_WRITE on an O_RDONLY handle
 *   --hold-unmapped            mint a handle and wait for SIGUSR1 before mapping
 *   --steal <hex> <creator>    attempt mmap_handle_pid() on another PID's handle
 *   --test-revoke              map PROT_READ, close feed fd (triggers shm_revoke),
 *                              then read the revoked page and report the fault signal
 *   --hold                     map PROT_READ and sleep (target for SIGKILL test)
 */
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>

#include "proto.h"

static sigjmp_buf g_fault_jmp;
static volatile sig_atomic_t g_fault_sig = 0;
static volatile sig_atomic_t g_usr1 = 0;

static const char *errname(int e)
{
    switch (e) {
    case 0:       return "EOK";
    case EPERM:   return "EPERM";
    case ENOENT:  return "ENOENT";
    case ESRCH:   return "ESRCH";
    case EACCES:  return "EACCES";
    case EBUSY:   return "EBUSY";
    case EINVAL:  return "EINVAL";
    default:      return "other";
    }
}

static const char *signame(int s)
{
    switch (s) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS:  return "SIGBUS";
    default:      return "SIG?";
    }
}

static void on_fault(int sig)
{
    g_fault_sig = sig;
    siglongjmp(g_fault_jmp, 1);
}

static void on_usr1(int sig)
{
    (void)sig;
    g_usr1 = 1;
}

static int get_grant(int *fd_out, cl_shm_grant_t *g_out)
{
    int fd = open(CL_PATH_FEED, O_RDONLY);
    if (fd < 0) {
        int e = errno;
        printf("open(%s): DENIED errno=%s(%d)\n", CL_PATH_FEED, errname(e), e);
        return -1;
    }
    memset(g_out, 0, sizeof *g_out);
    int rc = devctl(fd, CL_DCMD_GRANT_SHM, g_out, sizeof *g_out, NULL);
    if (rc != EOK) {
        printf("devctl(CL_DCMD_GRANT_SHM): DENIED errno=%s(%d)\n", errname(rc), rc);
        close(fd);
        return -1;
    }
    *fd_out = fd;
    return 0;
}

static int cmd_actuate(int32_t value)
{
    cl_cmd_t cmd;
    int fd = open(CL_PATH_ACTUATOR, O_WRONLY);
    if (fd < 0) {
        int e = errno;
        printf("actuate(uid=%d): open(%s) DENIED errno=%s(%d)\n",
               (int)geteuid(), CL_PATH_ACTUATOR, errname(e), e);
        return 1;
    }
    cmd.value = value;
    cmd.seq = 1u;
    int rc = devctl(fd, CL_DCMD_ACTUATE, &cmd, sizeof cmd, NULL);
    close(fd);
    if (rc != EOK) {
        printf("actuate(uid=%d): devctl DENIED errno=%s(%d)\n",
               (int)geteuid(), errname(rc), rc);
        return 1;
    }
    printf("actuate(uid=%d): ACCEPTED value=%d\n", (int)geteuid(), value);
    return 0;
}

static int cmd_read(void)
{
    int fd = -1;
    cl_shm_grant_t g;
    if (get_grant(&fd, &g) != 0) {
        return 1;
    }
    void *m = mmap_handle_pid(NULL, g.size, PROT_READ, MAP_SHARED,
                              (shm_handle_t)g.handle, (pid_t)g.creator_pid, 0);
    if (m == MAP_FAILED) {
        int e = errno;
        printf("mmap_handle_pid(PROT_READ): FAILED errno=%s(%d)\n", errname(e), e);
        close(fd);
        return 1;
    }
    printf("read(pid=%d uid=%d): mapped handle=0x%llx creator=%u size=%u PROT_READ\n",
           (int)getpid(), (int)geteuid(), (unsigned long long)g.handle, g.creator_pid, g.size);
    for (int i = 0; i < 3; i++) {
        cl_state_payload_t st;
        if (cl_seq_read((const cl_shm_state_t *)m, &st)) {
            printf("  sample %d: tick=%u last_cmd=%d last_cmd_uid=%u\n",
                   i + 1, st.tick, st.last_cmd, st.last_cmd_uid);
        }
        (void)usleep(60000);
    }
    (void)munmap(m, g.size);
    close(fd);
    return 0;
}

static int cmd_try_write(void)
{
    int fd = -1;
    cl_shm_grant_t g;
    if (get_grant(&fd, &g) != 0) {
        return 1;
    }
    void *m = mmap_handle_pid(NULL, g.size, PROT_READ | PROT_WRITE, MAP_SHARED,
                              (shm_handle_t)g.handle, (pid_t)g.creator_pid, 0);
    if (m == MAP_FAILED) {
        int e = errno;
        printf("try-write(pid=%d uid=%d): mmap_handle_pid(PROT_READ|PROT_WRITE) DENIED errno=%s(%d)\n",
               (int)getpid(), (int)geteuid(), errname(e), e);
        close(fd);
        return 0;
    }
    printf("try-write: UNEXPECTEDLY ALLOWED\n");
    (void)munmap(m, g.size);
    close(fd);
    return 1;
}

static int cmd_hold_unmapped(void)
{
    int fd = -1;
    cl_shm_grant_t g;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_usr1;
    sigaction(SIGUSR1, &sa, NULL);

    if (get_grant(&fd, &g) != 0) {
        return 1;
    }
    printf("HOLD_UNMAPPED pid=%d uid=%d creator=%u handle=0x%llx size=%u\n",
           (int)getpid(), (int)geteuid(), g.creator_pid, (unsigned long long)g.handle, g.size);
    fflush(stdout);

    while (!g_usr1) {
        (void)pause();
    }
    void *m = mmap_handle_pid(NULL, g.size, PROT_READ, MAP_SHARED,
                              (shm_handle_t)g.handle, (pid_t)g.creator_pid, 0);
    if (m == MAP_FAILED) {
        int e = errno;
        printf("OWNER_MAP pid=%d FAILED errno=%s(%d)\n", (int)getpid(), errname(e), e);
        close(fd);
        return 1;
    }
    cl_state_payload_t st;
    if (cl_seq_read((const cl_shm_state_t *)m, &st)) {
        printf("OWNER_MAP pid=%d OK tick=%u last_cmd=%d\n", (int)getpid(), st.tick, st.last_cmd);
    }
    fflush(stdout);
    (void)munmap(m, g.size);
    close(fd);
    return 0;
}

static int cmd_steal(uint64_t handle, pid_t creator)
{
    void *m = mmap_handle_pid(NULL, 4096u, PROT_READ, MAP_SHARED,
                              (shm_handle_t)handle, creator, 0);
    if (m == MAP_FAILED) {
        int e = errno;
        printf("steal(pid=%d uid=%d handle=0x%llx creator=%d): DENIED errno=%s(%d)\n",
               (int)getpid(), (int)geteuid(), (unsigned long long)handle, (int)creator,
               errname(e), e);
        return 0;
    }
    printf("steal: UNEXPECTEDLY ALLOWED\n");
    (void)munmap(m, 4096u);
    return 1;
}

static int cmd_test_revoke(void)
{
    int fd = -1;
    cl_shm_grant_t g;
    struct sigaction sa;
    cl_state_payload_t st;

    if (get_grant(&fd, &g) != 0) {
        return 1;
    }
    void *m = mmap_handle_pid(NULL, g.size, PROT_READ, MAP_SHARED,
                              (shm_handle_t)g.handle, (pid_t)g.creator_pid, 0);
    if (m == MAP_FAILED) {
        int e = errno;
        printf("test-revoke: mmap_handle_pid FAILED errno=%s(%d)\n", errname(e), e);
        close(fd);
        return 1;
    }
    if (cl_seq_read((const cl_shm_state_t *)m, &st)) {
        printf("test-revoke(pid=%d): before close -> read OK tick=%u last_cmd=%d\n",
               (int)getpid(), st.tick, st.last_cmd);
    }

    /* Closing feed fd invokes cl_server's io_close_ocb -> shm_revoke(shm_fd, pid). */
    close(fd);
    printf("test-revoke(pid=%d): closed %s (server called shm_revoke)\n",
           (int)getpid(), CL_PATH_FEED);
    fflush(stdout);

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_fault;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);

    if (sigsetjmp(g_fault_jmp, 1) == 0) {
        volatile const uint32_t *vp = (volatile const uint32_t *)m;
        uint32_t v = *vp;
        printf("test-revoke(pid=%d): UNEXPECTEDLY read 0x%x after revoke\n", (int)getpid(), v);
        (void)munmap(m, g.size);
        return 1;
    }
    printf("test-revoke(pid=%d): read after revoke FAULTED with %s(%d)\n",
           (int)getpid(), signame(g_fault_sig), (int)g_fault_sig);
    (void)munmap(m, g.size);
    return 0;
}

static int cmd_hold(void)
{
    int fd = -1;
    cl_shm_grant_t g;
    cl_state_payload_t st;

    if (get_grant(&fd, &g) != 0) {
        return 1;
    }
    void *m = mmap_handle_pid(NULL, g.size, PROT_READ, MAP_SHARED,
                              (shm_handle_t)g.handle, (pid_t)g.creator_pid, 0);
    if (m == MAP_FAILED) {
        int e = errno;
        printf("hold: mmap_handle_pid FAILED errno=%s(%d)\n", errname(e), e);
        close(fd);
        return 1;
    }
    if (cl_seq_read((const cl_shm_state_t *)m, &st)) {
        printf("HOLD_MAPPED pid=%d uid=%d tick=%u\n", (int)getpid(), (int)geteuid(), st.tick);
        fflush(stdout);
    }
    for (;;) {
        (void)sleep(60);
    }
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc == 3 && strcmp(argv[1], "--actuate") == 0) {
        return cmd_actuate((int32_t)strtol(argv[2], NULL, 0));
    }
    if (argc == 2 && strcmp(argv[1], "--read") == 0) {
        return cmd_read();
    }
    if (argc == 2 && strcmp(argv[1], "--try-write") == 0) {
        return cmd_try_write();
    }
    if (argc == 2 && strcmp(argv[1], "--hold-unmapped") == 0) {
        return cmd_hold_unmapped();
    }
    if (argc == 4 && strcmp(argv[1], "--steal") == 0) {
        return cmd_steal(strtoull(argv[2], NULL, 0), (pid_t)strtol(argv[3], NULL, 0));
    }
    if (argc == 2 && strcmp(argv[1], "--test-revoke") == 0) {
        return cmd_test_revoke();
    }
    if (argc == 2 && strcmp(argv[1], "--hold") == 0) {
        return cmd_hold();
    }
    fprintf(stderr,
            "usage: cl_client --actuate VAL | --read | --try-write | "
            "--hold-unmapped | --steal HEX CREATOR | --test-revoke | --hold\n");
    return 2;
}
