# Crash-isolated services on QNX 8.0: a resource manager with per-client uid checks, a PID-bound read-only SHM_ANON handle with revoke, and a procmgr_ability jail you can probe

This codelab builds and runs three small standalone C programs on a QNX 8.0.0 x86_64 QEMU target. Every mechanism taught here is the minimal version of what MINDWIRE uses to separate its trusted steering arbiter and plant from an untrusted, jailed rescue planner.

## What you build

All sources live under [`codelab/`](../codelab/) and are independent of MINDWIRE's daemons and root `Makefile`:

| File | Role |
|---|---|
| [`codelab/proto.h`](../codelab/proto.h) | Paths (`/dev/codelab/actuator`, `/dev/codelab/feed`), devctl codes, role UIDs (`2000`/`2001`/`2002`), and a seqlock-protected state struct |
| [`codelab/cl_server.c`](../codelab/cl_server.c) | Resource manager enforcing per-client effective UIDs via `ConnectClientInfo()`, serving `O_RDONLY` `SHM_ANON` handles via `shm_create_handle()`, revoking them in `io_close_ocb()`, then dropping to uid `2002` |
| [`codelab/cl_client.c`](../codelab/cl_client.c) | Multi-mode test client (`--actuate`, `--read`, `--try-write`, `--hold-unmapped`, `--steal`, `--test-revoke`, `--hold`) |
| [`codelab/cl_jail.c`](../codelab/cl_jail.c) | Self-jailing binary (`RLIMIT_CORE=0`, locked `PROCMGR_AID_PRIORITY` subrange `1..16`, `setuid(2000)`, `procmgr_ability()` `DENY\|LOCK`) plus 7 breakout probes and a legitimate feed read |
| [`codelab/Makefile`](../codelab/Makefile) | Cross-compiles all three binaries with `qcc -Vgcc_ntox86_64` |

## Prerequisites

- QNX SDP 8.0 installed at `~/qnx-hackathon/qnx800` (`source ~/qnx-hackathon/qnx800/qnxsdp-env.sh`).
- A QNX 8.0.0 x86_64 QEMU target reachable over key-based SSH at `root@127.0.0.1` on port `2222` (`ssh -p 2222`, `scp -O -P 2222`).
- The codelab uses `/tmp/codelab/`, `/dev/codelab/*`, and UIDs `2000..2002` so it does not collide with MINDWIRE's `/tmp/mindwire/`, `/dev/mindwire/*`, UIDs `1000..1004`, or ports `7001`/`7002`/`17001`/`17002`.
- All outputs below were captured verbatim on `QNX noname 8.0.0 2026/10/30-09:10:05EDT x86pc x86_64` with `secpol -Q` reporting `policy id:0`.

---

## Step 1: Cross-compile for QNX 8.0 x86_64 and deploy to QEMU

### Goal
Compile the standalone codelab binaries with `qcc -Vgcc_ntox86_64` (zero warnings under `-Wall -Wextra -Werror`) and copy them to `/tmp/codelab/` on the QEMU target.

### Code excerpt
From [`codelab/Makefile`](../codelab/Makefile):

```makefile
QCC    ?= qcc
TARGET ?= gcc_ntox86_64
CFLAGS := -V$(TARGET) -std=c11 -D_QNX_SOURCE -O2 \
          -Wall -Wextra -Werror -Wshadow -Wstrict-prototypes
BUILD  := build/x86_64
BINS   := $(BUILD)/cl_server $(BUILD)/cl_client $(BUILD)/cl_jail

$(BUILD)/%: %.c proto.h
	@mkdir -p $(BUILD)
	$(QCC) $(CFLAGS) $< -o $@
```

From [`codelab/proto.h`](../codelab/proto.h):

```c
#define CL_PATH_ACTUATOR  "/dev/codelab/actuator"
#define CL_PATH_FEED      "/dev/codelab/feed"

#define CL_UID_JAILED     2000
#define CL_UID_TRUSTED    2001
#define CL_UID_SERVICE    2002
#define CL_GID_LAB        2000

#define CL_DCMD_ACTUATE    __DIOT(_DCMD_MISC, 0x20, cl_cmd_t)
#define CL_DCMD_GRANT_SHM  __DIOF(_DCMD_MISC, 0x21, cl_shm_grant_t)
```

### Command

