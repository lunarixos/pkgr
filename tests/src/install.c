#include "pkgr.h"

#include <stdlib.h>
#include <string.h>

struct install_target {
    char *name;
    const char *archive;
};

struct install_plan {
    struct database db;
    const char *root;
    const char *repo;
    FILE *remote;
    struct local_repository *local;
    struct package_change *entries;
    size_t count;
    struct install_target *targets;
    size_t target_count;
    const struct package_requirement *requirements;
    size_t requirement_count;
};

struct dependency {
    const char *name;
    const struct dependency *parent;
};

static char *find_archive(struct install_plan *plan, struct package_requirement requirement,
                          const char *newer_than)
{
    if (repo_is_remote(plan->repo)) {
        if (!plan->remote)
            plan->remote = remote_open(plan->db, plan->root, plan->repo);
        return remote_find(plan->db, plan->remote, plan->repo, requirement, newer_than);
    }
    if (!plan->local)
        plan->local = repo_open(plan->repo);
    return repo_find(plan->local, plan->repo, requirement, newer_than);
}

static const struct package_change *planned(const struct install_plan *plan, const char *name)
{
    for (size_t i = 0; i < plan->count; ++i)
        if (!strcmp(plan->entries[i].name, name))
            return &plan->entries[i];
    return NULL;
}

static const char *explicit_archive(const struct install_plan *plan, const char *name)
{
    for (size_t i = 0; i < plan->target_count; ++i)
        if (!strcmp(plan->targets[i].name, name))
            return plan->targets[i].archive;
    return NULL;
}

bool package_name_arg(const char *argument)
{
    return valid_token(argument) && !has_suffix(argument, PACKAGE_SUFFIX);
}

static struct package_requirement required_version(const struct install_plan *plan,
                                                   struct package_requirement dependency)
{
    for (size_t i = 0; i < plan->requirement_count; ++i) {
        struct package_requirement requested = plan->requirements[i];
        if (strcmp(requested.name, dependency.name) || !requested.version)
            continue;
        if (!dependency.version || (dependency.minimum &&
            (!requested.minimum || strverscmp(requested.version, dependency.version) > 0)))
            return requested;
    }
    return dependency;
}

static void plan_package(struct install_plan *plan, const char *expression, char *path,
                         bool upgrade, const struct dependency *parent, size_t depth)
{
    if (depth > 128)
        fail("dependency chain is too deep at %s", expression);
    struct package_requirement requirement = {0};
    if (expression)
        requirement = pkg_requirement(expression);
    if (parent) {
        struct package_requirement requested = required_version(plan, requirement);
        const struct package_change *change = planned(plan, requirement.name);
        if (change) {
            if (!pkg_satisfies(requirement, change->version))
                fail("%s requires %s, but %s is selected", parent->name, expression, change->version);
            return;
        }
        const char *archive = explicit_archive(plan, requirement.name);
        struct package installed = {0};
        bool exists = db_installed(plan->db, requirement.name, &installed);
        if (!archive && exists && pkg_satisfies(requirement, installed.version) &&
            pkg_satisfies(requested, installed.version)) {
            pkg_free(&installed);
            return;
        }
        for (const struct dependency *dep = parent; dep; dep = dep->parent)
            if (!strcmp(dep->name, requirement.name))
                fail("dependency cycle involving %s", requirement.name);

        path = archive ? copy_string(archive) : find_archive(plan, requested, installed.version);
        if (!path)
            fail("%s requires %s, but %s is installed", parent->name, expression, installed.version);
        pkg_free(&installed);
        upgrade = exists;
    }

    if (!path)
        path = find_archive(plan, requirement, NULL);
    struct package pkg = {0}, before = {0};
    pkg_read(path, &pkg, -1, true);
    if (expression && strcmp(requirement.name, pkg.name))
        fail("expected %s but archive contains %s", requirement.name, pkg.name);
    if (parent && !pkg_satisfies(requirement, pkg.version))
        fail("%s requires %s, but %s is selected", parent->name, expression, pkg.version);
    db_check_install(plan->db, &pkg, &before, upgrade);

    struct dependency current = { pkg.name, parent };
    for (size_t i = 0; i < pkg.dependency_count; ++i)
        plan_package(plan, pkg.depends[i], NULL, false, &current, depth + 1);

    plan->entries = grow_array(plan->entries, plan->count + 1, sizeof(*plan->entries));
    plan->entries[plan->count++] = (struct package_change){
        .name = copy_string(pkg.name), .path = path, .version = copy_string(pkg.version),
        .previous_version = upgrade ? copy_string(before.version) : NULL, .upgrade = upgrade
    };
    pkg_free(&before);
    pkg_free(&pkg);
}

static int compare_changes(const void *left, const void *right)
{
    const struct package_change *a = left;
    const struct package_change *b = right;
    return strcmp(a->name, b->name);
}

