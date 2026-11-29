// The one translation unit that compiles miniaudio: decoding (clip.cpp) and
// the output device (app side, audio_engine.cpp) both link to it.
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>
