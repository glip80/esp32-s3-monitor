/*
 * Host stand-in for the CMake-generated monitor_version.h.
 *
 * The real one carries the release plus the commit count (cmake/version.cmake);
 * here the Makefile passes whatever `git describe --always --dirty` says, which
 * is enough to tell two simulator builds apart.
 */
#pragma once

#ifndef MONITOR_VERSION
#define MONITOR_VERSION "sim"
#endif
