/* SPDX-License-Identifier: MIT
 * MINDWIRE Phase 5 item 3: a main() for the fuzz targets without libFuzzer. Runs
 * LLVMFuzzerTestOneInput() once per file (directories: every regular file in them, sorted).
 * Used for crash reproducers with plain gcc, the llvm-cov coverage build and the MWF_STATS pass.
 *   ./fz_<target>_run FILE|DIR ...
 */
#define _GNU_SOURCE 1
#include <dirent.h>
#include <sys/stat.h>
#include "fz_common.h"

static unsigned long g_files;

static void run_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long n;
    if (f == NULL) {
        perror(path);
        exit(2);
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc((n > 0) ? (size_t)n : 1u);         /* exact size, as libFuzzer passes it */
    if (buf == NULL || (n > 0 && fread(buf, 1u, (size_t)n, f) != (size_t)n)) {
        perror(path);
        exit(2);
    }
    fclose(f);
    (void)LLVMFuzzerTestOneInput(buf, (size_t)n);
    free(buf);
    g_files++;
}

static int cmp(const struct dirent **a, const struct dirent **b)
{
    return strcmp((*a)->d_name, (*b)->d_name);
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        struct stat sb;
        if (stat(argv[i], &sb) != 0) {
            perror(argv[i]);
            return 2;
        }
        if (S_ISDIR(sb.st_mode)) {
            struct dirent **ents;
            const int n = scandir(argv[i], &ents, NULL, cmp);
            for (int k = 0; k < n; k++) {
                char p[4096];
                struct stat eb;
                snprintf(p, sizeof p, "%s/%s", argv[i], ents[k]->d_name);
                if (stat(p, &eb) == 0 && S_ISREG(eb.st_mode)) {
                    run_file(p);
                }
                free(ents[k]);
            }
            free(ents);
        } else {
            run_file(argv[i]);
        }
    }
    fprintf(stderr, "standalone: %lu inputs run, no property failed\n", g_files);
    return 0;
}