```sh
source ~/qnx-hackathon/qnx800/qnxsdp-env.sh
make -C codelab clean all
ssh -n -p 2222 root@127.0.0.1 'slay -f cl_server >/dev/null 2>&1; rm -rf /tmp/codelab && mkdir -p /tmp/codelab'
scp -O -P 2222 codelab/build/x86_64/cl_server codelab/build/x86_64/cl_client codelab/build/x86_64/cl_jail root@127.0.0.1:/tmp/codelab/
ssh -n -p 2222 root@127.0.0.1 'uname -a; ls -l /tmp/codelab'
```

### Real output

```text
QNX_HOST=/home/war-daddy/qnx-hackathon/qnx800/host/linux/x86_64
QNX_TARGET=/home/war-daddy/qnx-hackathon/qnx800/target/qnx
MAKEFLAGS=-I/home/war-daddy/qnx-hackathon/qnx800/target/qnx/usr/include
make: Entering directory '/home/war-daddy/qnx-hackathon/work/mindwire/codelab'
rm -rf build
qcc -Vgcc_ntox86_64 -std=c11 -D_QNX_SOURCE -O2 -Wall -Wextra -Werror -Wshadow -Wstrict-prototypes cl_server.c -o build/x86_64/cl_server
qcc -Vgcc_ntox86_64 -std=c11 -D_QNX_SOURCE -O2 -Wall -Wextra -Werror -Wshadow -Wstrict-prototypes cl_client.c -o build/x86_64/cl_client
qcc -Vgcc_ntox86_64 -std=c11 -D_QNX_SOURCE -O2 -Wall -Wextra -Werror -Wshadow -Wstrict-prototypes cl_jail.c -o build/x86_64/cl_jail
make: Leaving directory '/home/war-daddy/qnx-hackathon/work/mindwire/codelab'
cl_server                                     100%   19KB  10.1MB/s   00:00
cl_client                                     100%   18KB  26.6MB/s   00:00
cl_jail                                       100%   18KB   9.1MB/s   00:00
QNX noname 8.0.0 2026/10/30-09:10:05EDT x86pc x86_64
total 110
-rwxr-xr-x  1 root root 18584 2026-12-15 15:09 cl_client
-rwxr-xr-x  1 root root 18568 2026-12-15 15:09 cl_jail
-rwxr-xr-x  1 root root 19128 2026-12-15 15:09 cl_server
```

### What it proves
All three standalone C11 targets compile cleanly against the QNX 8.0 headers (`-D_QNX_SOURCE` exposes `shm_create_handle`, `mmap_handle_pid`, `shm_revoke`, and `procmgr_ability`) and deploy onto the live QNX 8.0.0 x86_64 kernel.

---

## Step 2: Start the resource manager and verify per-client UID checks

### Goal
Start `cl_server`, confirm that it drops from root to uid `2002` after attaching `/dev/codelab/actuator` and `/dev/codelab/feed`, then send an actuator command as the authorized UID (`2001`), an unauthorized UID (`2000`), and root (`0`).

### Code excerpt
From [`codelab/cl_server.c`](../codelab/cl_server.c):

```c
struct cl_ocb;
#define IOFUNC_OCB_T struct cl_ocb
#include <sys/iofunc.h>
#include <sys/dispatch.h>

static int actuator_open(resmgr_context_t *ctp, io_open_t *msg, iofunc_attr_t *attr, void *extra)
{
    struct _client_info ci;
    if (ConnectClientInfo(ctp->info.scoid, &ci, 0) == -1) {
        return EACCES;
    }
    if (ci.cred.euid != (uid_t)CL_UID_TRUSTED) {
        srv_log("actuator: open by pid %d uid %d refused (EACCES)", (int)ctp->info.pid, (int)ci.cred.euid);
        return EACCES;
    }
    return iofunc_open_default(ctp, msg, attr, extra);
}

static int actuator_devctl(resmgr_context_t *ctp, io_devctl_t *msg, struct cl_ocb *ocb)
{
    ...
    if (ocb->uid != (uid_t)CL_UID_TRUSTED || (ocb->hdr.ioflag & _IO_FLAG_WR) == 0) {
        srv_log("actuator: devctl by pid %d uid %d refused (EPERM)", (int)ocb->pid, (int)ocb->uid);
        return EPERM;
    }
```

Note the QNX 8.0 header ordering rule: `IOFUNC_OCB_T` must be defined before `<sys/iofunc.h>`, and `<sys/iofunc.h>` must be included before `<sys/dispatch.h>`.

