#include "pkgr.h"

#include <errno.h>
#include <libgen.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

static char *build_work;

static void cleanup_build(void)
{
    remove_tree(build_work);
}

static const char *build_workspace(void)
{
    if (build_work)
        return build_work;

    const char *cache = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    char *base;
    if (cache && *cache == '/')
        base = copy_string(cache);
    else if (home && *home == '/')
        base = path_join(home, ".cache");
    else
        return temp_directory();

    char *directory = path_join(base, "pkgr/builds");
    free(base);
    run_tool((char *[]){"mkdir", "-p", "--", directory, NULL}, NULL, STDERR_FILENO);
    char *canonical = realpath(directory, NULL);
    if (!canonical)
        syserror("resolve", directory);
    char *work = path_join(canonical, "build.XXXXXX");
    if (!mkdtemp(work))
        syserror("create build directory", work);
    free(canonical);
    free(directory);

    build_work = work;
    if (atexit(cleanup_build) != 0) {
        cleanup_build();
        fail("cannot register build cleanup");
    }
    return build_work;
}

static bool is_lunarix(void)
{
    FILE *release = fopen("/etc/os-release", "r");
    if (!release)
        return false;

    char *line = NULL;
    size_t capacity = 0;
    bool lunarix = false;
    while (getline(&line, &capacity, release) >= 0) {
        line[strcspn(line, "\n")] = '\0';
        if (!strcmp(line, "ID=lunarix") || !strcmp(line, "ID=\"lunarix\"") ||
            !strcmp(line, "ID='lunarix'")) {
            lunarix = true;
            break;
        }
    }
    free(line);
    fclose(release);
    return lunarix;
}

static void ensure_dependencies(const char *bootstrap, char *const *depends, size_t count,
                                bool lunarix, bool assume_yes)
{
    if (!bootstrap && !count)
        return;

    struct database db = db_open("/", false);
    const char *missing = NULL;
    for (size_t i = 0; i < count; ++i) {
        struct package_requirement requirement = pkg_requirement(depends[i]);
        if (bootstrap && !strcmp(bootstrap, requirement.name))
            bootstrap = NULL;
        if (!db_satisfies(db, requirement))
            missing = depends[i];
    }
    if (bootstrap && !db_satisfies(db, pkg_requirement(bootstrap)))
        missing = bootstrap;
    db_close(db);
    if (!missing)
        return;
    if (!lunarix)
        fail("build dependency %s is missing from pkgr's database; automatic installation requires Lunarix", missing);
    if (!assume_yes && !needs_confirmation(false))
        fail("missing build dependency %s; rerun with -y to allow installation without a terminal", missing);

    char **command = grow_array(NULL, count + 7, sizeof(*command));
    size_t offset = 0;
    command[offset++] = "/usr/bin/sudo";
    command[offset++] = "/usr/bin/pkgr";
    if (assume_yes)
        command[offset++] = "--yes";
    command[offset++] = "install";
    command[offset++] = "--needed";
    if (count) {
        memcpy(command + offset, depends, count * sizeof(*depends));
        offset += count;
    }
    if (bootstrap)
        command[offset++] = (char *)bootstrap;
    command[offset] = NULL;
    fputs("Resolving build dependencies...\n", stderr);
    run_tool(command, NULL, STDERR_FILENO);
    free(command);
}

static void run_builder(const char *directory, const char *launcher, const char *stage,
                        char *const args[])
{
    char *preamble[] = {
        "sh", "-c", "cd \"$1\" || exit; if [ -n \"$2\" ]; then export DESTDIR=\"$2\"; fi; shift 2; exec \"$@\"",
        "pkgr", (char *)directory, (char *)stage
    };
    size_t offset = sizeof(preamble) / sizeof(*preamble);
    size_t count = 0;
    while (args[count])
        ++count;
    char **command = grow_array(NULL, offset + count + 2, sizeof(*command));
    memcpy(command, preamble, sizeof(preamble));
    if (launcher)
        command[offset++] = (char *)launcher;
    memcpy(command + offset, args, (count + 1) * sizeof(*command));
    run_tool(command, NULL, STDERR_FILENO);
    free(command);
}

