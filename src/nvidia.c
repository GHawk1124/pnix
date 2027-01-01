#define _GNU_SOURCE
#include <dirent.h>
#include <elf.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

/* Keep unrelated host libraries (especially libc) out of the guest loader. */
static int driver_name(const char *name) {
    static const char *const libs[] = {
#include "nvidia-libs.h"
        NULL
    };
    for (int i = 0; libs[i]; ++i) {
        size_t n = strlen(libs[i]);
        if (strncmp(name, libs[i], n)) continue;
        return !name[n] || (name[n] == '.' && !name[n+strspn(name+n, ".0123456789")]);
    }
    return 0;
}

static char *join(const char *dir, const char *name) {
    char *path;
    if (asprintf(&path, "%s/%s", dir, name) < 0) err(1, "driver path");
    return path;
}

static char *candidate(const char *dir) {
    if (!dir || *dir != '/' || strchr(dir, ':')) return NULL;
    char *path = join(dir, "libcuda.so.1");
    char *real = realpath(path, NULL);
    free(path);
    if (!real) return NULL;
    int fd = open(real, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    Elf64_Ehdr h;
    int ok = fd >= 0 && read(fd, &h, sizeof h) == sizeof h &&
             !memcmp(h.e_ident, ELFMAG, SELFMAG) && h.e_ident[EI_CLASS] == ELFCLASS64 &&
             h.e_machine == EM_X86_64 && h.e_type == ET_DYN && !strstr(real, "/stubs/");
    if (fd >= 0) close(fd);
    if (ok) return real;
    free(real);
    return NULL;
}

static char *discover(const char *override) {
    if (override) return candidate(override);
    static const char *const dirs[] = {
        "/run/opengl-driver/lib", "/usr/local/nvidia/lib64", "/usr/lib/wsl/lib",
        "/usr/lib/x86_64-linux-gnu", "/usr/lib64", "/usr/lib", "/lib64",
        "/lib/x86_64-linux-gnu", NULL
    };
    for (int i = 0; dirs[i]; ++i) {
        char *file = candidate(dirs[i]);
        if (file) return file;
    }
    char *paths = strdup(getenv("LD_LIBRARY_PATH") ?: "");
    if (!paths) err(1, "LD_LIBRARY_PATH");
    for (char *d; (d = strsep(&paths, ":"));) {
        char *file = candidate(d);
        if (file) return file;
    }
    return NULL;
}

/* Only immutable host store paths disappear behind the private /nix.
   Publish one file per resolved name, even with simultaneous job starts. */
static int expose(const char *src, const char *dst) {
    struct stat st;
    if (stat(src, &st) || !S_ISREG(st.st_mode)) return -1;
    if (strncmp(src, "/nix/store/", 11))
        return symlink(src, dst) && errno != EEXIST ? -1 : 0;
    int in = open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0) return -1;
    char *tmp;
    if (asprintf(&tmp, "%s.XXXXXX", dst) < 0) err(1, "driver temp path");
    int out = mkstemp(tmp);
    if (out < 0) { close(in); return -1; }
    char buf[65536];
    off_t copied = 0;
    ssize_t n;
    for (;;) {
        n = read(in, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        for (ssize_t pos = 0; pos < n;) {
            ssize_t w = write(out, buf + pos, n - pos);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) goto done;
            pos += w;
        }
        copied += n;
    }
done:
    close(in);
    int ok = !fsync(out) && !close(out) && !n && copied == st.st_size && !rename(tmp, dst);
    if (!ok) unlink(tmp);
    free(tmp);
    return ok ? 0 : -1;
}

static int stage(const char *file, const char *cache) {
    if (mkdir(cache, 0700) && errno != EEXIST) return -1;
    /* Multiple ranks can start at the same time on a shared home. Serialize
       cold copies where locking is available. Rename is atomic either way. */
    int lock = open(cache, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    if (lock < 0) return -1;
    (void)flock(lock, LOCK_EX);
    const char *version = strrchr(file, '/') + 1;
    char *dir = strndup(file, version - file - 1);
    if (!dir) err(1, "driver directory");
    DIR *stream = opendir(dir);
    if (!stream) { close(lock); return -1; }
    struct dirent *e;
    int status = -1;
    while ((e = readdir(stream))) {
        if (!driver_name(e->d_name)) continue;
        char *alias = join(cache, e->d_name);
        if (!access(alias, R_OK)) continue;
        char *real = realpath(join(dir, e->d_name), NULL);
        if (!real) continue;
        const char *name = strrchr(real, '/') + 1;
        if (!driver_name(name)) continue;
        char *target = join(cache, name);
        if (access(target, R_OK) && expose(real, target)) goto done;
        if (strcmp(name, e->d_name) && symlink(name, alias) && errno != EEXIST)
            goto done;
    }
    /* The original SONAME link can live outside the resolved directory. */
    char *soname = join(cache, "libcuda.so.1");
    if (access(soname, R_OK) && driver_name(version) &&
        symlink(version, soname) && errno != EEXIST) goto done;
    status = access(soname, R_OK);
done:
    closedir(stream);
    close(lock);
    return status;
}

void setup_nvidia(const char *base, int argc, char **argv) {
    const char *policy = getenv("PNIX_NVIDIA") ?: "auto";
    const char *dir = getenv("PNIX_NVIDIA_LIB_DIR");
    if (!strcmp(policy, "off")) return;
    int required = !strcmp(policy, "on") || dir;
    if (strcmp(policy, "auto") && strcmp(policy, "on"))
        errx(2, "PNIX_NVIDIA must be auto, on or off");
    if (!required) {
        int launch = !strcmp(argv[0], "nix-shell");
        for (int i = 1; i < argc && !launch; ++i)
            launch = !strcmp(argv[i], "shell") || !strcmp(argv[i], "run") ||
                     !strcmp(argv[i], "develop");
        if (!launch || (access("/dev/nvidiactl", F_OK) && access("/dev/dxg", F_OK))) return;
    }
    char *file = discover(dir);
    if (!file) {
        if (required) errx(1, "no usable NVIDIA libcuda.so.1 found");
        if (getenv("PNIX_DEBUG")) warnx("NVIDIA device present but driver not found");
        return;
    }
    unsigned char hash[32];
    char hex[65];
    crypto_hash_sha256(hash, (unsigned char *)file, strlen(file));
    sodium_bin2hex(hex, sizeof hex, hash, sizeof hash);
    char *cache = join(base, "nvidia");
    int ready = !mkdir(cache, 0700) || errno == EEXIST;
    cache = join(cache, hex);
    if (strpbrk(cache, ":;$")) {
        if (required) errx(1, "unsupported loader path %s", cache);
        warnx("skipping NVIDIA passthrough for unsupported loader path %s", cache);
        return;
    }
    if (!ready || stage(file, cache)) {
        if (required) err(1, "stage NVIDIA driver from %s", file);
        warn("skipping NVIDIA driver from %s", file);
        return;
    }
    char *old = getenv("LD_LIBRARY_PATH"), *value = cache;
    if (old && !strncmp(old, cache, strlen(cache)) &&
        (!old[strlen(cache)] || old[strlen(cache)] == ':')) return;
    if (old && *old && asprintf(&value, "%s:%s", cache, old) < 0) err(1, "driver path");
    if (setenv("LD_LIBRARY_PATH", value, 1)) err(1, "LD_LIBRARY_PATH");
    if (getenv("PNIX_DEBUG")) fprintf(stderr, "pnix NVIDIA %s -> %s\n", file, cache);
}
