#include "pkgr.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#define INDEX_NAME "index.tsv"
#define INDEX_SIGNATURE "index.tsv.sig"
#define CACHE_NAME "repository.index"
#define CACHE_STAGE ".repository.index.new"
#define PACKAGE_CACHE "var/cache/pkgr/packages"
#define INDEX_LIMIT (8 * 1024 * 1024)

bool repo_is_remote(const char *url)
{
    return strstr(url, "://") != NULL;
}

static void check_url(const char *url)
{
    if (strncmp(url, "https://", 8) || !url[8] || strlen(url) >= PATH_MAX - 2 || strpbrk(url, "?#\r\n\t "))
        fail("remote repository requires an HTTPS base URL");
}

static void fetch(const char *url, const char *name, const char *path, const char *package)
{
    char *address = path_join(url, name);
    bool progress = package && interactive_output();
    char label[NAME_MAX + 16];
    if (package)
        snprintf(label, sizeof(label), "downloading %s", package);
    run_download((char *[]){"curl", progress ? "-fSL#" : "-fsSL", "--proto", "=https",
                            "--max-time", "120", "-o", (char *)path, "--", address, NULL},
                 (char *[]){"wget", "-q", "-T", "30", "-O", (char *)path, "--", address, NULL},
                 package ? label : NULL);
    free(address);
}

static bool valid_digest(const char *value)
{
    return strlen(value) == 64 && strspn(value, "0123456789abcdef") == 64;
}

void file_digest(const char *path, char digest[65])
{
    FILE *output = tmpfile();
    if (!output)
        syserror("create", "digest output");
    run_tool((char *[]){"openssl", "dgst", "-sha256", "-r", "--", (char *)path, NULL},
             NULL, fileno(output));
    rewind(output);
    if (fread(digest, 1, 64, output) != 64 || fgetc(output) != ' ')
        fail("could not read SHA-256 digest for %s", path);
    digest[64] = '\0';
    fclose(output);
    if (!valid_digest(digest))
        fail("invalid SHA-256 digest for %s", path);
}

bool repo_filename(const char *name)
{
    return isalnum((unsigned char)*name) && strlen(name) <= NAME_MAX &&
           strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._+-") == strlen(name) &&
           has_suffix(name, PACKAGE_SUFFIX);
}

static char *key_path(const char *root)
{
    const char *key = getenv("PKGR_REPO_KEY");
    return key && *key ? copy_string(key) : path_join(root, "etc/pkgr/repo.pem");
}

struct index_entry {
    char *name;
    char *version;
    char *arch;
    char *digest;
    char *filename;
    char *description;
};

static bool read_entry(FILE *stream, char line[PATH_MAX], struct index_entry *entry)
{
    char *cursor = line;
    if (!fgets(line, PATH_MAX, stream)) {
        if (ferror(stream))
            syserror("read", "repository index");
        return false;
    }
    char *end = strchr(line, '\n');
    if (!end)
        fail("invalid repository index line");
    *end = '\0';
    char **fields[] = {&entry->name, &entry->version, &entry->arch,
                       &entry->digest, &entry->filename};
    for (size_t i = 0; i < sizeof(fields) / sizeof(*fields); ++i) {
        *fields[i] = strsep(&cursor, "\t");
        if (!cursor)
            fail("missing repository index field");
    }
    entry->description = cursor;
    if (!valid_token(entry->name) || !valid_token(entry->version) ||
        !valid_token(entry->arch) || !valid_digest(entry->digest) ||
        !repo_filename(entry->filename) || strpbrk(cursor, "\t\r\033"))
        fail("invalid repository index entry");
    return true;
}

static void check_header(FILE *stream)
{
    char line[sizeof(INDEX_HEADER)];
    if (!fgets(line, sizeof(line), stream) || strcmp(line, INDEX_HEADER))
        fail("unsupported repository index format");
}