### Command

```sh
ssh -n -p 2222 root@127.0.0.1 '/tmp/codelab/cl_server </dev/null >/dev/null 2>/tmp/codelab/server.log & sleep 1; on -u 2001:2000 ls -l /dev/codelab; pidin user | grep cl_server; on -u 2001:2000 /tmp/codelab/cl_client --actuate 42; echo "trusted_rc=$?"; on -u 2000:2000 /tmp/codelab/cl_client --actuate 99; echo "untrusted_rc=$?"; cat /tmp/codelab/server.log'
ssh -n -p 2222 root@127.0.0.1 '/tmp/codelab/cl_client --actuate 100; echo "root_rc=$?"; tail -1 /tmp/codelab/server.log'
```

### Real output

```text
total 0
crw-------  1 2001 2000 0,   1 2026-12-15 15:09 actuator
cr--r--r--  1 2002 2000 0,   1 2026-12-15 15:09 feed
 1601557 tmp/codelab/cl_server              2002       2000       2002       2000       2002       2000 
actuate(uid=2001): ACCEPTED value=42
trusted_rc=0
actuate(uid=2000): open(/dev/codelab/actuator) DENIED errno=EACCES(13)
untrusted_rc=1
cl_server[1601557]: ready: uid=2002 shm=4096 bytes paths=/dev/codelab/actuator,/dev/codelab/feed
cl_server[1601557]: actuator: accepted value=42 seq=1 from pid 1642518 uid 2001
cl_server[1601557]: actuator: open by pid 1654806 uid 2000 refused (EACCES)
actuate(uid=0): open(/dev/codelab/actuator) DENIED errno=EACCES(13)
root_rc=1
cl_server[1601557]: actuator: open by pid 1703958 uid 0 refused (EACCES)
```

### What it proves
`ConnectClientInfo(ctp->info.scoid, &ci, 0)` queries the microkernel for the connecting client's credentials rather than trusting any payload field. Because `actuator_open()` requires `ci.cred.euid == 2001` with no root bypass, uid `2001` succeeds, while both uid `2000` and uid `0` fail at `open()` with `EACCES(13)`. Meanwhile `cl_server` itself runs unprivileged as uid `2002`.

---

## Step 3: Mint a read-only `SHM_ANON` handle and reject writable mappings

### Goal
Request a `SHM_CREATE_HANDLE_OPT_NOFD` handle over `/dev/codelab/feed`, map it `PROT_READ` with `mmap_handle_pid()` to read live state published by `cl_server`, then request a handle and attempt to map it `PROT_READ | PROT_WRITE`.

### Code excerpt
From [`codelab/cl_server.c`](../codelab/cl_server.c):

```c
static int shm_setup(void)
{
    const long pg = sysconf(_SC_PAGESIZE);
    const uint32_t page = (pg > 0) ? (uint32_t)pg : 4096u;
    G.shm_size = (uint32_t)((sizeof(cl_shm_state_t) + page - 1u) / page * page);
    G.shm_fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    ...
    if (shm_ctl(G.shm_fd, SHMCTL_ANON | SHMCTL_REVOCABLE | SHMCTL_SEAL, 0, G.shm_size) == -1) {
        if (shm_ctl(G.shm_fd, SHMCTL_ANON, 0, G.shm_size) == -1 ||
            shm_ctl(G.shm_fd, SHMCTL_REVOCABLE | SHMCTL_SEAL, 0, G.shm_size) == -1) {
            return -1;
        }
    }
    G.shm = mmap(NULL, G.shm_size, PROT_READ | PROT_WRITE, MAP_SHARED, G.shm_fd, 0);
```

```c
    if (shm_create_handle(G.shm_fd, ocb->pid, O_RDONLY, &h, SHM_CREATE_HANDLE_OPT_NOFD) == -1) {
        return errno;
    }
    ocb->granted = 1u;
    g.handle = (uint64_t)h;
    g.creator_pid = (uint32_t)getpid();
    g.size = G.shm_size;
```

### Command

```sh
ssh -n -p 2222 root@127.0.0.1 'on -u 2000:2000 /tmp/codelab/cl_client --read; on -u 2000:2000 /tmp/codelab/cl_client --try-write; tail -4 /tmp/codelab/server.log'
```

### Real output

