#!/bin/sh
set -eu
pkgr="$(pwd)/pkgr"
test_dir="$(mktemp -d)"
trap 'rm -rf "$test_dir"' EXIT
cd "$test_dir"

expect_failure() {
    if "$@" >expected.out 2>expected.err; then
        echo "unexpected success: $*" >&2
        exit 1
    fi
}

write_package() {
    printf 'name=%s\nversion=%s\narch=noarch\n' "$1" "$2" >package.info
    shift 2
    for dependency; do printf 'depend=%s\n' "$dependency" >>package.info; done
    "$pkgr" pack package.info stage
}

"$pkgr" -h >short-help
"$pkgr" --help >long-help
cmp short-help long-help
"$pkgr" -v >short-version
"$pkgr" --version >long-version
cmp short-version long-version
expect_failure "$pkgr" unknown-command
if [ "$(id -u)" -ne 0 ]; then
    mkdir -p plain-project build-root
    cat >plain-project/Makefile <<'EOF'
all:
	@printf 'built\n' >example

install:
	case "$(DESTDIR)" in "$(PKGR_TEST_WORK)"/*) ;; *) exit 1;; esac
	install -Dm644 example "$(DESTDIR)$(PREFIX)/share/plain-project/example"
EOF
    printf 'exit 1\n' >plain-project/build.sh
    build_cache="$PWD/user cache"
    XDG_CACHE_HOME="$build_cache" PKGR_TEST_WORK="$build_cache/pkgr/builds" \
        "$pkgr" --root build-root install --build ./plain-project
    test -d "$build_cache/pkgr/builds"
    test -z "$(ls -A "$build_cache/pkgr/builds")"
    test "$(cat build-root/usr/share/plain-project/example)" = built
    "$pkgr" --root build-root remove plain-project
    test ! -e build-root/usr/share/plain-project/example

    git init -q plain-project
    git -C plain-project add Makefile
    git -C plain-project -c user.name=pkgr -c user.email=pkgr@example.test \
        commit --no-gpg-sign -qm fixture
    git -C plain-project tag 1.2.3
    built=$(GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0="url.file://$test_dir/plain-project.insteadOf" \
        GIT_CONFIG_VALUE_0=https://github.com/owner/plain-project XDG_CACHE_HOME="$build_cache" \
        PKGR_TEST_WORK="$build_cache/pkgr/builds" \
        "$pkgr" build github.com/owner/plain-project . 1.2.3)
    "$pkgr" info "./$built" | grep -F 'Version:      1.2.3'

    if command -v cargo >/dev/null; then
        mkdir -p rust-example/src
        cat >rust-example/Cargo.toml <<'EOF'
[package]
name = "rust-example"
version = "0.1.0"
edition = "2021"
EOF
        printf 'fn main() { println!("built with Cargo"); }\n' >rust-example/src/main.rs
        CARGO_HOME="$test_dir/cargo" cargo generate-lockfile --offline --manifest-path rust-example/Cargo.toml
        CARGO_HOME="$test_dir/cargo" CARGO_NET_OFFLINE=true XDG_CACHE_HOME="$build_cache" \
            "$pkgr" --root build-root install --build ./rust-example
        test "$(build-root/usr/bin/rust-example)" = 'built with Cargo'
        test ! -e build-root/usr/.crates.toml
        test ! -e rust-example/target
        "$pkgr" --root build-root remove rust-example
    fi
fi
(
    mkdir -p batch-repo batch-root batch-mixed batch-failure
    for name in shared alpha beta; do
        mkdir -p "batch-stage/$name/usr/bin"
        printf '%s\n' "$name" >"batch-stage/$name/usr/bin/$name"
        printf 'name=%s\nversion=1\narch=noarch\n' "$name" >batch.info
        if [ "$name" != shared ]; then printf 'depend=shared\n' >>batch.info; fi
        file=$("$pkgr" pack batch.info "batch-stage/$name")
        mv "$file" batch-repo/
    done
    "$pkgr" --root batch-root --repo batch-repo install beta -y alpha alpha
    printf 'alpha 1\nbeta 1\nshared 1\n' >batch-expected
    "$pkgr" --root batch-root list >batch-actual
    cmp batch-actual batch-expected
    "$pkgr" --root batch-root --repo batch-repo install alpha beta --yes
    "$pkgr" --root batch-mixed --repo batch-repo install alpha ./batch-repo/shared-1.noarch.pkgr.tar.gz
    "$pkgr" --root batch-mixed list | grep -Fx 'shared 1'
    expect_failure "$pkgr" --root batch-failure --repo batch-repo install alpha absent -y
    test ! -e batch-failure/usr/bin/alpha
    test ! -e batch-failure/usr/bin/shared
    mkdir -p needed-root
    printf 'name=shared\nversion=2\narch=noarch\nbuild-depend=build-only>=1\n' >batch.info
    file=$("$pkgr" pack batch.info batch-stage/shared)
    tar -xOf "$file" .PKGRINFO >binary.info
    test "$(cat binary.info)" = "$(printf 'name=shared\nversion=2\narch=noarch\n')"
    printf 'build-depend=bad<1\n' >>batch.info
    expect_failure "$pkgr" pack batch.info batch-stage/shared
    mv "$file" batch-repo/
    "$pkgr" --root needed-root --repo batch-repo install --needed alpha 'shared=1' -y
    "$pkgr" --root needed-root list | grep -Fx 'shared 1'
    expect_failure "$pkgr" --root needed-root --repo batch-repo install --needed 'shared>=2' absent -y
    "$pkgr" --root needed-root list | grep -Fx 'shared 1'
    "$pkgr" --root needed-root --repo batch-repo install --needed 'shared>=2' beta -y
    "$pkgr" --root needed-root list | grep -Fx 'shared 2'
    "$pkgr" --root needed-root --repo batch-repo install --needed 'shared>=2' -y
    expect_failure "$pkgr" --root needed-root --repo batch-repo install --needed 'shared=1' -y
    if command -v script >/dev/null && script --version 2>/dev/null | grep -q util-linux; then
        export PKGR_BATCH_BIN="$pkgr" TERM=xterm NO_COLOR=1
        printf 'n\n' | script -qe -c 'stty cols 80; exec "$PKGR_BATCH_BIN" --root batch-failure --repo batch-repo install alpha beta' /dev/null >batch-prompt
        test "$(grep -c 'Apply these changes?' batch-prompt)" -eq 1
        test ! -e batch-failure/usr/bin/alpha
        test ! -e batch-failure/usr/bin/beta
        if printf 'n\n' | script -qe -c 'exec "$PKGR_BATCH_BIN" --root batch-failure --repo batch-repo install --needed alpha beta' /dev/null >batch-needed-prompt; then
            echo 'declining build dependencies should stop the build' >&2
            exit 1
        fi
        test "$(grep -c 'Apply these changes?' batch-needed-prompt)" -eq 1
        test ! -e batch-failure/usr/bin/alpha
    fi
)
mkdir -p root/usr/bin stage/usr/bin stage/usr/share/pkgr-test
printf 'original\n' >stage/usr/bin/example
printf 'old documentation\n' >stage/usr/share/pkgr-test/old
one="$(write_package example 1.0-1)"
"$pkgr" info "./$one" | grep -F 'Name:         example'
printf 'unmanaged\n' >root/usr/bin/example
expect_failure "$pkgr" --root root install "./$one"
grep -Fx unmanaged root/usr/bin/example
rm root/usr/bin/example
"$pkgr" --root root install "./$one"
cmp stage/usr/bin/example root/usr/bin/example
"$pkgr" --root root list | grep -Fx 'example 1.0-1'
expect_failure "$pkgr" --root root install "./$one"
expect_failure "$pkgr" --root root upgrade "./$one"

printf 'replacement\n' >stage/usr/bin/example
mv stage/usr/share/pkgr-test/old stage/usr/share/pkgr-test/new
two="$(write_package example 1.0-2)"
mkdir -p repo
cp "$one" "$two" repo/
"$pkgr" --repo repo search example | grep -Fx 'example 1.0-2'
"$pkgr" --root root --repo repo upgrade example
cmp stage/usr/bin/example root/usr/bin/example
test ! -e root/usr/share/pkgr-test/old
test -f root/usr/share/pkgr-test/new
"$pkgr" --root root info example | grep -F 'Version:      1.0-2'

mkdir -p root/var/lib/pkgr/.pending
pending=root/var/lib/pkgr/.pending
cp root/var/lib/pkgr/example.record "$pending/before"
cp "$pending/before" "$pending/after"
path_number=0
while IFS= read -r field; do
    case "$field" in
        file=*)
            path=${field#file=}
            ln "root/$path" "$pending/old.$path_number"
            printf 'interrupted write\n' >"$pending/new.$path_number"
            rm "root/$path"
            ln "$pending/new.$path_number" "root/$path"
            path_number=$((path_number + 1))
            ;;
    esac
done <"$pending/after"
"$pkgr" --root root list | grep -Fx 'example 1.0-2'
cmp stage/usr/bin/example root/usr/bin/example
test ! -d "$pending"

rm stage/usr/bin/example stage/usr/share/pkgr-test/new
printf 'consumer\n' >stage/usr/bin/consumer
consumer="$(write_package consumer 1.0-1 example)"
mkdir empty outside
ln -s "$test_dir/outside" empty/usr
expect_failure "$pkgr" --root empty install "./$one"
test ! -e outside/bin/example
rm empty/usr
expect_failure "$pkgr" --root empty install "./$consumer"
"$pkgr" --root root install "./$consumer"
expect_failure "$pkgr" --root root remove example
"$pkgr" --root root remove consumer
rm root/usr/bin/example
printf 'conflicting package\n' >stage/usr/bin/example
conflict="$(write_package conflict 1.0-1)"
expect_failure "$pkgr" --root root install "./$conflict"
grep -F 'example already owns usr/bin/example' expected.err
test ! -e root/usr/bin/example
"$pkgr" --root root remove example
test ! -e root/usr/bin/example
test ! -e root/usr/share/pkgr-test/new
test -z "$("$pkgr" --root root list)"
mkdir -p default-root/usr/share/pkgr/repo
cp "$one" "$two" default-root/usr/share/pkgr/repo/
"$pkgr" --root default-root search example | grep -Fx 'example 1.0-2'
"$pkgr" --root default-root install example
"$pkgr" --root default-root list | grep -Fx 'example 1.0-2'
"$pkgr" --root default-root remove example

mkdir first-only
cp "$one" first-only/
PKGR_REPO=first-only "$pkgr" --root default-root install example
"$pkgr" --root default-root list | grep -Fx 'example 1.0-1'
PKGR_REPO=first-only "$pkgr" --root default-root --repo repo upgrade example
"$pkgr" --root default-root list | grep -Fx 'example 1.0-2'
expect_failure "$pkgr" --root empty install example
grep -F 'repository empty/usr/share/pkgr/repo does not exist' expected.err
expect_failure "$pkgr" --root default-root install missing
grep -F 'package missing is unavailable' expected.err
cp "$consumer" repo/
rm stage/usr/bin/consumer stage/usr/bin/example
printf 'suite\n' >stage/usr/bin/suite
suite="$(write_package suite 1.0-1 consumer example)"
cp "$suite" repo/
mkdir resolved
"$pkgr" --root resolved --repo repo install suite
"$pkgr" --root resolved list >installed
printf '%s\n' 'consumer 1.0-1' 'example 1.0-2' 'suite 1.0-1' >expected
cmp expected installed

mv stage/usr/bin/suite stage/usr/bin/broken
broken="$(write_package broken 1.0-1 consumer missing)"
mkdir unresolved
expect_failure "$pkgr" --root unresolved --repo repo install "./$broken"
grep -F 'package missing is unavailable' expected.err
test -z "$("$pkgr" --root unresolved list)"

mv stage/usr/bin/broken stage/usr/bin/cycle
cycle="$(write_package cycle 1.0-1 consumer loop)"
mv stage/usr/bin/cycle stage/usr/bin/loop
loop="$(write_package loop 1.0-1 cycle)"
cp "$loop" repo/
expect_failure "$pkgr" --root unresolved --repo repo install "./$cycle"
grep -F 'dependency cycle involving cycle' expected.err
test -z "$("$pkgr" --root unresolved list)"
mkdir updates
rm stage/usr/bin/loop
printf 'consumer upgraded\n' >stage/usr/bin/consumer
consumer_update="$(write_package consumer 1.0-2 freshdep)"
mv "$consumer_update" updates/
rm stage/usr/bin/consumer
printf 'new dependency\n' >stage/usr/bin/freshdep
freshdep="$(write_package freshdep 1.0-1)"
mv "$freshdep" updates/
rm stage/usr/bin/freshdep
printf 'example upgraded\n' >stage/usr/bin/example
bad_update="$(write_package example 1.0-3 missing)"
mv "$bad_update" updates/
expect_failure "$pkgr" --root resolved --repo updates upgrade --all
grep -F 'package missing is unavailable' expected.err
"$pkgr" --root resolved list >installed
cmp expected installed

example_update="$(write_package example 1.0-3)"
mv "$example_update" updates/
"$pkgr" --root resolved --repo updates upgrade --all
"$pkgr" --root resolved list >installed
printf '%s\n' 'consumer 1.0-2' 'example 1.0-3' 'freshdep 1.0-1' 'suite 1.0-1' >expected
cmp expected installed
"$pkgr" --root resolved --repo updates upgrade --all | grep -Fx 'No package updates available in the selected repository'
"$pkgr" --root resolved --repo updates upgrade example | grep -Fx 'No newer version of example'
mkdir system system-repo
rm -rf stage
mkdir -p stage/bin stage/etc
printf 'old shell\n' >stage/bin/shell
ln -s shell stage/bin/sh
printf 'old config\n' >stage/etc/test.conf
printf 'name=core\nversion=1.0\narch=noarch\nessential=yes\nconfig=etc/test.conf\n' >package.info
oldcore="$("$pkgr" pack package.info stage)"
cp -a stage/. system/
printf 'local config\n' >system/etc/test.conf
"$pkgr" --root system adopt "./$oldcore"
expect_failure "$pkgr" --root system remove core
grep -F 'essential system package' expected.err
mkdir -p modified
cp -a stage/. modified/
printf 'unknown binary\n' >modified/bin/shell
expect_failure "$pkgr" --root modified adopt "./$oldcore"
grep -F 'cannot adopt modified file: bin/shell' expected.err

printf 'new shell\n' >stage/bin/shell
rm stage/bin/sh
ln -s ./shell stage/bin/sh
printf 'new config\n' >stage/etc/test.conf
sed -i 's/version=1.0/version=2.0/' package.info
newcore="$("$pkgr" pack package.info stage)"
mv "$newcore" system-repo/
rm -rf stage
mkdir -p stage/usr/bin
printf 'app\n' >stage/usr/bin/app
app="$(write_package app 1.0 'core>=2.0')"
"$pkgr" --root system --repo system-repo install "./$app"
grep -Fx 'new shell' system/bin/sh
test "$(readlink system/bin/sh)" = ./shell
grep -Fx 'local config' system/etc/test.conf
"$pkgr" --root system list | grep -Fx 'core 2.0'

mv stage/usr/bin/app stage/usr/bin/pin
pin="$(write_package pin 1.0 'core=2.0')"
"$pkgr" --root system install "./$pin"
rm -rf stage
mkdir -p stage/bin stage/etc
printf 'third shell\n' >stage/bin/shell
printf 'third config\n' >stage/etc/test.conf
printf 'name=core\nversion=3.0\narch=noarch\nconfig=etc/test.conf\n' >package.info
thirdcore="$("$pkgr" pack package.info stage)"
mv "$thirdcore" system-repo/
expect_failure "$pkgr" --root system --repo system-repo upgrade --all
grep -F 'pin requires core=2.0' expected.err
grep -Fx 'new shell' system/bin/sh
"$pkgr" --root system remove pin
"$pkgr" --root system --repo system-repo upgrade --all
grep -Fx 'third shell' system/bin/shell
test ! -L system/bin/sh
grep -Fx 'local config' system/etc/test.conf

mkdir system/var/lib/pkgr/.batch
batch=system/var/lib/pkgr/.batch
for fixture in '0 app usr/bin/app' '1 core bin/shell'; do
    set -- $fixture
    pkgdir="$batch/pkg.$1"
    mkdir "$pkgdir"
    cp "system/var/lib/pkgr/$2.record" "$pkgdir/before"
    printf 'name=%s\nversion=9.0\narch=noarch\nfile=%s\n' "$2" "$3" >"$pkgdir/after"
    cp "$pkgdir/after" "system/var/lib/pkgr/$2.record"
    slot=$(awk -v file="file=$3" '$0 == file { print slot+0 } /^file=/ { ++slot }' "$pkgdir/before")
    ln "system/$3" "$pkgdir/old.$slot"
    printf 'interrupted batch\n' >"$pkgdir/new.0"
    rm "system/$3"
    ln "$pkgdir/new.0" "system/$3"
done
"$pkgr" --root system recover
grep -Fx 'app' system/usr/bin/app
grep -Fx 'third shell' system/bin/shell
grep -Fx 'local config' system/etc/test.conf
"$pkgr" --root system list >installed
printf '%s\n' 'app 1.0' 'core 3.0' >expected
cmp expected installed
test ! -e "$batch"
rm -rf stage
mkdir -p stage/usr/bin admin
printf '#!/bin/sh\nexit 0\n' >stage/usr/bin/doas
chmod 4755 stage/usr/bin/doas
printf 'name=opendoas\nversion=1.0\narch=noarch\n' >package.info
admin_package="$("$pkgr" pack package.info stage)"
"$pkgr" --root admin install "./$admin_package"
test -u admin/usr/bin/doas
sed -i 's/name=opendoas/name=other/' package.info
expect_failure "$pkgr" pack package.info stage
sed -i 's/name=other/name=opendoas/' package.info
mv stage/usr/bin/doas stage/usr/bin/other
expect_failure "$pkgr" pack package.info stage
mv stage/usr/bin/other stage/usr/bin/sudo
expect_failure "$pkgr" pack package.info stage
sed -i 's/name=opendoas/name=sudo/' package.info
sudo_package="$("$pkgr" pack package.info stage)"
"$pkgr" --root admin install "./$sudo_package"
test -u admin/usr/bin/sudo
(
    mkdir -p cache-root remote tools cache-stage/usr/bin
    printf 'cached package payload\n' >cache-stage/usr/bin/cache-example
    printf 'name=cache-test\nversion=1\narch=noarch\n' >cache-package.info
    package=$("$pkgr" pack cache-package.info cache-stage)
    mv "$package" remote/
    "$pkgr" index remote >remote/index.tsv
    openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 -out cache-key.pem 2>/dev/null
    openssl pkey -in cache-key.pem -pubout -out cache-public.pem
    openssl dgst -sha256 -sign cache-key.pem -out remote/index.tsv.sig remote/index.tsv
    cat >tools/curl <<'EOF'
#!/bin/sh
set -eu
for arg; do
    case "$arg" in
        -fSL#)
            printf '\r#=#=#\r################### 37.5%%' >&2
            if [ -n "${PKGR_TEST_HTTP_ERROR:-}" ]; then
                printf '\ncurl: (22) The requested URL returned error: 404\n' >&2
                exit 22
            fi
            printf '\r################################ 100.0%%\n' >&2
            ;;
    esac
done
while [ "$1" != -o ]; do shift; done
test "$3" = --
name=${4##*/}
printf '%s\n' "$name" >>"$PKGR_TEST_REQUESTS"
cp -- "$PKGR_TEST_SERVER/$name" "$2"
EOF
    chmod +x tools/curl
    export PATH="$PWD/tools:$PATH"
    export PKGR_TEST_SERVER="$PWD/remote" PKGR_TEST_REQUESTS="$PWD/requests"
    export PKGR_REPO_KEY="$PWD/cache-public.pem" PKGR_REPO=https://repo.example.invalid
    "$pkgr" --root cache-root install cache-test
    set -- cache-root/var/cache/pkgr/packages/*.pkgr.tar.gz
    test "$#" -eq 1
    cached=$1
    cmp "remote/$package" "$cached"

    "$pkgr" --root cache-root remove cache-test
    mv "remote/$package" saved-package
    "$pkgr" --root cache-root install cache-test
    test "$(grep -Fxc "$package" requests)" -eq 1
    "$pkgr" --root cache-root remove cache-test

    printf 'truncated archive\n' >"$cached"
    mv saved-package "remote/$package"
    "$pkgr" --root cache-root install cache-test
    test "$(grep -Fxc "$package" requests)" -eq 2
    cmp "remote/$package" "$cached"
    "$pkgr" --root cache-root remove cache-test

    if command -v script >/dev/null && script --version 2>/dev/null | grep -q util-linux; then
        mkdir progress-root narrow-root error-root
        export TERM=xterm NO_COLOR=1 PKGR_TEST_BINARY="$pkgr"
        script -qe -c 'stty cols 80 rows 24; exec "$PKGR_TEST_BINARY" --root progress-root install -y cache-test' \
            /dev/null >progress.out
        tr -d '\r' <progress.out >progress.rows
        grep -Eq 'downloading cache-test +\[[=>-]+\] +37%.*downloading cache-test +\[=+\] 100%' progress.rows
        grep -Eq '\(1/1\) installing cache-test +\[=+\] 100%' progress.rows
        test "$(grep -Ec '^ *(#|\[)' progress.rows || :)" -eq 0

        script -qe -c 'stty cols 28 rows 24; exec "$PKGR_TEST_BINARY" --root narrow-root install -y cache-test' \
            /dev/null >narrow.out
        grep -q 'downloading cache-test' narrow.out
        test "$(grep -Ec '37%|100%|#{3,}' narrow.out || :)" -eq 0

        PKGR_TEST_HTTP_ERROR=1 expect_failure script -qe -c \
            'stty cols 80 rows 24; exec "$PKGR_TEST_BINARY" --root error-root install -y cache-test' /dev/null
        grep -F 'curl: (22) The requested URL returned error: 404' expected.out
        test "$(grep -c '100%' expected.out || :)" -eq 0
    fi

    mkdir batch-cache-root
    mv cache-stage/usr/bin/cache-example cache-stage/usr/bin/cache-other
    printf 'name=cache-other\nversion=1\narch=noarch\n' >cache-package.info
    other=$("$pkgr" pack cache-package.info cache-stage)
    mv "$other" remote/
    "$pkgr" index remote >remote/index.tsv
    openssl dgst -sha256 -sign cache-key.pem -out remote/index.tsv.sig remote/index.tsv
    "$pkgr" --root batch-cache-root install cache-other cache-test -y
    "$pkgr" --root batch-cache-root list >batch-cache-list
    printf 'cache-other 1\ncache-test 1\n' >batch-cache-expected
    cmp batch-cache-list batch-cache-expected

    rm "$cached"
    printf 'invalid download\n' >"remote/$package"
    expect_failure "$pkgr" --root cache-root install cache-test
    grep -F 'SHA-256 mismatch' expected.err
    test -z "$(ls -A cache-root/var/cache/pkgr/packages)"
)

printf 'smoke tests passed\n'
