#!/bin/bash
# Prepare the in-tree RPM spec file for building a git snapshot: set its
# Version to match the tarball from ci/make-git-snapshot.sh. This edits the
# spec in place, so run it in a scratch checkout.
# Used by the Dockerfile rpmbuild stage, .copr/Makefile and .packit.yaml.
set -xeuo pipefail

spec="${1:-packaging/ostree.spec}"

version=${OSTREE_SNAPSHOT_VERSION:-$(git describe --always --tags --match 'v2???.*' | sed -e 's,-,\.,g' -e 's,^v,,')}
sed -i "s,^Version:.*,Version: ${version}," "$spec"
