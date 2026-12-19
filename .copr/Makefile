srpm:
	dnf install -y git
	# similar to https://github.com/actions/checkout/issues/760, but for COPR
	git config --global --add safe.directory '*'
	ci/make-git-snapshot.sh
	ci/packit-fix-spec.sh packaging/ostree.spec
	rpmbuild -bs --define "_sourcedir ${PWD}" --define "_specdir ${PWD}" --define "_builddir ${PWD}" --define "_srcrpmdir ${PWD}" --define "_rpmdir ${PWD}" --define "_buildrootdir ${PWD}/.build" packaging/ostree.spec
	mv *.src.rpm $$outdir