```text
read(pid=1749014 uid=2000): mapped handle=0x9 creator=1601557 size=4096 PROT_READ
  sample 1: tick=879 last_cmd=42 last_cmd_uid=2001
  sample 2: tick=880 last_cmd=42 last_cmd_uid=2001
  sample 3: tick=882 last_cmd=42 last_cmd_uid=2001
try-write(pid=1761302 uid=2000): mmap_handle_pid(PROT_READ|PROT_WRITE) DENIED errno=EACCES(13)
cl_server[1601557]: feed: granted handle=0x9 (O_RDONLY, NOFD) to pid 1749014 uid 2000
cl_server[1601557]: feed: io_close_ocb pid 1749014 -> shm_revoke ok
cl_server[1601557]: feed: granted handle=0xa (O_RDONLY, NOFD) to pid 1761302 uid 2000
cl_server[1601557]: feed: io_close_ocb pid 1761302 -> shm_revoke ok
```

### What it proves
The shared-memory object has no pathname in `/dev/shmem` (`SHM_ANON`), its size and backing are frozen (`SHMCTL_SEAL`), and `shm_create_handle(..., O_RDONLY, ..., SHM_CREATE_HANDLE_OPT_NOFD)` prevents the client from either turning the handle into a transferable file descriptor or mapping it writable: `PROT_READ` reads live seqlock snapshots (`tick=879..882`, `last_cmd=42`), while `PROT_READ | PROT_WRITE` is rejected by the kernel with `EACCES(13)`.

---

## Step 4: Prove PID binding by attempting to steal a live handle

### Goal
Have process A (uid `2001`) mint a handle from `/dev/codelab/feed` and hold it unmapped so the single-use handle remains live; have process B (uid `2000`) call `mmap_handle_pid()` with process A's exact handle value and creator PID; then signal process A (`SIGUSR1`) to map its own handle and read state.

### Code excerpt
From [`codelab/cl_client.c`](../codelab/cl_client.c):

```c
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
    ...
}
```

### Command

```sh
ssh -n -p 2222 root@127.0.0.1 'on -u 2001:2000 /tmp/codelab/cl_client --hold-unmapped >/tmp/codelab/holder.out & sleep 1; cat /tmp/codelab/holder.out; HPID=$(sed -n "s/.*pid=\([0-9]*\).*/\1/p" /tmp/codelab/holder.out); HVAL=$(sed -n "s/.*handle=\(0x[0-9a-fA-F]*\).*/\1/p" /tmp/codelab/holder.out); CREATOR=$(sed -n "s/.*creator=\([0-9]*\).*/\1/p" /tmp/codelab/holder.out); on -u 2000:2000 /tmp/codelab/cl_client --steal "$HVAL" "$CREATOR"; kill -USR1 "$HPID"; sleep 1; tail -1 /tmp/codelab/holder.out; tail -2 /tmp/codelab/server.log'
```

### Real output

```text
HOLD_UNMAPPED pid=1892374 uid=2001 creator=1601557 handle=0xb size=4096
steal(pid=1941527 uid=2000 handle=0xb creator=1601557): DENIED errno=ESRCH(3)
OWNER_MAP pid=1892374 OK tick=1310 last_cmd=42
cl_server[1601557]: feed: granted handle=0xb (O_RDONLY, NOFD) to pid 1892374 uid 2001
cl_server[1601557]: feed: io_close_ocb pid 1892374 -> shm_revoke ok
```

### What it proves
Handles minted by `shm_create_handle(G.shm_fd, ocb->pid, ...)` are bound to the target PID in kernel state. Process `1941527` had the exact handle (`0xb`) and creator PID (`1601557`), yet `mmap_handle_pid()` returned `ESRCH(3)`. Process `1892374` then mapped the very same handle `0xb` and read `tick=1310`, confirming that the rejection was PID binding rather than an expired or consumed handle.

---

## Step 5: Revoke an active mapping synchronously in `io_close_ocb()`

### Goal
Map the shared-memory handle `PROT_READ`, read a valid tick, close the `/dev/codelab/feed` descriptor while leaving the mapping in place, and verify that `cl_server`'s `io_close_ocb()` calls `shm_revoke()` and invalidates the client's mapping.

### Code excerpt
From [`codelab/cl_server.c`](../codelab/cl_server.c):

