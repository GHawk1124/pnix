#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* Long and short options that take arguments, generated from nix __dump-cli. */
static const struct { const char *name; int count; } options[] = {
#include "options.h"
};

static char *format(const char *pattern, ...) {
    char *s;
    va_list args;
    va_start(args, pattern);
    if (vasprintf(&s, pattern, args) < 0) err(1, "allocate path");
    va_end(args);
    return s;
}

static char *target(const char *path) {
    char buf[PATH_MAX];
    ssize_t n = readlink(path, buf, sizeof buf);
    if (n < 0 || n == sizeof buf) return NULL;
    return strndup(buf, n);
}

static int arity(const char *s) {
    for (size_t i = 0; i < sizeof options/sizeof *options; ++i)
        if (!strcmp(s, options[i].name)) return options[i].count;
    return 0;
}

static int store_path(const char *s) {
    return s && !strncmp(s, "/nix/store/", 11) && strlen(s+11) > 33 &&
           strspn(s+11, "0123456789abcdfghijklmnpqrsvwxyz") == 32 &&
           s[43] == '-' && !strchr(s+11, '/');
}

/* Does a host link name this output in this store? Links may record another
   spelling of the store path. An unresolvable store counts as a match. */
static int names_output(const char *actual, const char *root, const char *logical) {
    size_t n = strlen(actual), tail = strlen(logical);
    if (n <= tail || strcmp(actual+n-tail, logical)) return 0;
    char *prefix = strndup(actual, n-tail);
    if (!prefix) err(1, "store path");
    /* Compare identity, since one store can have several mount points. */
    struct stat a, b;
    int match = stat(prefix, &a) || stat(root, &b) ||
                (a.st_dev == b.st_dev && a.st_ino == b.st_ino);
    free(prefix);
    return match;
}

/* Follow symlinks one component at a time, reading the files below root, while
   the path stays inside /nix/ (inside) or outside it (!inside). Return the path
   where that stops or a plain file is reached. Set *jumped after an absolute link. */
char *walk(const char *root, const char *path, int inside, int *jumped) {
    char *cur = strdup(path);
    if (!cur) err(1, "resolve path");
    size_t pos = 0;
    for (int hops = 0; hops < 40 && !strncmp(cur, "/nix/", 5) == !!inside;) {
        while (cur[pos] == '/') ++pos;
        if (!cur[pos]) break;
        size_t start = pos;
        pos += strcspn(cur+pos, "/");
        size_t len = pos-start;
        const char *rest = cur+pos;
        char *next;
        if (len == 1 && cur[start] == '.') next = format("%.*s%s", (int)start-1, cur, rest);
        else if (len == 2 && !strncmp(cur+start, "..", 2)) {
            /* Everything to the left is already free of links. */
            size_t up = start-1;
            while (up && cur[up-1] != '/') --up;
            next = format("%.*s%s", up ? (int)up-1 : 0, cur, rest);
            start = up ? up : 1;
        } else {
            char *physical = format("%s%.*s", root, (int)pos, cur);
            char *to = target(physical);
            free(physical);
            if (!to) continue;
            ++hops;
            if (*to == '/') { next = format("%s%s", to, rest); start = 1; if (jumped) *jumped = 1; }
            else next = format("%.*s%s%s", (int)start, cur, to, rest);
            free(to);
        }
        free(cur);
        cur = next;
        pos = start-1;
    }
    return cur;
}

/* The host cannot follow an output that leads through an absolute store link.
   Return the last logical path of such a chain, or the output itself. */
static char *resolve(const char *root, const char *logical) {
    int jumped = 0;
    char *last = walk(root, logical, 1, &jumped);
    if (jumped && !strncmp(last, "/nix/store/", 11)) return last;
    free(last);
    return strdup(logical);
}

/* An out-link is a GC root only while its target is a logical store path.
   Keep Nix's original link and record the matching host link after publication.
   GC skips in-progress builds and conservatively keeps inaccessible links.
   Repeated builds can record the same root, so keep just one of each. A dry run only counts. */
