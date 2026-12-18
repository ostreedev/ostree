
ARG base=quay.io/centos-bootc/centos-bootc:stream9

FROM $base as buildroot
# This installs our package dependencies, and we want to cache it independently of the rest.
# Basically we don't want changing a .rs file to blow out the cache of packages.
COPY ci /ci
RUN /ci/installdeps.sh

# This image holds the source code
FROM $base as src
COPY . /src

# This image holds only the main program sources, helping ensure that
# when one edits the tests it doesn't recompile the whole program
FROM src as binsrc
RUN --network=none rm tests-unit-container -rf && touch -r src .

FROM buildroot as build
COPY --from=binsrc /src /build
WORKDIR /build
RUN --mount=type=cache,target=/ccache <<EORUN
set -xeuo pipefail
mkdir -p /var/roothome
env NOCONFIGURE=1 ./autogen.sh
export CC="ccache gcc" CCACHE_DIR=/ccache
env ./configure \
    --sysconfdir=/etc --prefix=/usr --libdir=/usr/lib64 \
    --with-openssl --with-selinux --with-composefs \
    --with-dracut=yesbutnoconf \
    --disable-gtk-doc --with-curl --without-soup
make -j $(nproc)
make install DESTDIR=/out
EORUN

# Build RPMs from source using the .copr/Makefile pattern
FROM buildroot as rpmbuild
COPY --from=src /src /src
WORKDIR /src
RUN dnf -y install /usr/bin/rpmbuild
RUN <<EORUN
set -xeuo pipefail
mkdir -p /var/roothome
git config --global --add safe.directory '*'
git submodule update --init
# The image's RPMs must satisfy versioned dependencies even in tagless clones.
# Sort snapshots before the corresponding release and share the version with
# both the source archive and the spec.
year=$(sed -n 's/^m4_define(\[year_version\], \[\([0-9]\+\)\])$/\1/p' configure.ac)
release=$(sed -n 's/^m4_define(\[release_version\], \[\([0-9]\+\)\])$/\1/p' configure.ac)
rev=$(git rev-parse --short HEAD)
export OSTREE_SNAPSHOT_VERSION="${year:?missing year_version}.${release:?missing release_version}~git${rev}"
ci/make-git-snapshot.sh
ci/packit-fix-spec.sh packaging/ostree.spec
rpmbuild -bs --define "_sourcedir ${PWD}" --define "_specdir ${PWD}" --define "_builddir ${PWD}" --define "_srcrpmdir ${PWD}" --define "_rpmdir ${PWD}" --define "_buildrootdir ${PWD}/.build" packaging/ostree.spec
dnf builddep -y *.src.rpm
ci/rpmbuild-cwd --rebuild *.src.rpm
mkdir -p /rpms
find . -name '*.rpm' -not -name '*.src.rpm' -exec mv {} /rpms/ \;
EORUN

# This image holds both the main binary and the tests
FROM $base as bin-and-test
RUN rpm -e --nodeps ostree{,-libs}
COPY --from=build /out/ /
COPY --from=src /src/tests-unit-container /tests

# Build integration test binary
FROM $base as integration-build
RUN dnf -y install cargo rust
COPY tests/bootc-integration/Cargo.toml tests/bootc-integration/Cargo.lock /build/tests/bootc-integration/
WORKDIR /build/tests/bootc-integration
RUN --mount=type=cache,target=/root/.cargo/registry \
    --mount=type=cache,target=/root/.cargo/git \
    cargo fetch
COPY tests/bootc-integration /build/tests/bootc-integration
RUN --network=none \
    --mount=type=cache,target=/root/.cargo/registry \
    --mount=type=cache,target=/root/.cargo/git \
    --mount=type=cache,target=/build/tests/bootc-integration/target \
    cargo build --release && \
    cp target/release/ostree-bootc-integration-tests /usr/bin/ostree-bootc-integration-tests

# Override userspace with our built RPMs
FROM $base as rootfs
COPY --from=rpmbuild /rpms/*.rpm /tmp/rpms/
RUN ls /tmp/rpms/ && \
    dnf -y install --allowerasing $(ls /tmp/rpms/ostree-*.rpm | grep -v -e devel -e debug) && \
    rm -rf /tmp/rpms

FROM rootfs as vm
COPY hack /hack
RUN cd /hack && ./provision-derived.sh cloudinit

FROM vm as flatpak
# flatpak-tests runs msgfmt but does not require gettext.
RUN dnf -y install --exclude='ostree*' flatpak flatpak-tests gnome-desktop-testing dbus-daemon gettext && dnf clean all && \
    useradd -M flatpak-test

# The default final container, with also a regenerated
# initramfs in case ostree-prepare-root changed.
FROM vm
COPY --from=integration-build /usr/bin/ostree-bootc-integration-tests /usr/bin/ostree-bootc-integration-tests
# https://docs.fedoraproject.org/en-US/bootc/initramfs/#_regenerating_the_initrd
# since we have ostree-prepare-root there
RUN set -x; kver=$(cd /usr/lib/modules && echo *); dracut -vf /usr/lib/modules/$kver/initramfs.img $kver
