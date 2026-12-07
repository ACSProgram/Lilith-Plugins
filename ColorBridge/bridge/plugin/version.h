// Single source of truth for the plugin version.
// The .rc includes this file; README and CHANGELOG must match.
// Keep this file ASCII-only: rc.exe reads it with the local code page and
// UTF-8 Chinese comments can swallow line breaks.
#ifndef LILITH_VERSION_H
#define LILITH_VERSION_H

// Three-part: logs and README.
#define LILITH_VERSION_STRING "0.8.1"
// Four-part: VERSIONINFO string fields, aligned with FILEVERSION.
#define LILITH_VERSION_STRING4 "0.8.1.0"
// Comma form: FILEVERSION / PRODUCTVERSION.
#define LILITH_VERSION_COMMA  0,8,1,0

#endif