static bool apply_plan(struct install_plan *plan, bool confirm)
{
    if (plan->remote)
        fclose(plan->remote);
    repo_close(plan->local);

    if (interactive_output() && plan->count) {
        for (size_t i = 0; i < plan->count; ++i) {
            const struct package_change *change = &plan->entries[i];
            if (change->upgrade)
                fprintf(stderr, "  Upgrade %s %s -> %s\n", change->name,
                        change->previous_version, change->version);
            else
                fprintf(stderr, "  Install %s %s\n", change->name, change->version);
        }
    }
    bool proceed = !plan->count || !confirm || confirm_changes("Apply these changes?");
    if (proceed)
        db_apply(plan->db, plan->entries, plan->count);
    for (size_t i = 0; i < plan->count; ++i) {
        free(plan->entries[i].path);
        free(plan->entries[i].name);
        free(plan->entries[i].version);
        free(plan->entries[i].previous_version);
    }
    free(plan->entries);
    return proceed;
}

static void add_target(struct install_plan *plan, const char *argument)
{
    const char *archive = NULL;
    const char *name = argument;
    struct package pkg = {0};
    if (!package_name_arg(argument)) {
        archive = argument;
        pkg_read(archive, &pkg, -1, true);
        struct package installed = {0};
        db_check_install(plan->db, &pkg, &installed, false);
        pkg_free(&installed);
        name = pkg.name;
    }

    for (size_t i = 0; i < plan->target_count; ++i) {
        struct install_target *target = &plan->targets[i];
        if (strcmp(name, target->name))
            continue;
        if (archive && target->archive && strcmp(archive, target->archive))
            fail("multiple archives requested for %s", name);
        if (archive)
            target->archive = archive;
        pkg_free(&pkg);
        return;
    }
    plan->targets[plan->target_count++] = (struct install_target){copy_string(name), archive};
    pkg_free(&pkg);
}

bool install_packages(struct database db, const char *root, const char *repo,
                      char *const *targets, size_t count, bool confirm)
{
    if (db.dir < 0)
        fail("no packages installed in this root");
    struct install_plan plan = { .db = db, .root = root, .repo = repo };
    plan.targets = grow_array(NULL, count, sizeof(*plan.targets));
    for (size_t i = 0; i < count; ++i)
        add_target(&plan, targets[i]);

    for (size_t i = 0; i < plan.target_count; ++i) {
        const struct install_target *target = &plan.targets[i];
        if (planned(&plan, target->name))
            continue;
        struct package installed = {0};
        if (!target->archive && db_installed(db, target->name, &installed)) {
            printf("%s %s is already installed\n", installed.name, installed.version);
            pkg_free(&installed);
            continue;
        }
        plan_package(&plan, target->name, target->archive ? copy_string(target->archive) : NULL,
                     false, NULL, 0);
    }
    for (size_t i = 0; i < plan.target_count; ++i)
        free(plan.targets[i].name);
    free(plan.targets);
    if (plan.count > 1)
        qsort(plan.entries, plan.count, sizeof(*plan.entries), compare_changes);
    return apply_plan(&plan, confirm);
}

bool install_requirements(struct database db, const char *root, const char *repo,
                          char *const *requirements, size_t count, bool confirm)
{
    struct package_requirement *checks = grow_array(NULL, count, sizeof(*checks));
    for (size_t i = 0; i < count; ++i)
        checks[i] = pkg_requirement(requirements[i]);

    struct install_plan plan = {
        .db = db, .root = root, .repo = repo, .requirements = checks, .requirement_count = count
    };
    const struct dependency parent = { "build dependencies", NULL };
    for (size_t i = 0; i < count; ++i)
        plan_package(&plan, requirements[i], NULL, false, &parent, 0);

    free(checks);
    if (plan.count > 1)
        qsort(plan.entries, plan.count, sizeof(*plan.entries), compare_changes);
    return apply_plan(&plan, confirm);
}

bool install_package(struct database db, const char *root, const char *repo,
                     const char *name, const char *path, bool upgrade, bool confirm)
{
    if (db.dir < 0)
        fail("no packages installed in this root");
    struct install_plan plan = { .db = db, .root = root, .repo = repo };
    plan_package(&plan, name, path ? copy_string(path) : NULL, upgrade, NULL, 0);
    return apply_plan(&plan, confirm);
}

static void plan_upgrade(struct install_plan *plan, const char *name, bool from_release)
{
    if (planned(plan, name))
        return;
    struct package old = {0};
    if (!db_installed(plan->db, name, &old))
        fail("%s is not installed", name);
    char *archive = from_release ? pkgr_release(old.version) : find_archive(plan, pkg_requirement(name), old.version);
    pkg_free(&old);
    if (archive)
        plan_package(plan, name, archive, true, NULL, 0);
}

bool upgrade_packages(struct database db, const char *root, const char *repo,
                      const char *name, bool from_release, bool confirm)
{
    struct install_plan plan = { .db = db, .root = root, .repo = repo };
    if (name) {
        plan_upgrade(&plan, name, from_release);
        if (!plan.count)
            printf("No newer version of %s\n", name);
    } else {
        size_t count;
        char **names = db_package_names(db, &count);
        for (size_t i = 0; i < count; ++i) {
            plan_upgrade(&plan, names[i], false);
            free(names[i]);
        }
        free(names);
        if (!plan.count)
            puts("No package updates available in the selected repository");
    }
    return apply_plan(&plan, confirm);
}
