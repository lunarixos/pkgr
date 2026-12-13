#include "pkgr.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <getopt.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

static bool progress_active;

static void finish_progress_line(void)
{
    if (progress_active) {
        fputc('\n', stderr);
        progress_active = false;
    }
}

_Noreturn void fail(const char *format, ...)
{
    finish_progress_line();
    va_list args;
    va_start(args, format);
    fputs("pkgr: ", stderr);
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    va_end(args);
    exit(1);
}

_Noreturn void syserror(const char *operation, const char *path)
{
    fail("%s %s: %s", operation, path, strerror(errno));
}

char *copy_string(const char *value)
{
    char *result = strdup(value);
    if (!result)
        fail("out of memory");
    return result;
}

void *grow_array(void *array, size_t count, size_t size)
{
    if (count > SIZE_MAX / size)
        fail("array is too large");
    void *result = realloc(array, count * size);
    if (!result)
        fail("out of memory");
    return result;
}

char *path_join(const char *base, const char *name)
{
    char *path;
    size_t length = strlen(base);
    const char *separator = length && base[length - 1] == '/' ? "" : "/";
    if (asprintf(&path, "%s%s%s", base, separator, name) < 0)
        fail("out of memory");
    return path;
}

static int remove_entry(const char *path, const struct stat *status, int type,
                        struct FTW *entry)
{
    (void)status;
    (void)type;
    (void)entry;
    return remove(path);
}

void remove_tree(const char *path)
{
    if (path && nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS) < 0)
        fprintf(stderr, "pkgr: clean %s: %s\n", path, strerror(errno));
}

static char *command_temp;

static void cleanup_command(void)
{
    remove_tree(command_temp);
}

const char *temp_directory(void)
{
    if (!command_temp) {
        command_temp = copy_string("/tmp/pkgr-command.XXXXXX");
        if (!mkdtemp(command_temp))
            syserror("create", command_temp);
        if (atexit(cleanup_command) != 0)
            fail("cannot register temporary directory cleanup");
    }
    return command_temp;
}

static pid_t start_tool(char *const args[], char *const fallback[], int output, int errors)
{
    pid_t child = fork();
    if (child < 0)
        syserror("fork", args[0]);
    if (child == 0) {
        if (dup2(errors, STDERR_FILENO) >= 0 && dup2(output, STDOUT_FILENO) >= 0) {
            execvp(args[0], args);
            if (errno == ENOENT && fallback)
                execvp(fallback[0], fallback);
        }
        dprintf(STDERR_FILENO, "pkgr: run %s: %s\n", args[0], strerror(errno));
        _exit(127);
    }
    return child;
}

static void wait_tool(pid_t child, const char *name)
{
    int status;
    while (waitpid(child, &status, 0) < 0)
        if (errno != EINTR)
            syserror("wait for", name);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        fail("%s failed", name);
}

void run_tool(char *const args[], char *const fallback[], int output)
{
    wait_tool(start_tool(args, fallback, output, STDERR_FILENO), args[0]);
}

void sync_fd(int fd, const char *path)
{
    if (fsync(fd) != 0)
        syserror("sync", path);
}

bool has_suffix(const char *str, const char *suffix)
{
    size_t length = strlen(str), ending = strlen(suffix);
    return length >= ending && !strcmp(str + length - ending, suffix);
}

bool interactive_output(void)
{
    return isatty(STDERR_FILENO);
}

static int progress_width(void)
{
    const char *term = getenv("TERM");
    struct winsize window;
    if (!interactive_output() || !term || !strcmp(term, "dumb") ||
        ioctl(STDERR_FILENO, TIOCGWINSZ, &window) != 0 || window.ws_col < 40)
        return 0;
    return window.ws_col - 1;
}