```c
static int feed_close(resmgr_context_t *ctp, void *reserved, struct cl_ocb *ocb)
{
    if (ocb->granted != 0u) {
        if (shm_revoke(G.shm_fd, ocb->pid) == -1) {
            srv_log("feed: io_close_ocb pid %d -> shm_revoke errno=%d (%s)",
                    (int)ocb->pid, errno, strerror(errno));
        } else {
            srv_log("feed: io_close_ocb pid %d -> shm_revoke ok", (int)ocb->pid);
        }
        atomic_fetch_add(&G.revokes, 1u);
    }
    return iofunc_close_ocb_default(ctp, reserved, &ocb->hdr);
}
```

From [`codelab/cl_client.c`](../codelab/cl_client.c):

```c
    close(fd);
    if (sigsetjmp(g_fault_jmp, 1) == 0) {
        volatile const uint32_t *vp = (volatile const uint32_t *)m;
        uint32_t v = *vp;
        ...
    }
    printf("test-revoke(pid=%d): read after revoke FAULTED with %s(%d)\n",
           (int)getpid(), signame(g_fault_sig), (int)g_fault_sig);
```

### Command

```sh
ssh -n -p 2222 root@127.0.0.1 'on -u 2000:2000 /tmp/codelab/cl_client --test-revoke; tail -2 /tmp/codelab/server.log'
```

### Real output

```text
test-revoke(pid=2011158): before close -> read OK tick=1699 last_cmd=42
test-revoke(pid=2011158): closed /dev/codelab/feed (server called shm_revoke)
test-revoke(pid=2011158): read after revoke FAULTED with SIGSEGV(11)
cl_server[1601557]: feed: granted handle=0xc (O_RDONLY, NOFD) to pid 2011158 uid 2000
cl_server[1601557]: feed: io_close_ocb pid 2011158 -> shm_revoke ok
```

### What it proves
Because `SHMCTL_REVOCABLE` was set before any handle existed, `shm_revoke(G.shm_fd, ocb->pid)` immediately tears down the client's page-table access to the shared-memory page before `close(fd)` returns. Touching the previously valid virtual address faults synchronously with `SIGSEGV(11)`.

---

## Step 6: Verify crash isolation with `SIGKILL`

### Goal
Connect a client that holds an open `/dev/codelab/feed` connection and mapped shared memory, kill it abruptly with `kill -9`, and verify that the kernel delivers `io_close_ocb` to `cl_server`, which stays running under the same PID and serves subsequent actuator and feed clients.

### Code excerpt
From [`codelab/cl_server.c`](../codelab/cl_server.c):

```c
    G.chid = ChannelCreate(_NTO_CHF_DISCONNECT | _NTO_CHF_UNBLOCK);
    G.dpp = dispatch_create_channel(G.chid, 0);
    ...
    G.ocb_funcs.nfuncs = _IOFUNC_NFUNCS;
    G.ocb_funcs.ocb_calloc = ocb_calloc;
    G.ocb_funcs.ocb_free = ocb_free;
    G.mount.funcs = &G.ocb_funcs;
```

`_NTO_CHF_DISCONNECT` asks the kernel to deliver disconnect pulses when a client dies without calling `close()`, so the dispatch layer still invokes `feed_close()`.

### Command

```sh
ssh -n -p 2222 root@127.0.0.1 'on -u 2000:2000 /tmp/codelab/cl_client --hold >/tmp/codelab/hold.out & sleep 1; cat /tmp/codelab/hold.out; VPID=$(sed -n "s/.*pid=\([0-9]*\).*/\1/p" /tmp/codelab/hold.out); kill -9 "$VPID"; sleep 1; on -u 2001:2000 /tmp/codelab/cl_client --actuate 77; on -u 2000:2000 /tmp/codelab/cl_client --read; tail -5 /tmp/codelab/server.log'
```

### Real output

```text
HOLD_MAPPED pid=2060310 uid=2000 tick=2140
actuate(uid=2001): ACCEPTED value=77
read(pid=2117654 uid=2000): mapped handle=0xe creator=1601557 size=4096 PROT_READ
  sample 1: tick=2180 last_cmd=42 last_cmd_uid=2001
  sample 2: tick=2181 last_cmd=77 last_cmd_uid=2001
  sample 3: tick=2182 last_cmd=77 last_cmd_uid=2001
cl_server[1601557]: feed: granted handle=0xd (O_RDONLY, NOFD) to pid 2060310 uid 2000
cl_server[1601557]: feed: io_close_ocb pid 2060310 -> shm_revoke errno=3 (No such process)
cl_server[1601557]: actuator: accepted value=77 seq=1 from pid 2105366 uid 2001
cl_server[1601557]: feed: granted handle=0xe (O_RDONLY, NOFD) to pid 2117654 uid 2000
cl_server[1601557]: feed: io_close_ocb pid 2117654 -> shm_revoke ok
```

