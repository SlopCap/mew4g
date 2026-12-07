#pragma once

// Builtin wmvcore.dll. The optional reader decodes ASF/WMV using FFmpeg;
// files that cannot be decoded expose no outputs.
//
// The reader is built when MEW4G_ENABLE_WMV is on (the default). With
// it off this registers a stub reader that opens the source and reports
// WMT_EOF immediately, so cutscenes are skipped without any decoder linked in.
void wmvcore_init(void);