void draw_progress(struct progress_line *progress, int percent)
{
    if (!progress || !progress->animated || percent == progress->percent)
        return;
    int width = progress_width();
    if (!width) {
        finish_progress_line();
        progress->animated = false;
        return;
    }
    progress->percent = percent;
    progress_active = true;
    bool color = !getenv("NO_COLOR");
    int bar = width < 58 ? width / 5 : width / 3;
    if (bar > 48)
        bar = 48;
    int label = width - bar - 9;
    int filled = percent * bar / 100;
    char meter[49];
    for (int i = 0; i < bar; ++i)
        meter[i] = i < filled ? '=' : i == filled && percent > 0 ? '>' : '-';
    meter[bar] = '\0';
    fprintf(stderr, "\r\033[2K%s%-*.*s%s  [%s%s%s] %3d%%", color ? "\033[1m" : "",
            label, label, progress->label, color ? "\033[0m" : "", color ? "\033[36m" : "",
            meter, color ? "\033[0m" : "", percent);
    if (percent == 100)
        finish_progress_line();
}

struct progress_line start_progress(const char *label)
{
    struct progress_line progress = {label, -1, progress_width() != 0};
    if (progress.animated)
        draw_progress(&progress, 0);
    else if (interactive_output())
        fprintf(stderr, "%s\n", label);
    return progress;
}

static void download_message(struct progress_line *progress, const char *message)
{
    const char *number = message + strspn(message, " \t#");
    char *end;
    double percent = strtod(number, &end);
    if (end != number && *end == '%' && !end[1] && percent >= 0 && percent <= 100) {
        if (percent < 100)
            draw_progress(progress, (int)percent);
        return;
    }
    if (!message[strspn(message, " \t#=-oO")])
        return;
    const char *error = strstr(message, "curl:");
    finish_progress_line();
    fprintf(stderr, "%s\n", error ? error : message);
}

void run_download(char *const args[], char *const fallback[], const char *label)
{
    if (!label || !interactive_output()) {
        run_tool(args, fallback, STDERR_FILENO);
        return;
    }
    int channel[2];
    if (pipe2(channel, O_CLOEXEC) != 0)
        syserror("open progress pipe for", args[0]);
    FILE *meter = fdopen(channel[0], "r");
    if (!meter)
        syserror("open progress stream for", args[0]);
    struct progress_line progress = start_progress(label);
    pid_t child = start_tool(args, fallback, STDERR_FILENO, channel[1]);
    close(channel[1]);

    char message[PATH_MAX + 256];
    size_t length = 0;
    for (int ch; (ch = fgetc(meter)) != EOF;) {
        if (ch == '\r' || ch == '\n' || length == sizeof(message) - 1) {
            message[length] = '\0';
            if (length)
                download_message(&progress, message);
            length = 0;
        }
        if (ch != '\r' && ch != '\n')
            message[length++] = (char)ch;
    }
    message[length] = '\0';
    if (length)
        download_message(&progress, message);
    fclose(meter);
    wait_tool(child, args[0]);
    draw_progress(&progress, 100);
}

bool needs_confirmation(bool assume_yes)
{
    return !assume_yes && interactive_output() && isatty(STDIN_FILENO);
}

bool confirm_changes(const char *question)
{
    char *line = NULL;
    size_t capacity = 0;
    bool confirmed = false;
    for (;;) {
        fprintf(stderr, "%s [Y/n] ", question);
        if (getline(&line, &capacity, stdin) < 0) {
            fputc('\n', stderr);
            break;
        }
        char *answer = line;
        while (isspace((unsigned char)*answer))
            ++answer;
        size_t length = strlen(answer);
        while (length && isspace((unsigned char)answer[length - 1]))
            answer[--length] = '\0';
        if (!length || !strcasecmp(answer, "y") || !strcasecmp(answer, "yes")) {
            confirmed = true;
            break;
        }
        if (!strcasecmp(answer, "n") || !strcasecmp(answer, "no"))
            break;
        fputs("Enter y or n.\n", stderr);
    }
    if (!confirmed)
        fputs("Cancelled.\n", stderr);
    free(line);
    return confirmed;
}