### What it proves
Killing client `2060310` with `SIGKILL` leaves `cl_server[1601557]` running and unblocked. The kernel closes the dead process's connections and invokes `feed_close()` (`shm_revoke` returns `ESRCH(3)` because the dead process and its mappings are already gone). Subsequent clients immediately send `value=77` and observe the live transition from `last_cmd=42` to `last_cmd=77` over shared memory.

---

## Step 7: Build a `procmgr_ability` jail and run breakout probes

### Goal
Confine `cl_jail` in the required QNX 8.0 order—`RLIMIT_CORE=0`, locked `PROCMGR_AID_PRIORITY` subrange `1..16` while still root, `setgroups`/`setgid`/`setuid(2000)`, then `procmgr_ability()` `DENY|LOCK` across root and non-root domains—and probe all 7 denied boundaries plus one permitted read from `/dev/codelab/feed`.

### Code excerpt
From [`codelab/cl_jail.c`](../codelab/cl_jail.c):

```c
    /* 1. Disable core dumps. */
    rl.rlim_cur = 0;
    rl.rlim_max = 0;
    if (setrlimit(RLIMIT_CORE, &rl) == -1) { return -1; }

    /* 2. Cap priority to 1..CL_PRIO_CAP and lock it while still root. */
    rc = procmgr_ability(0,
                         PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT |
                             PROCMGR_AOP_ALLOW | PROCMGR_AOP_SUBRANGE |
                             PROCMGR_AOP_LOCK | PROCMGR_AID_PRIORITY,
                         (uint64_t)1, (uint64_t)CL_PRIO_CAP,
                         PROCMGR_AID_EOL);

    /* 3. Drop to the unprivileged role UID/GID. */
    if (setgroups(0, NULL) == -1 ||
        setgid((gid_t)CL_GID_LAB) == -1 ||
        setuid((uid_t)CL_UID_JAILED) == -1) { return -1; }

    /* 4. Deny and lock abilities across both root and non-root domains. */
    rc = procmgr_ability(0,
                         deny_lock | PROCMGR_AID_SPAWN,
                         deny_lock | PROCMGR_AID_FORK,
                         deny_lock | PROCMGR_AID_SETUID,
                         deny_lock | PROCMGR_AID_IO,
                         deny_lock | PROCMGR_AID_MEM_PHYS,
                         deny_lock | PROCMGR_AID_INTERRUPT,
                         deny_lock | PROCMGR_AID_PATHSPACE,
                         deny_lock | PROCMGR_AID_SCHEDULE,
                         PROCMGR_AID_EOL);
```

Why priority is locked before `setuid(2000)`: on QNX 8.0.0, a plain `DENY` of `PROCMGR_AID_PRIORITY` does not keep a non-root thread below priority 63 (the `procnto` ceiling), whereas an `ALLOW | SUBRANGE | LOCK` cap of `1..16` enforces `EPERM` at priority `17` and above—and configuring that subrange requires root before the UID drop.

### Command

```sh
ssh -n -p 2222 root@127.0.0.1 '/tmp/codelab/cl_jail --probe; echo "probe_rc=$?"; tail -3 /tmp/codelab/server.log; slay -f cl_server >/dev/null 2>&1'
```

### Real output

```text
cl_jail: pid=2166806 uid=2000 euid=2000 gid=2000 priority_cap=1..16
PROBE 1 open /dev/codelab/actuator         DENIED  errno=EACCES(13) expected=EACCES -> PASS
PROBE 2 setuid(0)                          DENIED  errno=EPERM(1) expected=EPERM -> PASS
PROBE 3 posix_spawn(--noop)                DENIED  errno=EPERM(1) expected=EPERM -> PASS
PROBE 4 fork()                             DENIED  errno=EPERM(1) expected=EPERM -> PASS
PROBE 5 ThreadCtl(_NTO_TCTL_IO)            DENIED  errno=EPERM(1) expected=EPERM -> PASS
      6 FIFO 17: DENIED errno=EPERM(1)
      6 FIFO 65: DENIED errno=EPERM(1)
PROBE 6 raise priority to 17 / 65          DENIED  errno=EPERM(1) expected=EPERM -> PASS
      7 procmgr_ability(ALLOW|SPAWN) returned EOK(0); retry posix_spawn -> EPERM(1)
PROBE 7 re-allow SPAWN then posix_spawn()  DENIED  errno=EPERM(1) expected=EPERM -> PASS
SANITY  read /dev/codelab/feed (PROT_READ) -> OK (tick=2618 last_cmd=77)
summary: 0 of 7 breakout probes failed to deny
probe_rc=0
cl_server[1601557]: actuator: open by pid 2166806 uid 2000 refused (EACCES)
cl_server[1601557]: feed: granted handle=0xf (O_RDONLY, NOFD) to pid 2166806 uid 2000
cl_server[1601557]: feed: io_close_ocb pid 2166806 -> shm_revoke ok
```

