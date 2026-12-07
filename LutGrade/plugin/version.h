// Single source of truth for the plugin version.
// Both the .rc and the plugin source include this file.
// When bumping, change only here, then sync README and CHANGELOG
// (tools/check_docs.ps1 verifies all three agree).
// Keep this file ASCII-only: rc.exe reads it with the local code page and
// UTF-8 Chinese comments can swallow line breaks.
#ifndef LILITH_VERSION_H
#define LILITH_VERSION_H

// Three-part: logs and README.
#define LILITH_VERSION_STRING "0.1.8"
// Four-part: VERSIONINFO string fields, aligned with FILEVERSION.
#define LILITH_VERSION_STRING4 "0.1.8.0"
// Comma form: FILEVERSION / PRODUCTVERSION.
#define LILITH_VERSION_COMMA  0,1,8,0

#endif