static void prune(const char *parent, const char *root, int dry) {
    size_t obsolete = 0;
    DIR *dirs = opendir(parent);
    if (!dirs) return;
    /* Concurrent collectors must agree on which duplicate survives. */
    (void)flock(dirfd(dirs), LOCK_EX);
    char **seen = NULL;
    size_t count = 0;
    struct dirent *d;
    while ((d = readdir(dirs))) {
        if (strncmp(d->d_name, "build-", 6)) continue;
        char *dir = format("%s/%s", parent, d->d_name);
        DIR *stream = opendir(dir);
        if (!stream) { free(dir); continue; }
        struct dirent *e;
        int removed = 0;
        while ((e = readdir(stream))) {
            if (strncmp(e->d_name, "host-", 5)) continue;
            /* Older launchers wrote host-INODE-result. */
            const char *name = e->d_name+5;
            size_t digits = strspn(name, "0123456789");
            if (digits && name[digits] == '-') name += digits+1;
            if (strncmp(name, "result", 6)) continue;
            char *marker = format("%s/%s", dir, e->d_name);
            char *link = format("%s/%s", dir, name);
            char *host = target(marker), *logical = target(link);
            if (host && store_path(logical)) {
                char *actual = target(host);
                int stale = actual ? !names_output(actual, root, logical) :
                            (errno == ENOENT || errno == EINVAL);
                if (actual && stale) {
                    char *last = resolve(root, logical);
                    stale = !names_output(actual, root, last);
                    free(last);
                }
                if (actual && !stale) {
                    char *key = format("%s\n%s", logical, host);
                    for (size_t i = 0; i < count && !stale; ++i)
                        stale = !strcmp(seen[i], key);
                    if (stale) free(key);
                    else {
                        seen = realloc(seen, (count+1)*sizeof *seen);
                        if (!seen) err(1, "allocate roots");
                        seen[count++] = key;
                    }
                }
                if (stale && dry) ++obsolete;
                else if (stale && !unlink(link)) {
                    unlink(marker);
                    removed = 1;
                }
                free(actual);
            }
            free(host); free(logical); free(marker); free(link);
        }
        closedir(stream);
        if (removed) rmdir(dir);
        free(dir);
    }
    while (count) free(seen[--count]);
    free(seen);
    closedir(dirs);
    if (obsolete) warnx("a real run would also release %zu obsolete result link(s), "
                        "not counted below", obsolete);
}

/* Signals stay blocked in a supervising process and are collected here.
   Respect signals the caller ignores, as under nohup. */
static sigset_t stop_signals;
static int stopped;
void hold_signals(sigset_t *old) {
    static const int stops[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT};
    sigemptyset(&stop_signals);
    for (size_t i = 0; i < sizeof stops/sizeof *stops; ++i) {
        struct sigaction action;
        if (!sigaction(stops[i], NULL, &action) && action.sa_handler != SIG_IGN)
            sigaddset(&stop_signals, stops[i]);
    }
    sigset_t block = stop_signals;
    sigaddset(&block, SIGCHLD);
    sigprocmask(SIG_BLOCK, &block, old);
}

static int interrupted(void) {
    struct timespec now = {0};
    if (!stopped) {
        int sig = sigtimedwait(&stop_signals, NULL, &now);
        if (sig > 0) stopped = sig;
    }
    return stopped;
}

/* PRoot ignores termination signals and Bubblewrap dies without passing them
   on. Signal the process below a wrapper, which is Nix itself. */
static void relay(pid_t child, int sig) {
    char buf[4096];
    for (int children = 0; children < 2; ++children) {
        char *path = children ? format("/proc/%d/task/%d/children", child, child) :
                                format("/proc/%d/comm", child);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        free(path);
        ssize_t n = fd < 0 ? 0 : read(fd, buf, sizeof buf-1);
        if (fd >= 0) close(fd);
        buf[n > 0 ? n : 0] = 0;
        if (!children && strcmp(buf, "bwrap\n") && strcmp(buf, "proot\n")) {
            kill(child, sig);
            return;
        }
    }
    int found = 0;
    for (char *s = buf, *end; ; s = end) {
        long pid = strtol(s, &end, 10);
        if (s == end || pid <= 0) break;
        if (!kill((pid_t)pid, sig)) found = 1;
    }
    if (!found) kill(child, SIGKILL);
}

/* Wait for a child and pass signals on. A build gets every signal, repeated until
   it exits, because one can be lost under PRoot. Other programs may handle
   signals themselves, so they get each one once. The terminal already signals
   the whole foreground group, except that a hangup reaches only its leader. */