void repo_sync(const char *root, const char *url)
{
    check_url(url);
    const char *work = temp_directory();
    char *index = path_join(work, INDEX_NAME);
    char *signature = path_join(work, INDEX_SIGNATURE);
    char *key = key_path(root);
    char key_digest[65];
    if (access(key, R_OK) != 0)
        syserror("read repository public key", key);
    if (interactive_output())
        fputs("Refreshing the signed package index...\n", stderr);
    fetch(url, INDEX_NAME, index, NULL);
    fetch(url, INDEX_SIGNATURE, signature, NULL);
    struct stat status;
    if (stat(index, &status) != 0)
        syserror("stat", index);
    if (status.st_size > INDEX_LIMIT)
        fail("repository index exceeds %d bytes", INDEX_LIMIT);
    file_digest(key, key_digest);
    run_tool((char *[]){"openssl", "dgst", "-sha256", "-verify", key, "-signature",
                        signature, index, NULL}, NULL, STDERR_FILENO);
    FILE *source = fopen(index, "r");
    if (!source)
        syserror("open", index);
    check_header(source);
    char line[PATH_MAX];
    struct index_entry entry;
    while (read_entry(source, line, &entry))
        ;
    rewind(source);

    struct database db = db_open(root, true);
    if (unlinkat(db.dir, CACHE_STAGE, 0) != 0 && errno != ENOENT)
        syserror("remove", CACHE_STAGE);
    int fd = openat(db.dir, CACHE_STAGE, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0)
        syserror("create", CACHE_STAGE);
    FILE *destination = fdopen(fd, "w");
    if (!destination)
        syserror("open", CACHE_STAGE);
    if (fprintf(destination, "%s\n%s\n", url, key_digest) < 0)
        syserror("write", CACHE_STAGE);
    size_t count;
    while ((count = fread(line, 1, sizeof(line), source)) != 0)
        if (fwrite(line, 1, count, destination) != count)
            syserror("write", CACHE_STAGE);
    if (ferror(source))
        syserror("read", index);
    if (fflush(destination) != 0)
        syserror("write", CACHE_STAGE);
    sync_fd(fd, CACHE_STAGE);
    if (fclose(destination) != 0 || renameat(db.dir, CACHE_STAGE, db.dir, CACHE_NAME) != 0)
        syserror("publish", CACHE_NAME);
    sync_fd(db.dir, CACHE_NAME);
    db_close(db);
    fclose(source);
    free(key);
    free(signature);
    free(index);
    printf("Synced %s\n", url);
}

