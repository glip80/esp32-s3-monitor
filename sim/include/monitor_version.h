/*
 * Host stand-in for the CMake-generated monitor_version.h. The Makefile passes
 * the git describe string in, so the footer reads the same as on the panel.
 */
#pragma once

#ifndef MONITOR_VERSION
#define MONITOR_VERSION "sim"
#endif
