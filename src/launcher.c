#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <err.h>
#include <fcntl.h>
#include <grp.h>
#include <sched.h>
#include <signal.h>
#include <sodium.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zstd.h>

typedef struct {
    const unsigned char *data;
    size_t packed, size;
    const char *hash;
} Payload;
#include "payload.h"

static char *base;
void artifacts(const char *base, int *argc, char ***argv);
char *walk(const char *root, const char *path, int inside, int *jumped);
void hold_signals(sigset_t *old);
int supervise(pid_t child, int building);
void setup_nvidia(const char *base, int argc, char **argv);
static char *fmt(const char *format, ...) {
    va_list args;
    char *out;
    va_start(args, format);
    if (vasprintf(&out, format, args) < 0) err(1, "format");
    va_end(args);
    return out;
}

static void put(const char *key, const char *value) {
    if (setenv(key, value, 1)) err(1, "%s", key);
}

static void mkdirs(char *path) {
    for (char *s = path+1; ; s++) {
        if (*s && *s != '/') continue;
        char c = *s;
        *s = 0;
        if (mkdir(path, 0700) && errno != EEXIST) err(1, "%s", path);
        *s = c;
        if (!c) return;
    }
}

static void unpack(int fd, const Payload *p) {
    /* Use checked writes. A shared file mapping turns a full disk into SIGBUS. */
    unsigned char *buf = malloc(p->size);
    if (!buf) err(1, "allocate runtime");
    if (ZSTD_decompress(buf, p->size, p->data, p->packed) != p->size)
        errx(1, "damaged zstd frame");
    unsigned char digest[32];
    char hex[65];
    crypto_hash_sha256(digest, buf, p->size);
    if (strcmp(sodium_bin2hex(hex, sizeof hex, digest, sizeof digest), p->hash))
        errx(1, "runtime checksum mismatch");
    for (size_t pos = 0; pos < p->size;) {
        ssize_t n = write(fd, buf+pos, p->size-pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) err(1, "write runtime");
        pos += n;
    }
    free(buf);
    if (fchmod(fd, 0500)) err(1, "finish runtime");
}

static char *pending;
static void cleanup(void) { if (pending) unlink(pending); }

static char *install(const Payload *p, const char *name) {
    char *dir = fmt("%s/runtime/%s", base, p->hash);
    char *path = fmt("%s/%s", dir, name);
    struct stat st;
    if (!lstat(path, &st) && S_ISREG(st.st_mode) && st.st_uid == getuid()
        && st.st_size == (off_t)p->size && (st.st_mode & 0700) == 0500)
        return path;
    mkdirs(dir);
    /* Delay signals briefly so an interrupted first launch leaves no debris. */
    sigset_t all, old;
    sigfillset(&all);
    sigprocmask(SIG_BLOCK, &all, &old);
    char *tmp = fmt("%s.XXXXXX", path);
    int fd = mkstemp(tmp);
    if (fd < 0) err(1, "create %s", path);
    pending = tmp;
    unpack(fd, p);
    /* Reuse trusts size and mode, so the bytes must be durable before the name. */
    if (fsync(fd) || close(fd) || rename(tmp, path)) err(1, "publish %s", path);
    pending = NULL;
    sigprocmask(SIG_SETMASK, &old, NULL);
    return path;
}

/* Add another name for an installed payload. */
static void alias(const char *path, const char *name) {
    char *dest = fmt("%.*s/%s", (int)(strrchr(path, '/')-path), path, name);
    if (link(path, dest) && errno != EEXIST) err(1, "link %s", name);
    free(dest);
}