static bool source_file(const char *directory, const char *name)
{
    char *path = path_join(directory, name);
    struct stat status;
    bool regular = stat(path, &status) == 0 && S_ISREG(status.st_mode);
    free(path);
    return regular;
}

static void build_project(const char *directory, const char *launcher, const char *stage,
                          char *build)
{
    if (source_file(directory, "CMakeLists.txt")) {
        run_builder(directory, launcher, "", (char *[]){"cmake", "-S", ".", "-B", build,
                    "-DCMAKE_INSTALL_PREFIX=/usr", "-DCMAKE_BUILD_TYPE=Release", NULL});
        run_builder(directory, launcher, "", (char *[]){"cmake", "--build", build, NULL});
        run_builder(directory, launcher, stage, (char *[]){"cmake", "--install", build, NULL});
    } else if (source_file(directory, "meson.build")) {
        run_builder(directory, launcher, "", (char *[]){"meson", "setup", "--prefix", "/usr",
                    "--buildtype", "release", build, ".", NULL});
        run_builder(directory, launcher, "", (char *[]){"meson", "compile", "-C", build, NULL});
        run_builder(directory, launcher, stage, (char *[]){"meson", "install", "-C", build, NULL});
    } else if (source_file(directory, "Makefile") || source_file(directory, "makefile") ||
               source_file(directory, "GNUmakefile")) {
        char *destdir;
        if (asprintf(&destdir, "DESTDIR=%s", stage) < 0)
            fail("out of memory");
        run_builder(directory, launcher, "", (char *[]){"make", "PREFIX=/usr", NULL});
        run_builder(directory, launcher, stage,
                    (char *[]){"make", "PREFIX=/usr", destdir, "install", NULL});
        free(destdir);
    } else if (source_file(directory, "Cargo.toml")) {
        char *prefix = path_join(stage, "usr");
        char *locked = source_file(directory, "Cargo.lock") ? "--locked" : NULL;
        run_builder(directory, launcher, "", (char *[]){"cargo", "install", "--path", ".",
                    "--root", prefix, "--target-dir", build, "--no-track", locked, NULL});
        free(prefix);
    } else {
        fail("no supported build files in %s; use Make, CMake, Meson, Cargo, or a pkgr recipe", directory);
    }
}

static char *source_version(char *directory, bool git, const char *work)
{
    char *dotgit = path_join(directory, ".git");
    bool checkout = git || access(dotgit, F_OK) == 0;
    free(dotgit);
    if (!checkout)
        return copy_string("0");

    char *path = path_join(work, "version");
    FILE *output = fopen(path, "w+");
    if (!output)
        syserror("create", path);
    run_tool((char *[]){"git", "-C", directory, "describe", "--tags", "--always", "--abbrev=12",
                       "--dirty", NULL}, NULL, fileno(output));
    rewind(output);
    char *version = NULL;
    size_t capacity = 0;
    if (getline(&version, &capacity, output) < 0)
        fail("cannot read the Git version for %s", directory);
    fclose(output);
    free(path);
    version[strcspn(version, "\n")] = '\0';
    if (!valid_token(version))
        fail("Git version '%s' needs an explicit package recipe", version);
    return version;
}

