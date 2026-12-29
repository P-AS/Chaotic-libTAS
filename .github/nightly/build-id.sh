#!/bin/sh

# Print what identifies a build in the names of its files: the version and the
# date for a nightly release (LIBTAS_NIGHTLY), the commit for the others

set -eu

if [ -n "${LIBTAS_NIGHTLY:-}" ]; then
	version=$(sed -n 's/^static const int \(MAJOR\|MINOR\|PATCH\)VERSION = \([0-9]*\);.*/\2/p' src/shared/version.h | paste -sd .)
	echo "$version-nightly-$LIBTAS_NIGHTLY"
else
	git rev-parse --short HEAD
fi
