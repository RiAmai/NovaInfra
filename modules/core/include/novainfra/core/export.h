#pragma once

// Generic visibility helpers. Each compiled NovaInfra library has its own
// generated <novainfra/<module>/export.h> with a NOVAINFRA_<MODULE>_API macro;
// use that for library symbols.
#if defined(_WIN32) || defined(_WIN64)
#  define NOVAINFRA_EXPORT __declspec(dllexport)
#  define NOVAINFRA_IMPORT __declspec(dllimport)
#  define NOVAINFRA_HIDDEN
#else
#  define NOVAINFRA_EXPORT __attribute__((visibility("default")))
#  define NOVAINFRA_IMPORT __attribute__((visibility("default")))
#  define NOVAINFRA_HIDDEN __attribute__((visibility("hidden")))
#endif
