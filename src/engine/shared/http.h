#ifndef ENGINE_SHARED_HTTP_H
#define ENGINE_SHARED_HTTP_H

// UClient: the HTTP API moved to engine/http.h. Keep the old include path and
// CHttpRequest name so existing UClient call sites keep compiling.
#include <engine/http.h>

using CHttpRequest = IHttpRequest;

#endif
