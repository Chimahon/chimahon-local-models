#include <jni.h>
#include <android/bitmap.h>
#include <android/asset_manager_jni.h>
#include <android/log.h>
#include <memory>
#include <sstream>
#include <string>

#include "manga_ocr_engine.h"

#define LOG_TAG "MangaOcrJni"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

static std::unique_ptr<manga_ocr::MangaOcrEngine> g_engine;

static jstring process_bitmap(JNIEnv* env,
                              jobject bitmap,
                              jfloat thresh,
                              jfloat boxThresh,
                              jfloat unclipRatio,
                              jboolean filterFurigana,
                              jint numThreads) {
    if (!g_engine || !g_engine->is_loaded()) {
        LOGE("Engine is not initialized");
        return env->NewStringUTF("");
    }

    AndroidBitmapInfo info;
    if (AndroidBitmap_getInfo(env, bitmap, &info) < 0) {
        LOGE("Failed to get bitmap info");
        return env->NewStringUTF("");
    }

    if (info.format != ANDROID_BITMAP_FORMAT_RGBA_8888) {
        LOGE("Unsupported bitmap format: %d (expected RGBA_8888)", info.format);
        return env->NewStringUTF("");
    }

    void* pixels = nullptr;
    if (AndroidBitmap_lockPixels(env, bitmap, &pixels) < 0 || !pixels) {
        LOGE("Failed to lock bitmap pixels");
        return env->NewStringUTF("");
    }

    manga_ocr::OcrParams params;
    params.thresh = thresh;
    params.box_thresh = boxThresh;
    params.unclip_ratio = unclipRatio;
    params.filter_furigana = (filterFurigana == JNI_TRUE);
    params.num_threads = numThreads;

    manga_ocr::OcrTiming timing;
    std::vector<manga_ocr::TextLine> lines = g_engine->process(
        (const uint8_t*)pixels, info.width, info.height, info.stride, params, timing);

    AndroidBitmap_unlockPixels(env, bitmap);

    // Format output string:
    // TIMING|total_ms|prep_ms|det_ms|post_ms|crop_ms|rec_ms|raw_box_count|line_count
    std::stringstream ss;
    ss << "TIMING|" << timing.total_ms << "|" << timing.prep_ms << "|" << timing.det_ms
       << "|" << timing.post_ms << "|" << timing.crop_ms << "|" << timing.rec_ms
       << "|" << timing.raw_box_count << "|" << lines.size() << "\n";

    for (const auto& l : lines) {
        // Normalized coordinates in [0, 1] for Android display
        float norm_xmin = l.xmin / (float)info.width;
        float norm_ymin = l.ymin / (float)info.height;
        float norm_xmax = l.xmax / (float)info.width;
        float norm_ymax = l.ymax / (float)info.height;

        ss << "LINE|" << l.order_id << "|" << l.score << "|"
           << norm_xmin << "," << norm_ymin << "," << norm_xmax << "," << norm_ymax << "|";

        for (size_t k = 0; k < l.pts.size(); k++) {
            if (k > 0) ss << ",";
            ss << (l.pts[k].x / (float)info.width) << "," << (l.pts[k].y / (float)info.height);
        }

        ss << "|" << (l.is_vertical ? 1 : 0)
           << "|" << (l.is_furigana ? 1 : 0)
           << "|" << l.text << "\n";

        if (!l.char_spans.empty()) {
            ss << "CHARPOS|";
            for (size_t k = 0; k < l.char_spans.size(); k++) {
                if (k > 0) ss << ",";
                ss << l.char_spans[k];
            }
            ss << "\n";
        }
    }

    return env->NewStringUTF(ss.str().c_str());
}

