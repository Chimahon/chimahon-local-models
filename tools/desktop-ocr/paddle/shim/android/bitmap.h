#pragma once
#include <jni.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum AndroidBitmapFormat {
    ANDROID_BITMAP_FORMAT_NONE = 0,
    ANDROID_BITMAP_FORMAT_RGBA_8888 = 1,
    ANDROID_BITMAP_FORMAT_RGB_565 = 4,
    ANDROID_BITMAP_FORMAT_RGBA_F16 = 5,
} AndroidBitmapFormat;

typedef enum AndroidBitmapResult {
    ANDROID_BITMAP_RESULT_SUCCESS = 0,
    ANDROID_BITMAP_RESULT_INVALID_INPUT = -1,
} AndroidBitmapResult;

typedef struct AndroidBitmapInfo {
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    int32_t format;
    uint32_t flags;
} AndroidBitmapInfo;

int32_t AndroidBitmap_getInfo(JNIEnv *env, jobject bitmap, AndroidBitmapInfo *info);
int32_t AndroidBitmap_lockPixels(JNIEnv *env, jobject bitmap, void **addr);
int32_t AndroidBitmap_unlockPixels(JNIEnv *env, jobject bitmap);

#ifdef __cplusplus
}
#endif