static const char *const usage =
    "Usage: pkgr [--root DIR] [--repo LOCATION] COMMAND [ARGS]\n"
    "\n"
    "Commands:\n"
    "  pack MANIFEST STAGE       Package a staged filesystem into the current directory\n"
    "  build DIRECTORY           Build and package a project or recipe\n"
    "  build URL [DIR [REF]]     Build a project from a Git checkout\n"
    "  install NAME|FILE ...     Install packages from a repository or files\n"
    "  install --build SOURCE    Build and install; Git sources accept [DIR [REF]]\n"
    "  index DIRECTORY           Write a binary repository index to stdout\n"
    "  sync                      Refresh the signed remote repository index\n"
    "  upgrade NAME|FILE         Upgrade one installed package\n"
    "  upgrade --all             Upgrade installed packages from the selected repository\n"
    "  upgrade pkgr              Upgrade pkgr from its official GitHub release\n"
    "  search [TEXT]             Search the selected package repository\n"
    "  remove NAME               Remove an installed package\n"
    "  info NAME|FILE            Show an installed package or local archive\n"
    "  list                      List installed packages\n"
    "  adopt FILE                Register matching files from a trusted archive\n"
    "  recover                   Recover an interrupted package transaction\n"
    "\n"
    "Source builds on Lunarix install missing recipe build dependencies and base-devel.\n"
    "\n"
    "Options:\n"
    "  -r, --root DIR            Installation root (default /)\n"
    "  -R, --repo LOCATION       Local directory or HTTPS repository (overrides PKGR_REPO and\n"
    "                            <root>/usr/share/pkgr/repo)\n"
    "  -y, --yes                 Skip confirmation for package changes\n"
    "                            Also accepted after build, install, upgrade, or remove\n"
    "  -h, --help                Show help\n"
    "  -v, --version             Show the version\n";

static int usage_error(const char *message)
{
    fprintf(stderr, "pkgr: %s\nTry 'pkgr --help'.\n", message);
    return 2;
}

static bool yes_option(const char *argument)
{
    return !strcmp(argument, "-y") || !strcmp(argument, "--yes");
}

static char *repository_path(const char *root, const char *configured)
{
    if (configured && *configured)
        return copy_string(configured);
    return path_join(root, DEFAULT_REPO);
}

static char *configured_repository(const char *root)
{
    char *path = path_join(root, "etc/pkgr/repository");
    FILE *stream = fopen(path, "r");
    if (!stream && errno != ENOENT)
        syserror("open repository configuration", path);
    free(path);
    if (!stream)
        return NULL;
    char *url = NULL;
    size_t capacity = 0;
    ssize_t length = getline(&url, &capacity, stream);
    if (ferror(stream))
        syserror("read", "repository configuration");
    fclose(stream);
    if (length > 0 && url[length - 1] == '\n')
        url[--length] = '\0';
    if (length <= 0 || memchr(url, 0, (size_t)length) || strpbrk(url, "\r\t "))
        fail("invalid repository configuration");
    return url;
}

static void deploy_boot(const char *root)
{
    if (strcmp(root, "/") || access("/etc/lunarix/boot.conf", F_OK) != 0)
        return;
    if (interactive_output())
        fputs("Updating boot files...\n", stderr);
    run_tool((char *[]) { "/usr/sbin/lunarix-boot-update", NULL }, NULL, STDERR_FILENO);
}


static void prepare_system(const char *root)
{
    char helper[] = "/usr/libexec/lunarix/desktop-session";
    struct stat root_status, init_root;

    if (strcmp(root, "/") || geteuid() != 0 ||
        access("/etc/lunarix/boot.conf", F_OK) != 0 ||
        access(helper, X_OK) != 0 ||
        stat("/", &root_status) != 0 || stat("/proc/1/root", &init_root) != 0 ||
        root_status.st_dev != init_root.st_dev || root_status.st_ino != init_root.st_ino)
        return;
    run_tool((char *[]) { helper, NULL }, NULL, STDERR_FILENO);
}