int supervise(pid_t child, int building) {
    sigset_t set = stop_signals;
    sigaddset(&set, SIGCHLD);
    for (;;) {
        int status;
        pid_t done = waitpid(child, &status, WNOHANG);
        if (done < 0 && errno != EINTR) err(1, "wait for child");
        if (done == child) {
            int rc = WIFEXITED(status) ? WEXITSTATUS(status) : 128+WTERMSIG(status);
            return rc && building && stopped ? 128+stopped : rc;
        }
        siginfo_t info;
        struct timespec second = {1, 0};
        int repeat = building && stopped;
        int sig = repeat ? sigtimedwait(&set, &info, &second) : sigwaitinfo(&set, &info);
        if (sig == SIGCHLD || (sig < 0 && errno != EAGAIN)) continue;
        if (sig > 0) stopped = sig;
        if (building || info.si_code != SI_KERNEL || sig == SIGHUP) relay(child, stopped);
    }
}

/* Copy in bounded memory. A same-directory hard link publishes the completed
   file only if the destination still does not exist, including dangling links. */
static int copy_output(const char *src, const char *dest) {
    int in = open(src, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (in < 0 && errno == ELOOP) {
        warnx("export requires a regular file, not a symlink: %s", src);
        return 1;
    }
    if (in < 0) { warn("open %s", src); return 1; }
    struct stat st;
    if (fstat(in, &st) || !S_ISREG(st.st_mode)) {
        warnx("export requires a regular file: %s", src);
        close(in);
        return 1;
    }
    const char *slash = strrchr(dest, '/');
    char *tmp = format("%.*s.pnix-export-XXXXXX", slash ? (int)(slash-dest+1) : 0, dest);
    int out = mkstemp(tmp);
    if (out < 0) { warn("create temporary file for %s", dest); close(in); return 1; }
    int rc = 1;
    char buf[65536];
    for (;;) {
        if (interrupted()) { errno = EINTR; goto failed; }
        ssize_t n = read(in, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) goto failed;
        if (!n) break;
        for (ssize_t i = 0; i < n;) {
            ssize_t w = write(out, buf+i, n-i);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) goto failed;
            i += w;
        }
    }
    /* mkstemp creates a private file. Publish with ordinary permissions. */
    mode_t mask = umask(0);
    umask(mask);
    if (fchmod(out, (st.st_mode & S_IXUSR ? 0777 : 0666) & ~mask)) goto failed;
    if (fsync(out)) goto failed;
    int status = close(out);
    out = -1;
    if (status) goto failed;
    if (interrupted()) { errno = EINTR; goto failed; }
    if (link(tmp, dest)) goto failed;
    rc = 0;
failed:
    if (rc) warn("export to %s", dest);
    if (out >= 0) close(out);
    close(in);
    unlink(tmp);
    free(tmp);
    return rc;
}

/* Did a build here publish this host link? */
static int recorded(const char *parent, const char *dest) {
    DIR *dirs = opendir(parent);
    struct dirent *d, *e;
    int found = 0;
    while (dirs && !found && (d = readdir(dirs))) {
        if (strncmp(d->d_name, "build-", 6)) continue;
        char *dir = format("%s/%s", parent, d->d_name);
        DIR *stream = opendir(dir);
        while (stream && !found && (e = readdir(stream))) {
            if (strncmp(e->d_name, "host-", 5)) continue;
            char *marker = format("%s/%s", dir, e->d_name);
            char *host = target(marker);
            found = host && !strcmp(host, dest);
            free(marker); free(host);
        }
        if (stream) closedir(stream);
        free(dir);
    }
    if (dirs) closedir(dirs);
    return found;
}

/* Recognize links that Nix or any pnix store made, so a rebuild can replace
   its own result after PNIX_HOME changes. A link to a file inside an output
   may be the user's own, so it must also be one we recorded. */
static int result_link(const char *old, const char *parent, const char *dest) {
    if (!old) return 0;
    if (store_path(old)) return 1;
    for (const char *s = old; (s = strstr(s, "/root/nix/store/")); ++s) {
        char *logical = strdup(s+5);
        if (!logical) err(1, "result link");
        char *end = strchr(logical+11, '/');
        if (end) *end = 0;
        int match = store_path(logical);
        free(logical);
        if (match) return !end || recorded(parent, dest);
    }
    return 0;
}

