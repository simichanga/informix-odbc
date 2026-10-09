#!/usr/bin/env bash
# Doxygen INPUT_FILTER: this codebase writes plain "// " comments above
# declarations instead of Doxygen's "///" style. Rather than rewriting
# every comment in the source tree, this filter turns a leading "// " (or
# bare "//") into "///" only for the copy of the file Doxygen parses, so
# the existing prose comments show up as real documentation without
# touching the checked-in source.
#
# A line like "//----" (no space after the slashes) is left alone, which
# skips ASCII-art separator banners on purpose.
sed -E 's#^([[:space:]]*)//( |$)#\1///\2#' "$1"