static char *build_directory(char *directory, const char *url, bool git, bool lunarix,
                             bool assume_yes)
{
    char *work = path_join(build_workspace(), "work");
    char *stage = path_join(work, "stage");
    if (mkdir(work, 0700) != 0 || mkdir(stage, 0755) != 0)
        syserror("create build stage", stage);

    bool recipe = source_file(directory, "package.info");
    if (recipe && !source_file(directory, "build.sh"))
        fail("a pkgr recipe in %s needs both package.info and build.sh", directory);
    char *manifest = path_join(recipe ? directory : work, "package.info");
    struct package metadata = {0};
    if (recipe) {
        FILE *stream = fopen(manifest, "r");
        if (!stream)
            syserror("open", manifest);
        pkg_parse_recipe(stream, &metadata);
        fclose(stream);
    }
    ensure_dependencies(lunarix ? "base-devel" : NULL, metadata.build_depends,
                        metadata.build_dependency_count, lunarix, assume_yes);
    pkg_free(&metadata);
    const char *launcher = lunarix ? "/usr/bin/lunarix-devel" : NULL;
    if (launcher && access(launcher, X_OK) != 0)
        fail("base-devel is installed without %s", launcher);

    if (recipe) {
        char *script = path_join(directory, "build.sh");
        run_builder(directory, launcher, "", (char *[]){"/bin/sh", script, stage, work, NULL});
        free(script);
    } else {
        char *location = copy_string(url ? url : directory);
        char *name = basename(location);
        if (url && has_suffix(name, ".git"))
            name[strlen(name) - 4] = '\0';
        if (!valid_token(name))
            fail("source name '%s' needs an explicit package recipe", name);
        char *version = source_version(directory, git, work);
        struct utsname system;
        if (uname(&system) != 0)
            syserror("read", "machine architecture");
        FILE *out = fopen(manifest, "w");
        if (!out)
            syserror("create", manifest);
        struct package package = {.name = name, .version = version, .arch = system.machine};
        char *toolchain[] = {"base-devel"};
        if (launcher) {
            package.depends = toolchain;
            package.dependency_count = 1;
        }
        pkg_write(out, &package, false);
        if (fclose(out) != 0)
            syserror("write", manifest);
        free(version);
        free(location);

        char *build = path_join(work, "build");
        build_project(directory, launcher, stage, build);
        free(build);
    }
    char *archive = pkg_pack(manifest, stage);
    free(manifest);
    free(stage);
    free(work);
    return archive;
}

static char *resolve_local(const char *source)
{
    char *directory = realpath(source, NULL);
    if (!directory && errno == ENOENT && valid_token(source)) {
        const char *recipes = getenv("PKGR_RECIPES");
        char *path = path_join(recipes && *recipes ? recipes : "packages", source);
        directory = realpath(path, NULL);
        if (!directory && errno == ENOENT && (!recipes || !*recipes)) {
            free(path);
            path = path_join("/usr/share/pkgr/recipes", source);
            directory = realpath(path, NULL);
        }
        free(path);
    }
    if (!directory)
        syserror("resolve source", source);
    return directory;
}

char *build_source(int argc, char **argv, bool assume_yes)
{
    if (geteuid() == 0)
        fail("run source builds as a regular user, then install the resulting archive");
    bool lunarix = is_lunarix();
    char *source = argv[0];
    char *expanded_url = NULL;
    if (!strncmp(source, "github.com/", sizeof("github.com/") - 1)) {
        if (asprintf(&expanded_url, "https://%s", source) < 0)
            fail("out of memory");
        source = expanded_url;
    }
    bool git = !strncmp(source, "https://", 8) || !strncmp(source, "ssh://", 6) ||
               !strncmp(source, "file://", 7);
    if (!git) {
        if (argc != 1)
            fail("a local source directory takes one argument");
        char *directory = resolve_local(source);
        char *archive = build_directory(directory, NULL, false, lunarix, assume_yes);
        free(directory);
        return archive;
    }
    if (argc == 3 && (!*argv[2] || argv[2][0] == '-'))
        fail("invalid Git revision");

    if (lunarix && access("/usr/bin/git", X_OK) != 0)
        ensure_dependencies("git", NULL, 0, lunarix, assume_yes);
    char *checkout = path_join(build_workspace(), "source");
    run_tool((char *[]){"git", "clone", "--", source, checkout, NULL}, NULL, STDERR_FILENO);
    if (argc == 3)
        run_tool((char *[]){"git", "-C", checkout, "checkout", "--detach", argv[2], "--", NULL},
                 NULL, STDERR_FILENO);

    char *path = path_join(checkout, argc >= 2 ? argv[1] : ".");
    char *directory = realpath(path, NULL);
    if (!directory)
        syserror("resolve source", path);
    size_t prefix = strlen(checkout);
    if (strncmp(directory, checkout, prefix) || (directory[prefix] && directory[prefix] != '/'))
        fail("source directory is outside the Git checkout");
    char *archive = build_directory(directory, !strcmp(directory, checkout) ? source : NULL,
                                    true, lunarix, assume_yes);
    free(directory);
    free(path);
    free(checkout);
    free(expanded_url);
    return archive;
}
