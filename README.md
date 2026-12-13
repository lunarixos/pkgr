# pkgr

pkgr is a C package manager for [Lunarix](https://github.com/lunarixos/lunarix). It builds trusted source projects and installs binary packages from an archive, a local directory, or a signed HTTPS repository. Both
paths use the same compressed tar format and installed-package database. Lunarix package recipes
live in the [Lunarix repository](https://github.com/lunarixos/lunarix/tree/main/packages).

## Build and try it

Install a C compiler, Make, pkg-config, and the libarchive development files.
Build and run the smoke tests from this directory.

~~~sh
make
make check
./pkgr --help
~~~

The tested Lunarix binary is build/pkgr. To build a static binary yourself,
supply static libarchive and its compression libraries to make static. The
Lunarix test used libarchive with gzip support linked against static zlib.

~~~sh
make static ARCHIVE_CFLAGS="-I/path/to/include" \
  ARCHIVE_LIBS="/path/to/libarchive.a /path/to/libz.a"
~~~

## Recipes and repositories

A recipe directory contains package.info metadata and build.sh. The script takes
a stage directory and a scratch directory. It writes its installable files to
the stage. Run trusted recipes as a regular user in a build environment. The
binary installer reads the archive and never runs the recipe or package hooks.

Metadata uses name, version, arch and description fields with optional repeated
depend fields naming runtime dependencies. Use `name`, `name>=version`, or
`name=version`. Install and upgrade resolve requirements from the selected
repository and validate the planned set against installed packages.

Archives can contain regular files and symbolic links under `usr/`, `bin/`,
`sbin/`, `lib/`, and `etc/`. Declare a packaged configuration file with
`config=etc/path`. pkgr replaces the shipped default on upgrade if its
checksum still matches and preserves local edits. Mark packages needed for
the OS with `essential=yes`.

pkgr records file ownership and rejects existing unowned destinations.
`pkgr adopt FILE` registers files that match a trusted archive, with an
exception for its declared configuration files. Package files and the
database share a filesystem. On Lunarix, the boot deployment command
handles the separate EFI partition.

By default, `search`, `install NAME`, and `upgrade NAME` look for archives in
`/usr/share/pkgr/repo` under the selected root. The `--repo` option takes
priority over `PKGR_REPO`. With neither set, pkgr reads the HTTPS URL from
`/etc/pkgr/repository` when configured. An explicit archive path also works.

### Review package changes

In a terminal, install and upgrade show the selected versions and dependencies
before asking `Apply these changes? [Y/n]`. Remove shows the installed package
and asks before deleting it. Press Enter to continue, or type `n` to cancel.
pkgr may download and cache packages before asking so it can read their dependencies.
Pass several names or local archives to install them with one confirmation.
For example, run `pkgr install fastfetch firefox`. pkgr resolves shared
dependencies once and skips previously installed names in a multi-package
request. An `install --build` builds the archive before asking.

Downloads and numbered install or upgrade steps show the package on the left
and the progress bar on the same row at the right edge. Use `pkgr install -y NAME` to skip the prompt. Both `-y` and `--yes`
work before the command, before the arguments, or after the arguments of
`install`, `upgrade`, and `remove`. Commands without a terminal on standard
input and standard error keep their noninteractive behavior.

### Upgrade packages

~~~sh
pkgr upgrade --all
pkgr upgrade fastfetch
pkgr upgrade pkgr
~~~

Named upgrades and `--all` fetch a fresh index when the selected repository
uses HTTPS. `--all` checks installed packages against that repository and
skips any without newer versions there. pkgr stages and validates the complete update before any package
files are changed. One journal covers the batch. `pkgr recover` rolls back
an interrupted batch before the next update, and Lunarix runs recovery
at startup.

By default, `pkgr upgrade pkgr` downloads the prebuilt Lunarix package from
the latest release of the official GitHub repository. It uses curl with
HTTPS certificate verification and works without Git or a compiler in the
guest. Pass `--repo` explicitly to upgrade pkgr from a different package
repository, or pass the path to a local archive for an offline upgrade.

For a tagged release, build the Lunarix ISO from the matching revision and
attach its `build/pkgr-update.pkgr.tar.gz` to the GitHub Release under that
asset name. Lunarix uses that archive for offline updates too.

### Build from source

Build upstream source as a regular user and install the resulting archive with
pkgr so upgrades and removal can track its files. On Lunarix, pkgr installs
`base-devel` and any missing recipe build dependencies from the configured
system repository before running the build as your regular user. It asks
before installing packages. Use `pkgr build -y SOURCE` to accept the changes
automatically, including in a script without a terminal. A Git URL may
prompt separately to install Git before pkgr can read the recipe.

`base-devel` provides `bash`, `gcc`, `g++`, `make`, `cmake`, `ninja`,
`pkg-config`, and Binutils on the normal terminal `PATH`. pkgr selects the
Lunarix toolchain for builds automatically. Other Linux hosts use their own
compilers and build tools. Git checkouts and build scratch files go under
`$XDG_CACHE_HOME/pkgr/builds` or `~/.cache/pkgr/builds`. pkgr clears the
individual workspace when the command exits normally. Some projects also
need development libraries or tools beyond the base toolchain, such as Meson.

~~~sh
pkgr build ./project
pkgr build github.com/owner/repo
pkgr build https://example.org/project.git
pkgr build https://example.org/project.git . v1.2.3
~~~

GitHub addresses beginning with `github.com/` are expanded to HTTPS.
For Git URLs, the optional arguments select a directory inside the
checkout and a Git revision. Use `.` for the repository root. With a
`package.info` and `build.sh`, pkgr uses the recipe. Otherwise, it checks
for a CMake, Meson, Make, or Cargo build file, in that order. CMake, Meson,
and Make projects must support staging their install with `DESTDIR`. Cargo
projects need an installable binary target. For a workspace, select the
member directory when building from a Git URL.

Declare one `build-depend=` line per build-only package in `package.info`.
For example, a recipe that uses Meson and requires a specific Python version
can use the following fields.

~~~ini
build-depend=meson
build-depend=python>=3.14
~~~

The fields accept a package name, a minimum version (`>=`), or an exact version
(`=`). Use `depend=` for dependencies of the installed package. Build-only
fields are omitted from the binary archive, and packages installed during the
build stay on the build host. With `install --build`, `--root` and `--repo`
apply to installing the resulting archive. Build dependencies use the running
Lunarix system and its configured repository.

Automatic packages use the source name and the Git version, or version `0`
for a plain directory. On Lunarix they depend on `base-devel`, which provides
the compiler runtime used by these builds. Use a recipe to declare other
runtime dependencies or pass project-specific build options.

`pkgr build` prints the archive filename. Install it as root with
`pkgr install ./FILE.pkgr.tar.gz`, or combine the steps when using a
writable installation root.

~~~sh
root=$(mktemp -d)
pkgr --root "$root" install --build ./project
~~~

For named recipes, set `PKGR_RECIPES` to the directory containing them.
Without it, pkgr looks under `packages/` in the current directory and
then `/usr/share/pkgr/recipes/`.

### Use an HTTPS binary repository

Set `PKGR_REPO` to the repository base URL. Provision its trusted public key
at `/etc/pkgr/repo.pem` under the selected installation root, or set
`PKGR_REPO_KEY` to the public key path. The following URL is an example.

~~~sh
export PKGR_REPO=https://packages.example.org/lunarix
export PKGR_REPO_KEY=/path/to/trusted-repo.pem
pkgr sync
pkgr search fastfetch
pkgr install fastfetch
~~~

Named binary installs refresh the index automatically. On a standard Lunarix installation, an ordinary login running `pkgr install NAME` uses sudo for system installation.

Sync verifies the signed index before replacing the cached copy. Search works
offline after syncing. Install selects the newest compatible package and
verifies the archive against the index. Verified binary downloads are cached
in `/var/cache/pkgr/packages` under the selected installation root. pkgr checks
a cached archive against the signed index again before reusing it. The cache
can be cleared independently of installed packages. Remote operations use
OpenSSL and either curl or HTTPS-enabled wget. Git source builds also use Git and the tools required by the project.

To publish a repository, put the package archives in a directory served over
HTTPS. Generate its index and sign it with an RSA private key kept outside
that directory. Distribute the corresponding public key separately.

~~~sh
pkgr index /srv/lunarix > /srv/lunarix/index.tsv
openssl dgst -sha256 -sign /path/to/private-key.pem \
    -out /srv/lunarix/index.tsv.sig /srv/lunarix/index.tsv
~~~

The staged recipe workflow follows pkgit and makepkg. A separate local package
database and an explicit installation root follow XBPS. Archive handling uses
libarchive.
