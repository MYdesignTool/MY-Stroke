#ifndef MY_STROKE_CONFIG_H
#define MY_STROKE_CONFIG_H

#define STROKE_DISPLAY_NAME "MY Stroke"
// Keep this match name so projects created with the 1.0 release can find the effect.
#define STROKE_MATCH_NAME "MY Contour Studio"
#define STROKE_CATEGORY "Stylize"
#define STROKE_ENTRY_POINT_NAME "EffectMain"
#define STROKE_PF_API_VERSION 13
#define STROKE_PF_API_SUBVERSION 27
#define STROKE_RESERVED_INFO 8

// Literals shared by the PiPL converter and After Effects' global setup.
// PF_VERSION(1, 6, 1, PF_Stage_RELEASE, 1)
#define STROKE_VERSION 0x000B0E01
#define STROKE_VERSION_TEXT "1.6.1"
// Deep color, output buffer expansion, parameter UI refreshes, and the Options dialog.
#define STROKE_OUT_FLAGS 0x06000220
#ifndef STROKE_CUDA_ENABLED
#define STROKE_CUDA_ENABLED 0
#endif
// Smart Render, 32 bpc, multi-frame rendering, collapsed groups, and cache GUID inputs.
#if STROKE_CUDA_ENABLED
#define STROKE_OUT_FLAGS2 0x0A201408
#else
#define STROKE_OUT_FLAGS2 0x08201408
#endif

#endif