static int publish_link(const char *src, const char *dest, const char *parent) {
    if (!symlink(src, dest)) return 0;
    if (errno != EEXIST) return -1;
    if (!result_link(target(dest), parent, dest)) {
        errno = EEXIST;
        return -1;
    }
    char *tmp = format("%s.pnix-%ld", dest, (long)getpid());
    if (symlink(src, tmp)) return -1;
    if (rename(tmp, dest)) {
        int saved = errno;
        unlink(tmp);
        errno = saved;
        return -1;
    }
    return 0;
}

static int is_result(const char *s) {
    return !strncmp(s, "result", 6) && (!s[6] || s[6] == '-');
}

static int finish(const char *parent, const char *dir, const char *root, const char *dest,
                  int exporting, int status) {
    DIR *stream = opendir(dir);
    if (!stream) err(1, "read build links");
    struct dirent *e;
    int count = 0;
    while ((e = readdir(stream))) if (is_result(e->d_name)) ++count;
    /* PRoot reports success when a signal kills Nix. */
    if (!status && !count) {
        warnx("the build ended without a result");
        status = stopped ? 128+stopped : 1;
    }
    if (!status && exporting && count != 1) {
        warnx("export requires exactly one output, got %d", count);
        status = 1;
    }
    rewinddir(stream);
    while ((e = readdir(stream))) {
        if (!is_result(e->d_name)) continue;
        char *link = format("%s/%s", dir, e->d_name);
        char *logical = target(link);
        if (!status && !store_path(logical)) {
            warnx("unexpected Nix output link %s", link);
            status = 1;
        }
        if (!status) {
            char *src = format("%s%s", root, exporting ? logical : resolve(root, logical));
            if (exporting) status = copy_output(src, dest);
            else {
                char *host = format("%s%s", dest, e->d_name+6);
                if (publish_link(src, host, parent)) {
                    warn("create result link %s", host);
                    status = 1;
                } else {
                    char *marker = format("%s/host-%s", dir, e->d_name);
                    if (symlink(host, marker)) warn("record root for %s", host);
                    continue;
                }
            }
        }
        unlink(link);
    }
    closedir(stream);
    rmdir(dir);
    return status;
}

/* How many words an option takes, itself included. In a group such as -vj 4
   the last letter takes the arguments, and in -vj4 they are attached. */
static int width(const char *s) {
    size_t len = strlen(s);
    if (len <= 2 || s[1] == '-') return 1+arity(s);
    if (!isalpha((unsigned char)s[len-1])) return 1;
    char last[] = {'-', s[len-1], 0};
    return 1+arity(last);
}

/* Skip options and their arguments. */
static int next_word(char **a, int n, int i) {
    while (i < n && a[i][0] == '-') {
        if (!strcmp(a[i], "--")) return n;
        i += width(a[i]);
    }
    return i < n ? i : n;
}

static int has(char **a, int n, const char *s) {
    for (int i = 1; i < n; ++i) if (!strcmp(a[i], s)) return 1;
    return 0;
}

static int collect(char **a, int n, int cmd, const char *parent, const char *root) {
    int legacy = !strcmp(a[cmd], "nix-store");
    if (legacy) { if (!has(a, n, "--gc")) return 0; }
    else if (!strcmp(a[cmd], "store")) {
        int sub = next_word(a, n, cmd+1);
        if (sub == n || strcmp(a[sub], "gc")) return 0;
    } else if (strcmp(a[cmd], "nix-collect-garbage")) return 0;
    if (!has(a, n, "--store"))
        prune(parent, root, has(a, n, "--dry-run") || (legacy &&
              (has(a, n, "--print-roots") || has(a, n, "--print-live") ||
               has(a, n, "--print-dead"))));
    return 1;
}

/* Only the child proceeds into the normal launcher. Nix owns the build,
   its stdout and output suffix naming. The parent stays in the host view. */