int main(int argc, char **argv)
{
    static const struct option options[] = {
        {"root", required_argument, NULL, 'r'},
        {"repo", required_argument, NULL, 'R'},
        {"yes", no_argument, NULL, 'y'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'v'},
        {0, 0, NULL, 0},
    };
    const char *root = "/";
    const char *repo = getenv("PKGR_REPO");
    bool explicit_repo = false, explicit_root = false, assume_yes = false;
    int opt;
    while ((opt = getopt_long(argc, argv, "+r:R:yhv", options, NULL)) != -1) {
        switch (opt) {
        case 'r':
            root = optarg;
            explicit_root = true;
            break;
        case 'R':
            if (!*optarg)
                return usage_error("repository path cannot be empty");
            repo = optarg;
            explicit_repo = true;
            break;
        case 'y':
            assume_yes = true;
            break;
        case 'h':
            fputs(usage, stdout);
            return 0;
        case 'v':
            puts("pkgr " PKGR_VERSION);
            return 0;
        default:
            return 2;
        }
    }

    if (optind == argc)
        return usage_error("a command is required");
    const char *command = argv[optind++];
    int count = argc - optind;
    char **args = argv + optind;
    bool install = !strcmp(command, "install");
    bool upgrade = !strcmp(command, "upgrade");
    bool remove = !strcmp(command, "remove");
    bool source_build = !strcmp(command, "build");
    if (install || upgrade || remove || source_build) {
        if (count && yes_option(args[0])) {
            assume_yes = true;
            ++args;
            --count;
        }
        if (count > 1 && yes_option(args[count - 1])) {
            assume_yes = true;
            --count;
        }
    }
    if (install && count && strcmp(args[0], "--build")) {
        int targets = 0;
        for (int i = 0; i < count; ++i) {
            if (yes_option(args[i]))
                assume_yes = true;
            else
                args[targets++] = args[i];
        }
        count = targets;
    }
    if (!strcmp(command, "help") ||
        (count == 1 && (!strcmp(args[0], "-h") || !strcmp(args[0], "--help")))) {
        fputs(usage, stdout);
        return 0;
    }
    if (!strcmp(command, "pack")) {
        if (count != 2)
            return usage_error("pack requires a manifest and stage directory");
        char *result = pkg_pack(args[0], args[1]);
        puts(result);
        free(result);
        return 0;
    }
    if (source_build) {
        if (count < 1 || count > 3)
            return usage_error("build requires DIRECTORY or URL [DIR [REF]]");
        char *result = build_source(count, args, assume_yes);
        puts(result);
        free(result);
        return 0;
    }
    if (!strcmp(command, "index")) {
        if (count != 1)
            return usage_error("index requires a repository directory");
        repo_index(args[0]);
        return 0;
    }
    if (!strcmp(command, "recover")) {
        if (count)
            return usage_error("recover takes no arguments");
        struct database db = db_open(root, false);
        db_close(db);
        return 0;
    }
    if (!strcmp(command, "adopt")) {
        if (count != 1)
            return usage_error("adopt takes one archive");
        struct database db = db_open(root, true);
        db_adopt(db, args[0]);
        db_close(db);
        return 0;
    }

    if (!strcmp(command, "list")) {
        if (count != 0)
            return usage_error("list takes no arguments");
        struct database db = db_open(root, false);
        db_list(db);
        db_close(db);
        return 0;
    }


    bool needed = install && count && !strcmp(args[0], "--needed");
    if (needed) {
        ++args;
        --count;
        if (!count)
            return usage_error("install --needed requires at least one package");
        for (int i = 0; i < count; ++i)
            (void)pkg_requirement(args[i]);
    } else if (install && count && strcmp(args[0], "--build")) {
        for (int i = 0; i < count; ++i)
            if (args[i][0] == '-')
                return usage_error("invalid install option or package name");
    }
    bool named_install = install && !needed && count > 0;
    bool any_name = false;
    for (int i = 0; i < count; ++i) {
        bool name = package_name_arg(args[i]);
        named_install = named_install && name;
        any_name = any_name || name;
    }
    if (named_install && !explicit_root && geteuid() != 0 && !repo &&
        access("/etc/lunarix", F_OK) == 0) {
        char **sudo_args = grow_array(NULL, (size_t)count + 5, sizeof(*sudo_args));
        size_t offset = 0;
        sudo_args[offset++] = "sudo";
        sudo_args[offset++] = "/usr/bin/pkgr";
        if (assume_yes)
            sudo_args[offset++] = "--yes";
        sudo_args[offset++] = "install";
        memcpy(sudo_args + offset, args, (size_t)count * sizeof(*args));
        sudo_args[offset + count] = NULL;
        execv("/usr/bin/sudo", sudo_args);
        syserror("execute", "/usr/bin/sudo");
    }

    char *configured = repo && *repo ? NULL : configured_repository(root);
    if (configured)
        repo = configured;
    if (!strcmp(command, "sync")) {
        if (count || !repo || !repo_is_remote(repo))
            return usage_error("sync requires an HTTPS repository set by --repo or PKGR_REPO");
        repo_sync(root, repo);
        free(configured);
        return 0;
    }
    if (!strcmp(command, "search")) {
        if (count > 1)
            return usage_error("search takes at most one filter");
        char *directory = repository_path(root, repo);
        if (repo_is_remote(directory))
            remote_search(root, directory, count ? args[0] : "");
        else
            repo_search(directory, count ? args[0] : "");
        free(directory);
        free(configured);
        return 0;
    }

    bool info = !strcmp(command, "info");
    if (!install && !upgrade && !remove && !info)
        return usage_error("unknown command");

    bool build = install && count && !strcmp(args[0], "--build");
    if (build && (count < 2 || count > 4))
        return usage_error("install --build requires DIRECTORY or URL [DIR [REF]]");
    if (!build && (count == 0 || (!install && count != 1)))
        return usage_error("expected one package name or file");
    if (info && (strchr(args[0], '/') || has_suffix(args[0], PACKAGE_SUFFIX))) {
        struct package pkg = {0};
        pkg_read(args[0], &pkg, -1, true);
        pkg_print(&pkg);
        pkg_free(&pkg);
        free(configured);
        return 0;
    }

    bool confirm = needs_confirmation(assume_yes);
    if (build && interactive_output())
        fprintf(stderr, "Building %s...\n", args[1]);
    char *artifact = build ? build_source(count - 1, args + 1, assume_yes) : NULL;
    int result = 0;
    if (install || upgrade) {
        const char *target = artifact ? artifact : args[0];
        bool all = upgrade && !strcmp(target, "--all");
        bool by_name = !artifact && package_name_arg(target);
        bool batch = install && !build && count > 1;
        bool from_release = upgrade && !strcmp(target, "pkgr") && !explicit_repo;
        char *directory = repository_path(root, repo);
        if ((needed || all || (batch ? any_name : by_name)) && !from_release && repo_is_remote(directory))
            repo_sync(root, directory);
        struct database db = db_open(root, install);
        bool proceed;
        if (needed)
            proceed = install_requirements(db, root, directory, args, (size_t)count, confirm);
        else if (batch)
            proceed = install_packages(db, root, directory, args, (size_t)count, confirm);
        else if (upgrade && (all || by_name))
            proceed = upgrade_packages(db, root, directory, all ? NULL : target, from_release, confirm);
        else
            proceed = install_package(db, root, directory, by_name ? target : NULL,
                                      by_name ? NULL : target, upgrade, confirm);
        if (needed && !proceed)
            result = 1;
        if (upgrade && proceed)
            deploy_boot(root);
        db_close(db);
        if (proceed)
            prepare_system(root);
        free(directory);
    } else {
        struct database db = db_open(root, false);
        if (remove)
            db_remove(db, args[0], confirm);
        else
            db_info(db, args[0]);
        db_close(db);
    }
    free(artifact);
    free(configured);
    return result;
}
