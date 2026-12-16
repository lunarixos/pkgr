#ifndef PKGR_H
#define PKGR_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>

#define PKGR_VERSION "0.6.12"
#define DEFAULT_REPO "usr/share/pkgr/repo"
#define PACKAGE_SUFFIX ".pkgr.tar.gz"
#define INDEX_HEADER "PKGR-INDEX-1\n"

struct progress_line {
    const char *label;
    int percent;
    bool animated;
};

struct package_file {
    char *path;
    size_t slot;
};

struct package_config {
    char *path;
    char digest[65];
};

struct package_requirement {
    char name[121];
    const char *version;
    bool minimum;
};

struct package_change {
    char *name;
    char *path;
    char *version;
    char *previous_version;
    bool upgrade;
};

struct package {
    char *name;
    char *version;
    char *arch;
    char *description;
    bool essential;
    struct package_config *configs;
    size_t config_count;
    char **depends;
    size_t dependency_count;
    char **build_depends;
    size_t build_dependency_count;
    struct package_file *files;
    size_t file_count;
};

struct database {
    int root;
    int dir;
};

_Noreturn void fail(const char *format, ...) __attribute__((format(printf, 1, 2)));
_Noreturn void syserror(const char *operation, const char *path);
char *copy_string(const char *value);
void *grow_array(void *array, size_t count, size_t size);
char *path_join(const char *base, const char *name);
void remove_tree(const char *path);
const char *temp_directory(void);
void run_tool(char *const args[], char *const fallback[], int output);
void run_download(char *const args[], char *const fallback[], const char *label);
struct progress_line start_progress(const char *label);
void draw_progress(struct progress_line *progress, int percent);
void sync_fd(int fd, const char *path);
bool valid_token(const char *text);
bool has_suffix(const char *str, const char *suffix);
bool interactive_output(void);
bool needs_confirmation(bool assume_yes);
bool confirm_changes(const char *question);

struct package_requirement pkg_requirement(const char *expression);
bool pkg_satisfies(struct package_requirement requirement, const char *version);
struct package_config *pkg_config(const struct package *pkg, const char *path);
void pkg_slot(char name[32], const char *prefix, size_t slot);
void pkg_free(struct package *pkg);
void pkg_parse(FILE *stream, struct package *pkg, bool record);
void pkg_parse_recipe(FILE *stream, struct package *pkg);
void pkg_write(FILE *stream, const struct package *pkg, bool record);
const struct package_file *pkg_file(const struct package *pkg, const char *path);
bool pkg_has_file(const struct package *pkg, const char *path);
void pkg_read(const char *path, struct package *pkg, int stage, bool metadata_only);
char *pkg_pack(const char *manifest, const char *root);
void pkg_print(const struct package *pkg);
struct local_repository;
struct local_repository *repo_open(const char *directory);
void repo_close(struct local_repository *repo);
char *repo_find(const struct local_repository *repo, const char *directory,
                struct package_requirement requirement, const char *newer_than);
void repo_search(const char *directory, const char *filter);
void repo_index(const char *directory);
char *build_source(int argc, char **argv, bool assume_yes);
bool repo_is_remote(const char *url);
bool repo_filename(const char *name);
void file_digest(const char *path, char digest[65]);
void repo_sync(const char *root, const char *url);
void remote_search(const char *root, const char *url, const char *filter);
FILE *remote_open(struct database db, const char *root, const char *url);
char *remote_find(struct database db, FILE *index, const char *url,
                  struct package_requirement requirement, const char *newer_than);
char *pkgr_release(const char *newer_than);
bool package_name_arg(const char *argument);
bool install_packages(struct database db, const char *root, const char *repo,
                      char *const *targets, size_t count, bool confirm);
bool install_requirements(struct database db, const char *root, const char *repo,
                          char *const *requirements, size_t count, bool confirm);
bool install_package(struct database db, const char *root, const char *repo,
                     const char *name, const char *path, bool upgrade, bool confirm);

bool upgrade_packages(struct database db, const char *root, const char *repo,
                      const char *name, bool from_release, bool confirm);

int pkg_parent(int root, const char *path, bool create, char name[NAME_MAX + 1]);
struct database db_open(const char *path, bool create);
void db_close(struct database db);
bool db_satisfies(struct database db, struct package_requirement requirement);
bool db_installed(struct database db, const char *name, struct package *pkg);
void db_check_install(struct database db, const struct package *pkg,
                      struct package *before, bool upgrade);
void db_apply(struct database db, const struct package_change *changes, size_t count);
void db_adopt(struct database db, const char *path);
void db_remove(struct database db, const char *name, bool confirm);
char **db_package_names(struct database db, size_t *count);
void db_list(struct database db);
void db_info(struct database db, const char *name);

#endif