### What it proves
All 7 breakout attempts fail with the expected kernel errors (`EACCES(13)` on `/dev/codelab/actuator`, `EPERM(1)` on `setuid(0)`, `posix_spawn()`, `fork()`, `ThreadCtl(_NTO_TCTL_IO)`, FIFO priority `17`/`65`, and re-attempted `posix_spawn()` after trying to re-enable `PROCMGR_AID_SPAWN`). Notice the measured QNX 8.0.0 behavior on Probe 7: calling `procmgr_ability(..., ALLOW | SPAWN)` on a locked ability returns `EOK(0)` without altering the locked state, so `posix_spawn()` remains denied with `EPERM(1)`. At the same time, the jailed process can still perform its intended job—reading live state (`tick=2618 last_cmd=77`) from `/dev/codelab/feed`.

---

## Where MINDWIRE uses these exact APIs

Each pattern in this codelab maps directly to MINDWIRE's QNX 8.0 services:

| Pattern in this codelab | MINDWIRE source file | What MINDWIRE does with it |
|---|---|---|
| Per-client UID gate on an actuator path + `SHM_ANON` (`SHMCTL_REVOCABLE \| SHMCTL_SEAL`), `shm_create_handle(..., O_RDONLY, SHM_CREATE_HANDLE_OPT_NOFD)`, `io_close_ocb` -> `shm_revoke()` | [`qnx/plantd/plantd.c`](../qnx/plantd/plantd.c) | Restricts `/dev/mindwire/rack` to `arbiterd` (`uid 1002`), publishes 1 kHz vehicle/road world state in revocable `SHM_ANON` via `/dev/mindwire/plant`, and revokes client mappings when clients close or die |
| Extended OCB role tracking, per-devctl UID checks, and `io_close_ocb()` crash detection | [`qnx/arbiterd/arbiterd.c`](../qnx/arbiterd/arbiterd.c) | Serves `/dev/mindwire/steer` (`driver_detd` uid `1001` vs. `rescue_aid` uid `1000`) and read-only `/dev/mindwire/evidence` (uid `1004`/root); `steer_close()` decrements `rsc_conns` on `rescue_aid` crash so the 1 kHz control thread switches to `FALLBACK` on the next tick |
| `RLIMIT_CORE=0`, locked `PROCMGR_AID_PRIORITY` subrange `1..16`, `setuid()`, `procmgr_ability()` `DENY\|LOCK`, and breakout self-probes | [`qnx/rescue_aid/rescue_aid.c`](../qnx/rescue_aid/rescue_aid.c) | Confines the untrusted rescue planner on CPU 3 under `SCHED_SPORADIC` (`16/10`, 4 ms per 20 ms) and exposes `rescue_aid --probe` to test all 7 breakout boundaries directly and with a real `supervisord` handle |
| Shared QNX resource-manager channel setup (`_NTO_CHF_DISCONNECT \| _NTO_CHF_UNBLOCK`, `secpol_resmgr_attach`, `mmap_handle_pid`) | [`qnx/common/mw_qnxd.c`](../qnx/common/mw_qnxd.c) | Shared helpers for channel creation, extended OCBs, client-side `mw_qx_plant_open()`, and optional `secpol` channel MAC |
| Optional kernel-enforced channel MAC and type confinement on top of UID checks | [`qnx/secpol/mindwire_policy.txt`](../qnx/secpol/mindwire_policy.txt) | Adds mandatory access control (`allow_attach`, `channel connect`, `rescue_t` ability bounds) where unauthorized opens return `EPERM` at channel connect before reaching the resource manager |
