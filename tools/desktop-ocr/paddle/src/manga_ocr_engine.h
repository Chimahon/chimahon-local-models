#pragma once

#include <string>
#include <vector>
#include <memory>
#include <android/asset_manager.h>
#include <net.h>

namespace manga_ocr {

struct Point2f {
    float x;
    float y;
    Point2f() : x(0), y(0) {}
    Point2f(float _x, float _y) : x(_x), y(_y) {}
};

struct TextLine {
    std::string text;
    float score;
    std::vector<Point2f> pts; // 4 ordered corners: tl, tr, br, bl
    float xmin, ymin, xmax, ymax;
    float cx, cy;
    bool is_vertical;
    bool is_furigana;
    int order_id;
    std::vector<float> char_spans; // 2 floats [start, end] in [0, 1] per UTF-16 code unit
};

struct OcrParams {
    float thresh = 0.15f;          // Binarization threshold
    float box_thresh = 0.25f;      // Contour confidence threshold
    float unclip_ratio = 1.40f;    // Polygon expansion ratio
    bool filter_furigana = false;  // Drop ruby furigana
    int num_threads = 4;
};

struct OcrTiming {
    long prep_ms = 0;
    long det_ms = 0;
    long post_ms = 0;
    long crop_ms = 0;
    long rec_ms = 0;
    long total_ms = 0;
    int raw_box_count = 0;
};

class MangaOcrEngine {
public:
    MangaOcrEngine();
    ~MangaOcrEngine();

    bool init(AAssetManager* mgr,
              const char* det_param_path,
              const char* det_bin_path,
              const char* rec_param_path,
              const char* rec_bin_path,
              const char* dict_path,
              int num_threads = 4);

    // File-system variant for models downloaded to app storage
    // (e.g. filesDir/paddle_ocr/). Paths must be absolute.
    bool init(const char* det_param_path,
              const char* det_bin_path,
              const char* rec_param_path,
              const char* rec_bin_path,
              const char* dict_path,
              int num_threads = 4);

    bool is_loaded() const { return loaded_; }

    std::vector<TextLine> process(const uint8_t* rgba_pixels,
                                  int width,
                                  int height,
                                  int stride,
                                  const OcrParams& params,
                                  OcrTiming& timing);

private:
    std::unique_ptr<ncnn::Net> det_net_;
    std::unique_ptr<ncnn::Net> rec_net_;
    std::vector<std::string> vocab_;
    bool loaded_ = false;
    int num_threads_ = 4;
};

} // namespace manga_ocr
