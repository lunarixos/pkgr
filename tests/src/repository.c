#include "pkgr.h"

#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>

static DIR *open_repo(const char *directory)
{
    DIR *dir = opendir(directory);
    if (!dir && errno == ENOENT)
        fail("repository %s does not exist; add packages there or use --repo DIR", directory);
    if (!dir)
        syserror("open repository", directory);
    return dir;
}

static struct dirent *next_package(DIR *dir)
{
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry && errno)
            syserror("scan", "repository");
        if (!entry || has_suffix(entry->d_name, PACKAGE_SUFFIX))
            return entry;
    }
}

struct local_package {
    char *name;
    char *version;
    char *path;
};

struct local_repository {
    struct local_package *packages;
    size_t count;
    char *arch;
};

struct local_repository *repo_open(const char *directory)
{
    DIR *dir = open_repo(directory);
    struct utsname system;
    if (uname(&system) != 0)
        syserror("read", "machine architecture");
    struct local_repository *repo = calloc(1, sizeof(*repo));
    if (!repo)
        fail("out of memory");
    repo->arch = copy_string(system.machine);

    for (struct dirent *entry; (entry = next_package(dir)); ) {
        char *path = path_join(directory, entry->d_name);
        struct package pkg = {0};
        pkg_read(path, &pkg, -1, true);
        if (!strcmp(pkg.arch, "noarch") || !strcmp(pkg.arch, repo->arch)) {
            repo->packages = grow_array(repo->packages, repo->count + 1, sizeof(*repo->packages));
            repo->packages[repo->count++] = (struct local_package){
                copy_string(pkg.name), copy_string(pkg.version), path
            };
        } else {
            free(path);
        }
        pkg_free(&pkg);
    }
    closedir(dir);
    return repo;
}

void repo_close(struct local_repository *repo)
{
    if (!repo)
        return;
    for (size_t i = 0; i < repo->count; ++i) {
        free(repo->packages[i].name);
        free(repo->packages[i].version);
        free(repo->packages[i].path);
    }
    free(repo->packages);
    free(repo->arch);
    free(repo);
}

char *repo_find(const struct local_repository *repo, const char *directory,
                struct package_requirement requirement, const char *newer_than)
{
    const struct local_package *best = NULL;
    bool ambiguous = false;
    for (size_t i = 0; i < repo->count; ++i) {
        const struct local_package *pkg = &repo->packages[i];
        if (strcmp(pkg->name, requirement.name) || !pkg_satisfies(requirement, pkg->version) ||
            (newer_than && strverscmp(pkg->version, newer_than) <= 0))
            continue;
        int order = best ? strverscmp(pkg->version, best->version) : 1;
        if (!order)
            ambiguous = true;
        if (order > 0) {
            ambiguous = false;
            best = pkg;
        }
    }
    if (ambiguous)
        fail("ambiguous repository version: %s %s", requirement.name, best->version);
    if (!best && !newer_than)
        fail("package %s is unavailable for %s in %s", requirement.name, repo->arch, directory);
    return best ? copy_string(best->path) : NULL;
}

void repo_search(const char *directory, const char *filter)
{
    DIR *dir = open_repo(directory);
    for (struct dirent *entry; (entry = next_package(dir)); ) {
        char *path = path_join(directory, entry->d_name);
        struct package pkg = {0};
        pkg_read(path, &pkg, -1, true);
        if (strstr(pkg.name, filter) || (pkg.description && strstr(pkg.description, filter))) {
            printf("%s %s", pkg.name, pkg.version);
            if (pkg.description)
                printf("  %s", pkg.description);
            putchar('\n');
        }
        pkg_free(&pkg);
        free(path);
    }
    closedir(dir);
}

void repo_index(const char *directory)
{
    DIR *dir = open_repo(directory);
    fputs(INDEX_HEADER, stdout);
    for (struct dirent *entry; (entry = next_package(dir)); ) {
        if (!repo_filename(entry->d_name))
            fail("invalid repository filename: %s", entry->d_name);
        char *path = path_join(directory, entry->d_name);
        struct package pkg = {0};
        pkg_read(path, &pkg, -1, true);
        const char *description = pkg.description ? pkg.description : "";
        if (strpbrk(description, "\t\r\033") ||
            strlen(description) + strlen(entry->d_name) + strlen(pkg.name) +
            strlen(pkg.version) + strlen(pkg.arch) + 71 > PATH_MAX)
            fail("description cannot be indexed: %s", entry->d_name);
        char digest[65];
        file_digest(path, digest);
        printf("%s\t%s\t%s\t%s\t%s\t%s\n", pkg.name, pkg.version, pkg.arch,
               digest, entry->d_name, description);
        pkg_free(&pkg);
        free(path);
    }
    closedir(dir);
    if (fflush(stdout) != 0)
        syserror("write", "repository index");
}
