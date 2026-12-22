#if defined(CONF_VIDEORECORDER)

#include "video.h"

IVideo *IVideo::ms_pCurrentVideo = nullptr;
FVideoStopPumpCallback IVideo::ms_StopPumpCallback;

#endif