static int succeeded(pid_t pid) {
    if (pid < 0) err(1, "fork");
    int status;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) err(1, "waitpid");
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static int write_proc(const char *path, const char *text) {
    int fd = open(path, O_WRONLY|O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = write(fd, text, strlen(text));
    close(fd);
    return n == (ssize_t)strlen(text);
}

/* Some policies allow unshare but deny the ID mapping or mounts that follow.
   Perform the same kinds of operations Nix needs, in disposable namespaces. */
static int namespaces_work(void) {
    char *uid = fmt("%u %u 1", (unsigned)getuid(), (unsigned)getuid());
    char *gid = fmt("%u %u 1", (unsigned)getgid(), (unsigned)getgid());
    if (unshare(CLONE_NEWUSER|CLONE_NEWNS|CLONE_NEWNET|CLONE_NEWPID)) return 0;
    if (!write_proc("/proc/self/setgroups", "deny") ||
        !write_proc("/proc/self/uid_map", uid) ||
        !write_proc("/proc/self/gid_map", gid)) return 0;
    if (mount(NULL, "/", NULL, MS_REC|MS_PRIVATE, NULL)) return 0;
    /* Only a child enters the new PID namespace, which proc requires. */
    pid_t child = fork();
    if (child < 0) return 0;
    if (!child) _exit(mount("proc", "/proc", "proc", 0, NULL) != 0);
    return succeeded(child);
}

/* Probe in a child. Never re-run the user's command on error. */
static const char *choose(int allow_native) {
    pid_t child;
    if (allow_native) {
        child = fork();
        if (!child) _exit(!namespaces_work());
        if (succeeded(child)) return "nix";
    }
    char *bw = install(&p_bwrap, "bwrap");
    child = fork();
    if (!child) {
        if (!freopen("/dev/null", "w", stdout) || !freopen("/dev/null", "w", stderr)) _exit(1);
        execl(bw, bw, "--bind", "/", "/", "--", bw, "--version", NULL);
        _exit(1);
    }
    return succeeded(child) ? "bwrap" : "proot";
}

/* Root may lack Nix's build group or, in a single-user namespace, setgroups. */
static const char *root_config(void) {
    if (getuid()) return "";
    char buf[8] = "";
    int fd = open("/proc/self/setgroups", O_RDONLY|O_CLOEXEC);
    if (fd >= 0) {
        if (read(fd, buf, sizeof buf-1) < 0) buf[0] = 0;
        close(fd);
    }
    unsigned inner = 0, outer = 0, count = 0;
    FILE *map = fopen("/proc/self/uid_map", "re");
    if (map) {
        if (fscanf(map, "%u %u %u", &inner, &outer, &count) != 3) count = 0;
        fclose(map);
    }
    if (!strncmp(buf, "deny", 4))
        return "build-users-group =\nrequire-drop-supplementary-groups = false\n";
    /* Root of a namespace cannot use the host's build users. */
    return count == 4294967295u && getgrnam("nixbld") ? "" : "build-users-group =\n";
}

/* Is a file missing where Nix runs? Wrappers replace the host's /nix, so any
   path that leads through it must exist in the private store. */
static int hidden(const char *path, int native) {
    struct stat st;
    if (*path != '/') return 0;
    if (native) return access(path, R_OK) != 0;
    char *end = walk("", path, 0, NULL);
    int gone = !strncmp(end, "/nix/", 5) ? lstat(fmt("%s/root%s", base, end), &st) :
                                           access(end, R_OK);
    free(end);
    return gone != 0;
}

static int host_git(void) {
    char *paths = strdup(getenv("PATH") ?: "/usr/bin:/bin");
    for (char *d; (d = strsep(&paths, ":"));) {
        char *git = fmt("%s/git", d);
        struct stat st;
        if (*d == '/' && !stat(git, &st) && S_ISREG(st.st_mode) && !access(git, X_OK))
            return 1;
    }
    return 0;
}

static void wrapped(const char *mode, char **args, int argc, char *store) {
    int bw = !strcmp(mode, "bwrap");
    char *tool = bw ? install(&p_bwrap,"bwrap") : install(&p_proot,"proot");
    char **v = calloc((size_t)argc+1024, sizeof(char *));
    if (!v) err(1, "argv");
    int i = 0;
    v[i++] = tool;
    mkdirs(store);
    if (bw) {
        if (!access("/nix", F_OK)) {
            v[i++] = "--dev-bind"; v[i++] = "/"; v[i++] = "/";
        } else {
            DIR *root = opendir("/");
            if (!root) err(1, "opendir /");
            struct dirent *d;
            while ((d = readdir(root))) {
                if (!strcmp(d->d_name,".") || !strcmp(d->d_name,"..")) continue;
                if (i > 1000) errx(1, "too many root entries");
                char *path = fmt("/%s", d->d_name);
                char link[4096];
                ssize_t n = readlink(path, link, sizeof link-1);
                if (n >= 0) {
                    link[n] = 0;
                    v[i++] = "--symlink"; v[i++] = strdup(link);
                } else {
                    v[i++] = !strcmp(path,"/dev") ? "--dev-bind" : "--bind";
                    v[i++] = path;
                }
                v[i++] = path;
            }
            closedir(root);
        }
        v[i++] = "--bind"; v[i++] = store; v[i++] = "/nix"; v[i++] = "--";
    } else {
        put("PROOT_NO_SECCOMP","1");
        v[i++] = "-b"; v[i++] = fmt("%s:/nix", store);
    }
    memcpy(v+i, args, (argc+1)*sizeof(char *));
    /* Neither wrapper passes signals on, so stay behind to do that. */
    sigset_t old;
    hold_signals(&old);
    pid_t child = fork();
    if (child < 0) err(1, "fork %s", mode);
    if (child) exit(supervise(child, 0));
    sigprocmask(SIG_SETMASK, &old, NULL);
    execv(tool,v);
    err(1, "exec %s", tool);
}

int main(int argc, char **argv) {
    atexit(cleanup);
    signal(SIGCHLD, SIG_DFL);
    base = getenv("PNIX_HOME");
    if (!base || !*base) {
        char *xdg = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
        if (xdg && *xdg) base = fmt("%s/pnix", xdg);
        else if (home && *home) base = fmt("%s/.local/share/pnix", home);
        else errx(2, "set HOME or PNIX_HOME");
    }
    if (*base != '/' || !base[1] || strpbrk(base, "?:\n"))
        errx(2, "use an absolute private PNIX_HOME without '?' or ':'");
    base = strdup(base);
    if (access(base,F_OK)) mkdirs(base);
    struct stat st;
    if (lstat(base,&st) || !S_ISDIR(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 0022))
        errx(1, "unsafe runtime directory %s", base);
    /* Nix rejects symlinked store parents. One spelling also keeps links comparable. */
    base = realpath(base, NULL);
    if (!base) err(1, "resolve runtime directory");
    if (strpbrk(base, "?:\n")) errx(2, "PNIX_HOME resolves to an unsupported path %s", base);
    artifacts(base, &argc, &argv);
    /* Unlike nix shell, nix-shell never enters the chroot store's mount namespace. */
    int legacy_shell = argc > 1 && !strcmp(argv[1],"nix-shell");
    const char *mode = getenv("PNIX_RUNTIME");
    if (!mode) mode = getenv("NP_RUNTIME");
    if (!mode || !strcmp(mode,"auto")) mode = choose(!legacy_shell);
    int native = !strcmp(mode,"nix");
    if (native && legacy_shell)
        errx(2, "nix-shell needs PNIX_RUNTIME=auto, bwrap or proot");
    if (!native && strcmp(mode,"proot") && strcmp(mode,"bwrap"))
        errx(2,"PNIX_RUNTIME must be auto, nix, bwrap or proot");
    if (getenv("PNIX_DEBUG")) fprintf(stderr, "pnix runtime=%s\n",mode);
    char *root = fmt("%s/root",base);
    put("NIX_CONF_DIR",fmt("%s/conf",base));
    put("NIX_REMOTE",native ? root : "local");
    put("NIX_CONFIG",fmt("extra-experimental-features = nix-command flakes\n%s%s%s",
        root_config(),
        native ? "" : "sandbox = false\nbuild-users-group =\n",
        getenv("NIX_CONFIG") ?: ""));
    char *cert = getenv("NIX_SSL_CERT_FILE");
    if (!cert || hidden(cert, native)) {
        cert = getenv("SSL_CERT_FILE");
        if (cert && hidden(cert, native)) cert = NULL;
        if (!cert && native && !access("/etc/ssl/certs/ca-certificates.crt",R_OK))
            cert = "/etc/ssl/certs/ca-certificates.crt";
        put("NIX_SSL_CERT_FILE",cert ?: install(&p_cert,"ca-bundle.crt"));
    }
    if (!getenv("NIX_PATH")) put("NIX_PATH","nixpkgs=flake:nixpkgs");
    if (!getenv("NIX_BUILD_SHELL") && legacy_shell)
        put("NIX_BUILD_SHELL",install(&p_bash,"bash"));
    if (!native || getenv("PNIX_GIT") || !host_git()) {
        char *git = install(&p_git,"git");
        char *remote = install(&p_remote,"git-remote-https");
        char *sh = install(&p_bash,"sh");
        alias(git,"git-upload-pack");
        alias(remote,"git-remote-http");
        *strrchr(git,'/') = *strrchr(remote,'/') = *strrchr(sh,'/') = 0;
        /* Git finds helpers on PATH. GIT_EXEC_PATH would also redirect any other
           Git the user runs. The bundled shell is only a last resort. */
        put("PATH",fmt("%s:%s:%s:%s",git,remote,getenv("PATH") ?: "/usr/bin:/bin",sh));
        if (!getenv("GIT_SSL_CAINFO")) put("GIT_SSL_CAINFO",getenv("NIX_SSL_CERT_FILE"));
    }
    static const char *const certs[] = {"GIT_SSL_CAINFO", "SSL_CERT_FILE"};
    for (int i = 0; i < 2; ++i) {
        char *path = getenv(certs[i]);
        if (path && hidden(path, native)) put(certs[i], getenv("NIX_SSL_CERT_FILE"));
    }
    const char *name = "nix";
    if (argc > 1 && (!strcmp(argv[1],"nix") || !strncmp(argv[1],"nix-",4))) {
        name = argv[1];
        if (strchr(name,'/')) errx(2,"invalid Nix command");
        argv++; argc--;
    }
    if (native && argc > 1 && (!strcmp(argv[1],"eval") || !strcmp(argv[1],"--version"))
        && getenv("PNIX_MEMFD") && !strcmp(getenv("PNIX_MEMFD"),"1")) {
        put("NIX_CONFIG",fmt("%s\nbuild-hook =",getenv("NIX_CONFIG")));
        int fd = memfd_create("nix",MFD_CLOEXEC);
        if (fd < 0) err(1,"memfd_create");
        unpack(fd,&p_nix);
        argv[0] = (char *)name;
        fexecve(fd,argv,environ);
        err(1,"fexecve");
    }
    argv[0] = (char *)name;
    setup_nvidia(base, argc, argv);
    argv[0] = install(&p_nix,"nix");
    if (strcmp(name,"nix")) {
        alias(argv[0],name);
        argv[0] = fmt("%s/runtime/%s/%s",base,p_nix.hash,name);
    }
    if (!native) wrapped(mode,argv,argc,fmt("%s/nix",root));
    execv(argv[0],argv);
    err(1,"exec %s", argv[0]);
}
