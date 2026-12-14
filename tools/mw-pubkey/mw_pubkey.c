/* SPDX-License-Identifier: MIT
 * mw-pubkey (QNX only): ask arbiterd for its evidence public key over the
 * read-only devctl MW_QDCMD_EVID_PUBKEY (0x45) on /dev/mindwire/evidence.
 *
 *   mw-pubkey [PATH]          (default /dev/mindwire/evidence)
 *
 * Prints one line:  <64 hex digits> alg=<n> records=<n>
 * The devctl is a second channel for the key, besides /tmp/mindwire/evidence.pub;
 * the live smoke (scripts/qnx_phase3_smoke.sh) compares the two and the key in
 * arbiterd's log. The node is 0440 (uid 1004 / root): run it as root.
 * Exit 0 = key read, alg is Ed25519-over-hash, key not all zero; 1 otherwise.
 * Read-only: it never writes to the node. Owner: Track A (Phase 5 tooling).
 */
#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "mw_qnx.h"
#include "mw_qnxd.h"
#include "mw_qxwire.h"

int main(int argc, char **argv)
{
    const char *path = (argc > 1) ? argv[1] : MW_PATH_EVIDENCE;
    mw_qx_pubkey_t k;
    unsigned nz = 0u;
    int fd;
    int rc;

    if (argc > 2) {
        fprintf(stderr, "usage: mw-pubkey [PATH]\n");
        return 1;
    }
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "mw-pubkey: open %s: %s\n", path, strerror(errno));
        return 1;
    }
    memset(&k, 0, sizeof k);
    rc = devctl(fd, MW_QDCMD_EVID_PUBKEY, &k, sizeof k, NULL);
    close(fd);
    if (rc != EOK) {
        fprintf(stderr, "mw-pubkey: devctl EVID_PUBKEY on %s: %s\n", path, strerror(rc));
        return 1;
    }
    for (size_t i = 0; i < sizeof k.pk; i++) {
        printf("%02x", (unsigned)k.pk[i]);
        nz |= k.pk[i];
    }
    printf(" alg=%u records=%llu\n", (unsigned)k.alg, (unsigned long long)k.records);
    if (k.alg != MW_QX_EVSIG_ED25519_HASH || nz == 0u) {
        fprintf(stderr, "mw-pubkey: unexpected answer (alg %u, key %s)\n", (unsigned)k.alg,
                (nz == 0u) ? "all zero" : "set");
        return 1;
    }
    return 0;
}
