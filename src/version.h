// BeetleView version. Bump on every feature or change (also update CHANGELOG.md).
//   MAJOR: big redesigns / incompatible changes
//   MINOR: new features
//   PATCH: fixes and small changes
#pragma once

#define BEETLEVIEW_VERSION_MAJOR 0
#define BEETLEVIEW_VERSION_MINOR 19
#define BEETLEVIEW_VERSION_PATCH 0

#define BV_STR2(x) #x
#define BV_STR(x) BV_STR2(x)
#define BEETLEVIEW_VERSION_STRING \
    BV_STR(BEETLEVIEW_VERSION_MAJOR) "." BV_STR(BEETLEVIEW_VERSION_MINOR) "." BV_STR(BEETLEVIEW_VERSION_PATCH)
#define BV_WSTR2(x) L##x
#define BV_WSTR(x) BV_WSTR2(x)
#define BEETLEVIEW_VERSION_WSTRING BV_WSTR(BEETLEVIEW_VERSION_STRING)