extern "C" {

JNIEXPORT jboolean JNICALL
Java_com_canopus_ocrtest_MangaOcrEngine_nativeInit(
    JNIEnv* env,
    jobject /* thiz */,
    jobject assetManager,
    jstring detParamPath,
    jstring detBinPath,
    jstring recParamPath,
    jstring recBinPath,
    jstring dictPath,
    jint numThreads) {

    AAssetManager* mgr = AAssetManager_fromJava(env, assetManager);
    if (!mgr) {
        LOGE("Failed to get AAssetManager from Java");
        return JNI_FALSE;
    }

    const char* det_param = env->GetStringUTFChars(detParamPath, nullptr);
    const char* det_bin = env->GetStringUTFChars(detBinPath, nullptr);
    const char* rec_param = env->GetStringUTFChars(recParamPath, nullptr);
    const char* rec_bin = env->GetStringUTFChars(recBinPath, nullptr);
    const char* dict = env->GetStringUTFChars(dictPath, nullptr);

    g_engine = std::make_unique<manga_ocr::MangaOcrEngine>();
    bool ok = g_engine->init(mgr, det_param, det_bin, rec_param, rec_bin, dict, numThreads);

    env->ReleaseStringUTFChars(detParamPath, det_param);
    env->ReleaseStringUTFChars(detBinPath, det_bin);
    env->ReleaseStringUTFChars(recParamPath, rec_param);
    env->ReleaseStringUTFChars(recBinPath, rec_bin);
    env->ReleaseStringUTFChars(dictPath, dict);

    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_com_canopus_ocrtest_MangaOcrEngine_nativeProcess(
    JNIEnv* env,
    jobject /* thiz */,
    jobject bitmap,
    jfloat thresh,
    jfloat boxThresh,
    jfloat unclipRatio,
    jboolean filterFurigana,
    jint numThreads) {
    return process_bitmap(env, bitmap, thresh, boxThresh, unclipRatio, filterFurigana, numThreads);
}

JNIEXPORT void JNICALL
Java_com_canopus_ocrtest_MangaOcrEngine_nativeRelease(
    JNIEnv* /* env */,
    jobject /* thiz */) {
    g_engine.reset();
    LOGI("Manga OCR Engine released");
}

// ---------------------------------------------------------------------------
// chimahon.local.ocr.PaddleOcrEngine — file-system variant.
// Models live in downloaded storage (e.g. filesDir/paddle_ocr/), so init takes
// absolute file paths instead of an AssetManager.
// ---------------------------------------------------------------------------

JNIEXPORT jboolean JNICALL
Java_chimahon_local_ocr_PaddleOcrEngine_nativeInit(
    JNIEnv* env,
    jobject /* thiz */,
    jstring detParamAbsPath,
    jstring detBinAbsPath,
    jstring recParamAbsPath,
    jstring recBinAbsPath,
    jstring dictAbsPath,
    jint numThreads) {

    const char* det_param = env->GetStringUTFChars(detParamAbsPath, nullptr);
    const char* det_bin = env->GetStringUTFChars(detBinAbsPath, nullptr);
    const char* rec_param = env->GetStringUTFChars(recParamAbsPath, nullptr);
    const char* rec_bin = env->GetStringUTFChars(recBinAbsPath, nullptr);
    const char* dict = env->GetStringUTFChars(dictAbsPath, nullptr);

    g_engine = std::make_unique<manga_ocr::MangaOcrEngine>();
    bool ok = g_engine->init(det_param, det_bin, rec_param, rec_bin, dict, numThreads);

    env->ReleaseStringUTFChars(detParamAbsPath, det_param);
    env->ReleaseStringUTFChars(detBinAbsPath, det_bin);
    env->ReleaseStringUTFChars(recParamAbsPath, rec_param);
    env->ReleaseStringUTFChars(recBinAbsPath, rec_bin);
    env->ReleaseStringUTFChars(dictAbsPath, dict);

    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_chimahon_local_ocr_PaddleOcrEngine_nativeProcess(
    JNIEnv* env,
    jobject /* thiz */,
    jobject bitmap,
    jfloat thresh,
    jfloat boxThresh,
    jfloat unclipRatio,
    jboolean filterFurigana,
    jint numThreads) {
    return process_bitmap(env, bitmap, thresh, boxThresh, unclipRatio, filterFurigana, numThreads);
}

JNIEXPORT void JNICALL
Java_chimahon_local_ocr_PaddleOcrEngine_nativeRelease(
    JNIEnv* /* env */,
    jobject /* thiz */) {
    g_engine.reset();
    LOGI("Paddle OCR Engine released");
}

} // extern "C"