FILE *remote_open(struct database db, const char *root, const char *url)
{
    check_url(url);
    int fd = db.dir < 0 ? -1 : openat(db.dir, CACHE_NAME, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (db.dir < 0 || (fd < 0 && errno == ENOENT))
        fail("no cached index for %s; run pkgr sync", url);
    if (fd < 0)
        syserror("open", CACHE_NAME);

    FILE *index = fdopen(fd, "r");
    if (!index)
        syserror("open", CACHE_NAME);
    char *key = key_path(root);
    char actual_key[65], cached_key[66];
    file_digest(key, actual_key);
    free(key);
    char line[PATH_MAX];
    if (!fgets(line, sizeof(line), index) || strlen(line) != strlen(url) + 1 ||
        strncmp(line, url, strlen(url)) || line[strlen(url)] != '\n' ||
        !fgets(cached_key, sizeof(cached_key), index) || strlen(cached_key) != 65 || cached_key[64] != '\n' ||
        strncmp(cached_key, actual_key, 64))
        fail("cached index has a different URL or signing key; run pkgr sync");
    check_header(index);
    return index;
}

static bool matching_arch(const struct index_entry *entry, const char *arch)
{
    return !strcmp(entry->arch, arch) || !strcmp(entry->arch, "noarch");
}

void remote_search(const char *root, const char *url, const char *filter)
{
    struct database db = db_open(root, false);
    FILE *index = remote_open(db, root, url);
    db_close(db);
    struct utsname system;
    if (uname(&system) != 0)
        syserror("read", "machine architecture");
    char line[PATH_MAX];
    struct index_entry entry;
    while (read_entry(index, line, &entry))
        if (matching_arch(&entry, system.machine) &&
            (strstr(entry.name, filter) || strstr(entry.description, filter))) {
            printf("%s %s", entry.name, entry.version);
            if (*entry.description)
                printf("  %s", entry.description);
            putchar('\n');
        }
    fclose(index);
}

static int open_package_cache(struct database db)
{
    static int cache = -1;
    if (cache < 0) {
        char name[NAME_MAX + 1];
        cache = pkg_parent(db.root, PACKAGE_CACHE "/unused", true, name);
        struct stat status;
        if (fstat(cache, &status) != 0)
            syserror("inspect", PACKAGE_CACHE);
        if (status.st_uid != geteuid() || (status.st_mode & (S_IWGRP | S_IWOTH)))
            fail("package cache must be owned and writable only by the installing user");
    }
    return cache;
}

static char *pending_download;

static void cleanup_download(void)
{
    if (pending_download)
        unlink(pending_download);
}

static const char *download_to_cache(const char *directory, const char *url,
                                     const struct index_entry *entry)
{
    static bool registered;
    if (!registered && atexit(cleanup_download) != 0)
        fail("cannot register download cleanup");
    registered = true;

    char *path = path_join(directory, ".download.XXXXXX");
    int fd = mkstemp(path);
    if (fd < 0)
        syserror("create package download", path);
    close(fd);
    pending_download = path;
    fetch(url, entry->filename, pending_download, entry->name);
    return pending_download;
}

static char *cached_package(struct database db, const char *url, const struct index_entry *entry)
{
    int cache = open_package_cache(db);
    char directory[80];
    // Keep the cache pinned while the transaction reads its archives.
    snprintf(directory, sizeof(directory), "/proc/%ld/fd/%d", (long)getpid(), cache);
    char filename[64 + sizeof(PACKAGE_SUFFIX)];
    snprintf(filename, sizeof(filename), "%s" PACKAGE_SUFFIX, entry->digest);
    char *archive = path_join(directory, filename);

    char digest[65];
    bool reuse = false;
    struct stat status;
    if (fstatat(cache, filename, &status, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISREG(status.st_mode) || status.st_uid != geteuid() ||
            (status.st_mode & (S_IWGRP | S_IWOTH)))
            fail("invalid cache entry for %s", entry->filename);
        file_digest(archive, digest);
        reuse = !strcmp(digest, entry->digest);
    } else if (errno != ENOENT) {
        syserror("inspect cached package", entry->filename);
    }

    const char *path = archive;
    if (reuse && interactive_output())
        fprintf(stderr, "Using cached %s\n", entry->filename);
    if (!reuse) {
        path = download_to_cache(directory, url, entry);
        file_digest(path, digest);
        if (strcmp(digest, entry->digest))
            fail("SHA-256 mismatch for %s", entry->filename);
    }

    struct package pkg = {0};
    pkg_read(path, &pkg, -1, true);
    if (strcmp(pkg.name, entry->name) || strcmp(pkg.version, entry->version) ||
        strcmp(pkg.arch, entry->arch))
        fail("package metadata differs from the signed index: %s", entry->filename);
    pkg_free(&pkg);

    if (!reuse) {
        if (rename(path, archive) != 0)
            syserror("publish cached package", entry->filename);
        free(pending_download);
        pending_download = NULL;
    }
    return archive;
}

char *remote_find(struct database db, FILE *index, const char *url,
                  struct package_requirement requirement, const char *newer_than)
{
    const char *name = requirement.name;
    off_t start = ftello(index);
    if (start < 0)
        syserror("read position", CACHE_NAME);
    struct utsname system;
    if (uname(&system) != 0)
        syserror("read", "machine architecture");
    char line[PATH_MAX];
    struct index_entry entry;
    char *filename = NULL, *version = NULL, *arch = NULL;
    char expected_digest[65];
    bool ambiguous = false;
    while (read_entry(index, line, &entry)) {
        if (strcmp(entry.name, name) || !matching_arch(&entry, system.machine) ||
            !pkg_satisfies(requirement, entry.version) ||
            (newer_than && strverscmp(entry.version, newer_than) <= 0))
            continue;
        int order = version ? strverscmp(entry.version, version) : 1;
        if (!order)
            ambiguous = true;
        if (order <= 0)
            continue;
        ambiguous = false;
        free(filename);
        free(version);
        free(arch);
        filename = copy_string(entry.filename);
        version = copy_string(entry.version);
        arch = copy_string(entry.arch);
        strcpy(expected_digest, entry.digest);
    }
    if (fseeko(index, start, SEEK_SET) != 0)
        syserror("rewind", CACHE_NAME);
    if (ambiguous)
        fail("ambiguous repository version: %s %s", name, version);
    if (!filename) {
        if (newer_than)
            return NULL;
        fail("package %s is unavailable for %s in %s", name, system.machine, url);
    }

    struct index_entry selected = {
        .name = (char *)name, .version = version, .arch = arch,
        .digest = expected_digest, .filename = filename
    };
    char *artifact = cached_package(db, url, &selected);
    free(arch);
    free(version);
    free(filename);
    return artifact;
}

char *pkgr_release(const char *newer_than)
{
    const char *url = getenv("PKGR_RELEASE_URL");
    if (!url || !*url)
        url = "https://github.com/lunarixos/pkgr/releases/latest/download";
    check_url(url);

    const char *filename = "pkgr-update.pkgr.tar.gz";
    char *address = path_join(url, filename);
    char *artifact = path_join(temp_directory(), filename);
    bool progress = interactive_output();
    run_download((char *[]){"curl", "-q", progress ? "-fSL#" : "-fsSL", "--proto", "=https",
                            "--proto-redir", "=https", "--max-time", "120",
                            "-o", artifact, "--", address, NULL}, NULL, "downloading pkgr");
    free(address);

    struct package pkg = {0};
    pkg_read(artifact, &pkg, -1, true);
    if (strcmp(pkg.name, "pkgr"))
        fail("the pkgr release contains %s", pkg.name);
    struct utsname system;
    if (uname(&system) != 0)
        syserror("read", "machine architecture");
    if (strcmp(pkg.arch, system.machine))
        fail("the pkgr release is for %s, this system is %s", pkg.arch, system.machine);
    bool newer = strverscmp(pkg.version, newer_than) > 0;
    pkg_free(&pkg);
    if (newer)
        return artifact;
    free(artifact);
    return NULL;
}