void artifacts(const char *base, int *argc, char ***argv) {
    int n = *argc;
    char **a = *argv;
    int first = n > 1 && !strcmp(a[1], "nix") ? 2 : 1;
    int cmd = next_word(a, n, first);
    if (cmd >= n) return;
    char *parent = format("%s/links", base);
    char *root = format("%s/root", base);
    if (collect(a, n, cmd, parent, root)) return;
    int exporting = first == 1 && !strcmp(a[cmd], "export");
    if (!exporting && strcmp(a[cmd], "build")) return;

    /* Nix splits -Lo into -L -o. Leave room for every character to split. */
    size_t room = (size_t)n+4;
    for (int i = cmd+1; i < n; ++i) room += strlen(a[i]);
    char **x = calloc(room, sizeof *x), **v = calloc(room, sizeof *v);
    if (!x || !v) err(1, "build arguments");
    int count = n-cmd-1, k = 0;
    memcpy(x, a+cmd+1, count*sizeof *x);
    v[k++] = a[0];
    int passthrough = 0;
    for (int i = first; i < cmd; i += width(a[i])) {
        if (!strcmp(a[i], "--store") || !strcmp(a[i], "--help") || !strcmp(a[i], "--version"))
            passthrough = 1;
        if (passthrough && exporting) errx(2, "unsupported export option %s", a[i]);
        for (int j = i; j < i+width(a[i]); ++j) v[k++] = a[j];
    }
    v[k++] = "build";
    v[k++] = "--out-link";
    int slot = k++;
    const char *dest = NULL;
    int nolink = 0;
    for (int i = 0; i < count; ++i) {
        char *s = x[i];
        if (!strcmp(s, "--")) {
            while (i < count) v[k++] = x[i++];
            break;
        }
        size_t len = strlen(s);
        if (len > 2 && s[0] == '-' && isalpha((unsigned char)s[1])) {
            int parts = 1;
            while (s[parts+1] && isalpha((unsigned char)s[parts+1])) ++parts;
            int rest = s[parts+1] != 0;
            memmove(x+i+parts+rest, x+i+1, (count-i-1)*sizeof *x);
            for (int j = 0; j < parts; ++j) x[i+j] = format("-%c", s[j+1]);
            if (rest) x[i+parts] = s+parts+1;
            count += parts+rest-1;
            s = x[i];
        }
        if (!strcmp(s, "-o") || !strcmp(s, "--out-link")) {
            if (++i == count) errx(2, "%s needs a destination", s);
            if (exporting && (dest || !*x[i])) errx(2, "expected one output destination");
            dest = x[i];
            nolink = 0;
            continue;
        }
        if (!exporting && !strcmp(s, "--no-link")) { nolink = 1; continue; }
        if (!strcmp(s, "--no-link") || !strcmp(s, "--dry-run") || !strcmp(s, "--store") ||
            !strcmp(s, "--help") || !strcmp(s, "--version")) {
            if (exporting && !strcmp(s, "--help")) {
                puts("Usage: pnix export INSTALLABLE -o FILE [build options]");
                exit(0);
            }
            if (exporting) errx(2, "unsupported export option %s", s);
            passthrough = 1;
        }
        v[k++] = s;
        for (int extra = arity(s); extra && i+1 < count; --extra) v[k++] = x[++i];
    }
    /* Nix needs no help when it makes no link, and reports an empty name itself. */
    if (!exporting && (passthrough || nolink || (dest && !*dest))) return;
    if (!dest && exporting) errx(2, "usage: pnix export INSTALLABLE -o FILE");
    if (!dest) dest = "result";
    if (!exporting) {
        size_t len = strlen(dest);
        while (len > 1 && dest[len-1] == '/') --len;
        dest = strndup(dest, len);
        if (!dest) err(1, "result name");
    }
    if (*dest != '/') {
        char *cwd = getcwd(NULL, 0);
        if (!cwd) err(1, "current directory");
        dest = format("%s/%s", cwd, dest);
    }
    if (exporting) {
        struct stat st;
        if (!lstat(dest, &st)) errx(1, "destination already exists: %s", dest);
        if (errno != ENOENT) err(1, "inspect %s", dest);
    }
    if (mkdir(parent, 0700) && errno != EEXIST) err(1, "create %s", parent);

    /* Block before creating anything. */
    sigset_t old;
    hold_signals(&old);
    char *dir = format("%s/build-XXXXXX", parent);
    if (!mkdtemp(dir)) err(1, "create build root");
    v[slot] = format("%s/result", dir);
    pid_t child = fork();
    if (child < 0) err(1, "fork build");
    if (!child) {
        sigprocmask(SIG_SETMASK, &old, NULL);
        *argc = k;
        *argv = v;
        return;
    }
    exit(finish(parent, dir, root, dest, exporting, supervise(child, 1)));
}
