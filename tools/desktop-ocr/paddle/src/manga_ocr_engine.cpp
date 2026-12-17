#include "manga_ocr_engine.h"

#include <android/log.h>
#include <cmath>
#include <algorithm>
#include <vector>
#include <string>
#include <sstream>
#include <queue>
#include <chrono>
#include <cstdio>
#include <omp.h>

#include "clipper2/clipper.h"
#include "clipper2/clipper.offset.h"

#define LOG_TAG "MangaOcrNative"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace manga_ocr {

static inline float clamp(float val, float min_val, float max_val) {
    return std::max(min_val, std::min(max_val, val));
}

// -----------------------------------------------------------------------------
// Kanji & Japanese Unicode Helpers
// -----------------------------------------------------------------------------

static inline bool is_kanji_char(uint32_t cp) {
    return (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0x3400 && cp <= 0x4DBF);
}

static std::vector<uint32_t> utf8_to_codepoints(const std::string& str) {
    std::vector<uint32_t> cps;
    size_t i = 0;
    while (i < str.size()) {
        unsigned char c = (unsigned char)str[i];
        uint32_t cp = 0;
        int len = 0;
        if (c < 0x80) {
            cp = c; len = 1;
        } else if ((c & 0xE0) == 0xC0) {
            cp = c & 0x1F; len = 2;
        } else if ((c & 0xF0) == 0xE0) {
            cp = c & 0x0F; len = 3;
        } else if ((c & 0xF8) == 0xF0) {
            cp = c & 0x07; len = 4;
        } else {
            i++; continue;
        }
        if (i + len > str.size()) break;
        for (int k = 1; k < len; k++) {
            cp = (cp << 6) | ((unsigned char)str[i + k] & 0x3F);
        }
        cps.push_back(cp);
        i += len;
    }
    return cps;
}

static bool contains_kanji(const std::string& text) {
    auto cps = utf8_to_codepoints(text);
    for (uint32_t cp : cps) {
        if (is_kanji_char(cp)) return true;
    }
    return false;
}

static bool has_dialogue_punctuation(const std::string& text) {
    auto cps = utf8_to_codepoints(text);
    for (uint32_t cp : cps) {
        if (cp == 0x300C || cp == 0x300D || cp == 0x300E || cp == 0x300F ||
            cp == 0x201C || cp == 0x201D || cp == '!' || cp == '?' ||
            cp == 0x2026 || cp == 0x3001 || cp == 0x3002) {
            return true;
        }
    }
    return false;
}

// -----------------------------------------------------------------------------
// Fast Border Following / Contour Tracing
// -----------------------------------------------------------------------------

static std::vector<std::vector<Point2f>> find_contours_binary(const uint8_t* bin_img, int width, int height) {
    int pad_w = width + 2;
    int pad_h = height + 2;
    std::vector<int> image(pad_w * pad_h, 0);

    for (int y = 0; y < height; y++) {
        const uint8_t* row = bin_img + y * width;
        int* drow = image.data() + (y + 1) * pad_w + 1;
        for (int x = 0; x < width; x++) {
            if (row[x]) drow[x] = 1;
        }
    }

    std::vector<std::vector<Point2f>> contours;
    contours.reserve(128);
    int nbd = 1;

    const int dx[8] = { 1, 1, 0, -1, -1, -1, 0, 1 };
    const int dy[8] = { 0, 1, 1, 1, 0, -1, -1, -1 };

    for (int i = 1; i <= height; i++) {
        int lnbd = 1;
        int* img_row = image.data() + i * pad_w;
        for (int j = 1; j <= width; j++) {
            int f_ij = img_row[j];

            bool is_outer = (f_ij == 1 && img_row[j - 1] == 0);
            bool is_hole = (f_ij >= 1 && img_row[j + 1] == 0);

            if (!is_outer && !is_hole) {
                if (f_ij != 0 && f_ij != 1) lnbd = std::abs(f_ij);
                continue;
            }

            nbd++;
            int from_dir = is_outer ? 4 : 0;
            int start_x = j;
            int start_y = i;

            int curr_dir = -1;
            for (int k = 0; k < 8; k++) {
                int d = (from_dir + k) % 8;
                int nx = start_x + dx[d];
                int ny = start_y + dy[d];
                if (image[ny * pad_w + nx] != 0) {
                    curr_dir = d;
                    break;
                }
            }

            if (curr_dir == -1) {
                img_row[j] = -nbd;
                if (f_ij != 0 && f_ij != 1) lnbd = std::abs(f_ij);
                continue;
            }

            std::vector<Point2f> current_contour;
            current_contour.reserve(64);
            current_contour.push_back(Point2f((float)(start_x - 1), (float)(start_y - 1)));

            int cx = start_x, cy = start_y;
            int dir = curr_dir;
            int x1 = start_x + dx[dir], y1 = start_y + dy[dir];
            current_contour.push_back(Point2f((float)(x1 - 1), (float)(y1 - 1)));

            int x2 = x1, y2 = y1;
            int x3 = cx, y3 = cy;

            int max_steps = 10000;
            int step = 0;

            while (step++ < max_steps) {
                int back_dir = 0;
                for (int d = 0; d < 8; d++) {
                    if (x2 + dx[d] == x3 && y2 + dy[d] == y3) {
                        back_dir = d;
                        break;
                    }
                }

                int next_dir = -1;
                for (int k = 1; k <= 8; k++) {
                    int d = (back_dir + k) % 8;
                    int nx = x2 + dx[d];
                    int ny = y2 + dy[d];
                    if (image[ny * pad_w + nx] != 0) {
                        next_dir = d;
                        break;
                    }
                }

                if (next_dir == -1) break;

                if (image[y2 * pad_w + x2 + 1] == 0) {
                    image[y2 * pad_w + x2] = -nbd;
                } else if (image[y2 * pad_w + x2] == 1) {
                    image[y2 * pad_w + x2] = nbd;
                }

                int x4 = x2 + dx[next_dir];
                int y4 = y2 + dy[next_dir];

                if (x4 == x1 && y4 == y1 && x2 == start_x && y2 == start_y) {
                    break;
                }

                current_contour.push_back(Point2f((float)(x4 - 1), (float)(y4 - 1)));
                x3 = x2; y3 = y2;
                x2 = x4; y2 = y4;
            }

            if (current_contour.size() >= 4) {
                contours.push_back(std::move(current_contour));
            }

            if (f_ij != 0 && f_ij != 1) lnbd = std::abs(f_ij);
        }
    }

    return contours;
}

// -----------------------------------------------------------------------------
// Fast Box Scoring: samples grid inside oriented box
// -----------------------------------------------------------------------------

static float box_score_oriented(const ncnn::Mat& pred_map, const std::vector<Point2f>& box_4pts) {
    int w = pred_map.w;
    int h = pred_map.h;
    if (box_4pts.size() != 4 || w <= 0 || h <= 0) return 0.0f;

    Point2f p0 = box_4pts[0];
    Point2f p1 = box_4pts[1];
    Point2f p2 = box_4pts[2];
    Point2f p3 = box_4pts[3];

    float len_u = std::hypot(p1.x - p0.x, p1.y - p0.y);
    float len_v = std::hypot(p3.x - p0.x, p3.y - p0.y);

    int steps_u = std::max(2, (int)std::ceil(len_u));
    int steps_v = std::max(2, (int)std::ceil(len_v));

    double total = 0.0;
    int count = 0;

    for (int v = 0; v < steps_v; v++) {
        float fv = (v + 0.5f) / steps_v;
        float left_x = p0.x + fv * (p3.x - p0.x);
        float left_y = p0.y + fv * (p3.y - p0.y);
        float right_x = p1.x + fv * (p2.x - p1.x);
        float right_y = p1.y + fv * (p2.y - p1.y);

        for (int u = 0; u < steps_u; u++) {
            float fu = (u + 0.5f) / steps_u;
            int px = (int)std::round(left_x + fu * (right_x - left_x));
            int py = (int)std::round(left_y + fu * (right_y - left_y));

            if (px >= 0 && px < w && py >= 0 && py < h) {
                total += pred_map.row(py)[px];
                count++;
            }
        }
    }

    return count > 0 ? (float)(total / count) : 0.0f;
}

// -----------------------------------------------------------------------------
// Polygon Unclipping via Clipper2
// -----------------------------------------------------------------------------

static std::vector<Point2f> unclip_polygon(const std::vector<Point2f>& pts, float unclip_ratio) {
    size_t n = pts.size();
    if (n < 3) return {};

    double area = 0.0;
    double perimeter = 0.0;
    for (size_t i = 0; i < n; i++) {
        size_t j = (i + 1) % n;
        area += pts[i].x * pts[j].y - pts[j].x * pts[i].y;
        perimeter += std::hypot(pts[j].x - pts[i].x, pts[j].y - pts[i].y);
    }
    area = std::abs(area) * 0.5;
    if (area <= 0.0 || perimeter <= 0.0) return {};

    double distance = area * unclip_ratio / perimeter;

    Clipper2Lib::PathD path;
    path.reserve(n);
    for (const auto& pt : pts) {
        path.push_back(Clipper2Lib::PointD(pt.x, pt.y));
    }

    Clipper2Lib::PathsD solution = Clipper2Lib::InflatePaths(
        Clipper2Lib::PathsD{path}, distance, Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Polygon);

    if (solution.empty()) return {};

    size_t best_idx = 0;
    double best_area = 0.0;
    for (size_t i = 0; i < solution.size(); i++) {
        double a = std::abs(Clipper2Lib::Area(solution[i]));
        if (a > best_area) {
            best_area = a;
            best_idx = i;
        }
    }

    std::vector<Point2f> result;
    result.reserve(solution[best_idx].size());
    for (const auto& pt : solution[best_idx]) {
        result.push_back(Point2f((float)pt.x, (float)pt.y));
    }
    return result;
}

// -----------------------------------------------------------------------------
// Minimum Area Bounding Box (Rotating Calipers)
// -----------------------------------------------------------------------------

static void min_area_rect(const std::vector<Point2f>& pts,
                          Point2f& center, float& width, float& height, float& angle_rad,
                          std::vector<Point2f>& box_4pts) {
    if (pts.empty()) return;

    std::vector<Point2f> sorted_pts = pts;
    std::sort(sorted_pts.begin(), sorted_pts.end(), [](const Point2f& a, const Point2f& b) {
        return (a.y < b.y) || (a.y == b.y && a.x < b.x);
    });

    Point2f p0 = sorted_pts[0];
    std::vector<Point2f> hull;

    auto cross = [](const Point2f& o, const Point2f& a, const Point2f& b) {
        return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
    };

    for (const auto& p : sorted_pts) {
        while (hull.size() >= 2 && cross(hull[hull.size() - 2], hull.back(), p) <= 0) {
            hull.pop_back();
        }
        hull.push_back(p);
    }
    size_t lower_size = hull.size();
    for (int i = (int)sorted_pts.size() - 2; i >= 0; i--) {
        const auto& p = sorted_pts[i];
        while (hull.size() > lower_size && cross(hull[hull.size() - 2], hull.back(), p) <= 0) {
            hull.pop_back();
        }
        hull.push_back(p);
    }
    hull.pop_back();

    if (hull.size() < 3) {
        float min_x = pts[0].x, max_x = pts[0].x;
        float min_y = pts[0].y, max_y = pts[0].y;
        for (const auto& p : pts) {
            min_x = std::min(min_x, p.x); max_x = std::max(max_x, p.x);
            min_y = std::min(min_y, p.y); max_y = std::max(max_y, p.y);
        }
        center = Point2f((min_x + max_x) * 0.5f, (min_y + max_y) * 0.5f);
        width = max_x - min_x;
        height = max_y - min_y;
        angle_rad = 0.0f;
        box_4pts = { Point2f(min_x, min_y), Point2f(max_x, min_y), Point2f(max_x, max_y), Point2f(min_x, max_y) };
        return;
    }

    float min_rect_area = 1e30f;
    size_t hn = hull.size();

    for (size_t i = 0; i < hn; i++) {
        size_t j = (i + 1) % hn;
        float edge_x = hull[j].x - hull[i].x;
        float edge_y = hull[j].y - hull[i].y;
        float edge_len = std::hypot(edge_x, edge_y);
        if (edge_len < 1e-6f) continue;

        float u_x = edge_x / edge_len;
        float u_y = edge_y / edge_len;
        float v_x = -u_y;
        float v_y = u_x;

        float min_u = 1e30f, max_u = -1e30f;
        float min_v = 1e30f, max_v = -1e30f;

        for (size_t k = 0; k < hn; k++) {
            float proj_u = hull[k].x * u_x + hull[k].y * u_y;
            float proj_v = hull[k].x * v_x + hull[k].y * v_y;
            min_u = std::min(min_u, proj_u);
            max_u = std::max(max_u, proj_u);
            min_v = std::min(min_v, proj_v);
            max_v = std::max(max_v, proj_v);
        }

        float cur_w = max_u - min_u;
        float cur_h = max_v - min_v;
        float cur_area = cur_w * cur_h;

        if (cur_area < min_rect_area) {
            min_rect_area = cur_area;
            width = cur_w;
            height = cur_h;
            angle_rad = std::atan2(u_y, u_x);
            float mid_u = (min_u + max_u) * 0.5f;
            float mid_v = (min_v + max_v) * 0.5f;
            center = Point2f(mid_u * u_x + mid_v * v_x, mid_u * u_y + mid_v * v_y);

            box_4pts.resize(4);
            box_4pts[0] = Point2f(min_u * u_x + min_v * v_x, min_u * u_y + min_v * v_y);
            box_4pts[1] = Point2f(max_u * u_x + min_v * v_x, max_u * u_y + min_v * v_y);
            box_4pts[2] = Point2f(max_u * u_x + max_v * v_x, max_u * u_y + max_v * v_y);
            box_4pts[3] = Point2f(min_u * u_x + max_v * v_x, min_u * u_y + max_v * v_y);
        }
    }
}

static void order_corners(std::vector<Point2f>& pts) {
    if (pts.size() != 4) return;
    std::vector<Point2f> ordered(4);

    std::vector<float> sum(4), diff(4);
    for (int i = 0; i < 4; i++) {
        sum[i] = pts[i].x + pts[i].y;
        diff[i] = pts[i].y - pts[i].x;
    }

    int tl_idx = (int)(std::min_element(sum.begin(), sum.end()) - sum.begin());
    int br_idx = (int)(std::max_element(sum.begin(), sum.end()) - sum.begin());
    int tr_idx = (int)(std::min_element(diff.begin(), diff.end()) - diff.begin());
    int bl_idx = (int)(std::max_element(diff.begin(), diff.end()) - diff.begin());

    ordered[0] = pts[tl_idx];
    ordered[1] = pts[tr_idx];
    ordered[2] = pts[br_idx];
    ordered[3] = pts[bl_idx];
    pts = ordered;
}

// -----------------------------------------------------------------------------
// Fast Rotated Crop with Axis-Aligned Direct Path & Perspective Fallback
// -----------------------------------------------------------------------------

static void solve_3x3(const double A[8][8], const double b[8], double x[8]) {
    double mat[8][9];
    for (int i = 0; i < 8; i++) {
        for (int j = 0; j < 8; j++) mat[i][j] = A[i][j];
        mat[i][8] = b[i];
    }
    for (int i = 0; i < 8; i++) {
        int max_r = i;
        for (int r = i + 1; r < 8; r++) {
            if (std::abs(mat[r][i]) > std::abs(mat[max_r][i])) max_r = r;
        }
        for (int c = 0; c <= 8; c++) std::swap(mat[i][c], mat[max_r][c]);
        double pivot = mat[i][i];
        if (std::abs(pivot) < 1e-9) pivot = 1e-9;
        for (int c = 0; c <= 8; c++) mat[i][c] /= pivot;
        for (int r = 0; r < 8; r++) {
            if (r != i) {
                double factor = mat[r][i];
                for (int c = 0; c <= 8; c++) mat[r][c] -= factor * mat[i][c];
            }
        }
    }
    for (int i = 0; i < 8; i++) x[i] = mat[i][8];
}

static std::vector<uint8_t> get_rotate_crop_bgr(const uint8_t* rgba,
                                                int src_w, int src_h, int src_stride,
                                                const std::vector<Point2f>& ordered_pts,
                                                int& out_w, int& out_h) {
    Point2f tl = ordered_pts[0];
    Point2f tr = ordered_pts[1];
    Point2f br = ordered_pts[2];
    Point2f bl = ordered_pts[3];

    // Fast-path: Check if polygon is approximately axis-aligned (angle ~ 0° or 90°)
    bool is_axis_aligned = (std::abs(tl.x - bl.x) <= 3.0f && std::abs(tr.x - br.x) <= 3.0f &&
                            std::abs(tl.y - tr.y) <= 3.0f && std::abs(bl.y - br.y) <= 3.0f);

    if (is_axis_aligned) {
        int x0 = std::max(0, std::min(src_w - 1, (int)std::floor(std::min({tl.x, tr.x, br.x, bl.x}))));
        int y0 = std::max(0, std::min(src_h - 1, (int)std::floor(std::min({tl.y, tr.y, br.y, bl.y}))));
        int x1 = std::max(0, std::min(src_w, (int)std::ceil(std::max({tl.x, tr.x, br.x, bl.x}))));
        int y1 = std::max(0, std::min(src_h, (int)std::ceil(std::max({tl.y, tr.y, br.y, bl.y}))));
        int cw = std::max(1, x1 - x0);
        int ch = std::max(1, y1 - y0);

        std::vector<uint8_t> crop(cw * ch * 3);
        for (int y = 0; y < ch; y++) {
            const uint8_t* src_p = rgba + (y0 + y) * src_stride + x0 * 4;
            uint8_t* dst_p = crop.data() + y * cw * 3;
            for (int x = 0; x < cw; x++) {
                dst_p[x * 3 + 0] = src_p[x * 4 + 2]; // B
                dst_p[x * 3 + 1] = src_p[x * 4 + 1]; // G
                dst_p[x * 3 + 2] = src_p[x * 4 + 0]; // R
            }
        }

        if (ch > cw) {
            std::vector<uint8_t> rotated(cw * ch * 3);
            int rot_w = ch;
            int rot_h = cw;
            for (int y = 0; y < ch; y++) {
                for (int x = 0; x < cw; x++) {
                    int rx = y;
                    int ry = cw - 1 - x;
                    int s_idx = (y * cw + x) * 3;
                    int d_idx = (ry * rot_w + rx) * 3;
                    rotated[d_idx + 0] = crop[s_idx + 0];
                    rotated[d_idx + 1] = crop[s_idx + 1];
                    rotated[d_idx + 2] = crop[s_idx + 2];
                }
            }
            out_w = rot_w;
            out_h = rot_h;
            return rotated;
        }

        out_w = cw;
        out_h = ch;
        return crop;
    }

    // General perspective crop for slanted text
    float wA = std::hypot(br.x - bl.x, br.y - bl.y);
    float wB = std::hypot(tr.x - tl.x, tr.y - tl.y);
    int maxW = std::max(1, (int)std::round(std::max(wA, wB)));

    float hA = std::hypot(tr.x - br.x, tr.y - br.y);
    float hB = std::hypot(tl.x - bl.x, tl.y - bl.y);
    int maxH = std::max(1, (int)std::round(std::max(hA, hB)));

    double src_xy[4][2] = { {tl.x, tl.y}, {tr.x, tr.y}, {br.x, br.y}, {bl.x, bl.y} };
    double dst_xy[4][2] = { {0, 0}, {(double)maxW - 1, 0}, {(double)maxW - 1, (double)maxH - 1}, {0, (double)maxH - 1} };

    double A[8][8] = {0};
    double B[8] = {0};

    for (int i = 0; i < 4; i++) {
        double u = dst_xy[i][0];
        double v = dst_xy[i][1];
        double x = src_xy[i][0];
        double y = src_xy[i][1];

        A[i * 2][0] = u; A[i * 2][1] = v; A[i * 2][2] = 1;
        A[i * 2][6] = -u * x; A[i * 2][7] = -v * x;
        B[i * 2] = x;

        A[i * 2 + 1][3] = u; A[i * 2 + 1][4] = v; A[i * 2 + 1][5] = 1;
        A[i * 2 + 1][6] = -u * y; A[i * 2 + 1][7] = -v * y;
        B[i * 2 + 1] = y;
    }

    double H_inv[8];
    solve_3x3(A, B, H_inv);

    std::vector<uint8_t> crop(maxW * maxH * 3);

    for (int y = 0; y < maxH; y++) {
        for (int x = 0; x < maxW; x++) {
            double denom = H_inv[6] * x + H_inv[7] * y + 1.0;
            if (std::abs(denom) < 1e-9) denom = 1e-9;
            int sx = (int)std::round((H_inv[0] * x + H_inv[1] * y + H_inv[2]) / denom);
            int sy = (int)std::round((H_inv[3] * x + H_inv[4] * y + H_inv[5]) / denom);

            sx = std::max(0, std::min(src_w - 1, sx));
            sy = std::max(0, std::min(src_h - 1, sy));

            const uint8_t* p = rgba + sy * src_stride + sx * 4;
            int out_idx = (y * maxW + x) * 3;
            crop[out_idx + 0] = p[2]; // B
            crop[out_idx + 1] = p[1]; // G
            crop[out_idx + 2] = p[0]; // R
        }
    }

    if (maxH > maxW) {
        std::vector<uint8_t> rotated(maxW * maxH * 3);
        int rot_w = maxH;
        int rot_h = maxW;
        for (int y = 0; y < maxH; y++) {
            for (int x = 0; x < maxW; x++) {
                int rx = y;
                int ry = maxW - 1 - x;
                int s_idx = (y * maxW + x) * 3;
                int d_idx = (ry * rot_w + rx) * 3;
                rotated[d_idx + 0] = crop[s_idx + 0];
                rotated[d_idx + 1] = crop[s_idx + 1];
                rotated[d_idx + 2] = crop[s_idx + 2];
            }
        }
        out_w = rot_w;
        out_h = rot_h;
        return rotated;
    }

    out_w = maxW;
    out_h = maxH;
    return crop;
}

// -----------------------------------------------------------------------------
// Furigana Pair Classification
// -----------------------------------------------------------------------------

static bool is_furigana_pair(const TextLine& sub, const TextLine& main_line, bool is_vertical) {
    if (sub.text.empty() || main_line.text.empty()) return false;

    if (contains_kanji(sub.text)) return false;
    if (has_dialogue_punctuation(sub.text)) return false;
    if (utf8_to_codepoints(sub.text).size() > 7) return false;
    if (!contains_kanji(main_line.text)) return false;

    float sub_w = sub.xmax - sub.xmin;
    float sub_h = sub.ymax - sub.ymin;
    float main_w = main_line.xmax - main_line.xmin;
    float main_h = main_line.ymax - main_line.ymin;

    float sub_area = sub_w * sub_h;
    float main_area = main_w * main_h;

    if (is_vertical) {
        if (sub.cx <= main_line.cx) return false;
        float dx = sub.xmin - main_line.xmax;
        if (dx < -main_w * 0.40f || dx > main_w * 1.50f) return false;

        float overlap_y = std::min(sub.ymax, main_line.ymax) - std::max(sub.ymin, main_line.ymin);
        if (overlap_y <= 0 || (overlap_y / std::max(1.0f, sub_h)) < 0.40f) return false;

        bool is_short_ruby = (sub_h <= main_h * 0.60f);
        bool is_thin = (sub_w <= main_w * 0.55f);
        bool is_small_area = (sub_area <= main_area * 0.35f);
        return is_short_ruby || is_thin || is_small_area;
    } else {
        if (sub.cy >= main_line.cy) return false;
        float dy = main_line.ymin - sub.ymax;
        if (dy < -main_h * 0.40f || dy > main_h * 1.50f) return false;

        float overlap_x = std::min(sub.xmax, main_line.xmax) - std::max(sub.xmin, main_line.xmin);
        if (overlap_x <= 0 || (overlap_x / std::max(1.0f, sub_w)) < 0.40f) return false;

        bool is_short_ruby = (sub_w <= main_w * 0.60f);
        bool is_thin = (sub_h <= main_h * 0.55f);
        bool is_small_area = (sub_area <= main_area * 0.35f);
        return is_short_ruby || is_thin || is_small_area;
    }
}

// -----------------------------------------------------------------------------
// Reading Order Sorting
// -----------------------------------------------------------------------------

static std::vector<TextLine> sort_reading_order(std::vector<TextLine> boxes, bool is_vertical) {
    if (boxes.empty()) return {};

    if (is_vertical) {
        std::sort(boxes.begin(), boxes.end(), [](const TextLine& a, const TextLine& b) {
            return a.cx > b.cx;
        });

        std::vector<std::vector<TextLine>> columns;
        for (const auto& b : boxes) {
            bool placed = false;
            for (auto& col : columns) {
                float col_cx = 0, col_w = 0;
                for (const auto& cb : col) {
                    col_cx += cb.cx;
                    col_w += (cb.xmax - cb.xmin);
                }
                col_cx /= col.size();
                col_w /= col.size();
                float b_w = b.xmax - b.xmin;

                if (std::abs(b.cx - col_cx) < std::max(col_w, b_w) * 0.60f) {
                    col.push_back(b);
                    placed = true;
                    break;
                }
            }
            if (!placed) {
                columns.push_back({b});
            }
        }

        std::sort(columns.begin(), columns.end(), [](const std::vector<TextLine>& a, const std::vector<TextLine>& b) {
            float mean_a = 0, mean_b = 0;
            for (const auto& l : a) mean_a += l.cx;
            for (const auto& l : b) mean_b += l.cx;
            return (mean_a / a.size()) > (mean_b / b.size());
        });

        std::vector<TextLine> result;
        for (auto& col : columns) {
            std::sort(col.begin(), col.end(), [](const TextLine& a, const TextLine& b) {
                return a.ymin < b.ymin;
            });
            result.insert(result.end(), col.begin(), col.end());
        }
        return result;
    } else {
        std::sort(boxes.begin(), boxes.end(), [](const TextLine& a, const TextLine& b) {
            return a.cy < b.cy;
        });

        std::vector<std::vector<TextLine>> rows;
        for (const auto& b : boxes) {
            bool placed = false;
            for (auto& r : rows) {
                float row_cy = 0, row_h = 0;
                for (const auto& rb : r) {
                    row_cy += rb.cy;
                    row_h += (rb.ymax - rb.ymin);
                }
                row_cy /= r.size();
                row_h /= r.size();
                float b_h = b.ymax - b.ymin;

                if (std::abs(b.cy - row_cy) < std::max(row_h, b_h) * 0.60f) {
                    r.push_back(b);
                    placed = true;
                    break;
                }
            }
            if (!placed) {
                rows.push_back({b});
            }
        }

        std::sort(rows.begin(), rows.end(), [](const std::vector<TextLine>& a, const std::vector<TextLine>& b) {
            float mean_a = 0, mean_b = 0;
            for (const auto& l : a) mean_a += l.cy;
            for (const auto& l : b) mean_b += l.cy;
            return (mean_a / a.size()) < (mean_b / b.size());
        });

        std::vector<TextLine> result;
        for (auto& r : rows) {
            std::sort(r.begin(), r.end(), [](const TextLine& a, const TextLine& b) {
                return a.xmin < b.xmin;
            });
            result.insert(result.end(), r.begin(), r.end());
        }
        return result;
    }
}

// -----------------------------------------------------------------------------
// MangaOcrEngine Implementation
// -----------------------------------------------------------------------------

MangaOcrEngine::MangaOcrEngine() {}
MangaOcrEngine::~MangaOcrEngine() {}

bool MangaOcrEngine::init(AAssetManager* mgr,
                          const char* det_param_path,
                          const char* det_bin_path,
                          const char* rec_param_path,
                          const char* rec_bin_path,
                          const char* dict_path,
                          int num_threads) {
    num_threads_ = std::max(1, num_threads);

    det_net_ = std::make_unique<ncnn::Net>();
    rec_net_ = std::make_unique<ncnn::Net>();

    det_net_->opt.use_vulkan_compute = false;
    det_net_->opt.num_threads = num_threads_;
    det_net_->opt.use_fp16_storage = true;
    det_net_->opt.use_fp16_arithmetic = true;
    det_net_->opt.use_fp16_packed = true;

    rec_net_->opt.use_vulkan_compute = false;
    rec_net_->opt.num_threads = num_threads_;
    rec_net_->opt.use_fp16_storage = true;
    rec_net_->opt.use_fp16_arithmetic = true;
    rec_net_->opt.use_fp16_packed = true;

    if (det_net_->load_param(mgr, det_param_path) != 0 ||
        det_net_->load_model(mgr, det_bin_path) != 0) {
        LOGE("Failed to load detection model from assets: %s, %s", det_param_path, det_bin_path);
        return false;
    }

    if (rec_net_->load_param(mgr, rec_param_path) != 0 ||
        rec_net_->load_model(mgr, rec_bin_path) != 0) {
        LOGE("Failed to load recognition model from assets: %s, %s", rec_param_path, rec_bin_path);
        return false;
    }

    AAsset* dict_asset = AAssetManager_open(mgr, dict_path, AASSET_MODE_BUFFER);
    if (!dict_asset) {
        LOGE("Failed to open dictionary asset: %s", dict_path);
        return false;
    }

    off_t size = AAsset_getLength(dict_asset);
    std::string dict_content(size, '\0');
    AAsset_read(dict_asset, &dict_content[0], size);
    AAsset_close(dict_asset);

    vocab_.clear();
    vocab_.push_back("");

    std::stringstream ss(dict_content);
    std::string line;
    while (std::getline(ss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        vocab_.push_back(line);
    }
    vocab_.push_back(" ");

    LOGI("Manga OCR Engine initialized successfully! Vocab size: %zu", vocab_.size());
    loaded_ = true;
    return true;
}

bool MangaOcrEngine::init(const char* det_param_path,
                          const char* det_bin_path,
                          const char* rec_param_path,
                          const char* rec_bin_path,
                          const char* dict_path,
                          int num_threads) {
    num_threads_ = std::max(1, num_threads);

    det_net_ = std::make_unique<ncnn::Net>();
    rec_net_ = std::make_unique<ncnn::Net>();

    det_net_->opt.use_vulkan_compute = false;
    det_net_->opt.num_threads = num_threads_;
    det_net_->opt.use_fp16_storage = true;
    det_net_->opt.use_fp16_arithmetic = true;
    det_net_->opt.use_fp16_packed = true;

    rec_net_->opt.use_vulkan_compute = false;
    rec_net_->opt.num_threads = num_threads_;
    rec_net_->opt.use_fp16_storage = true;
    rec_net_->opt.use_fp16_arithmetic = true;
    rec_net_->opt.use_fp16_packed = true;

    if (det_net_->load_param(det_param_path) != 0 ||
        det_net_->load_model(det_bin_path) != 0) {
        LOGE("Failed to load detection model from files: %s, %s", det_param_path, det_bin_path);
        return false;
    }

    if (rec_net_->load_param(rec_param_path) != 0 ||
        rec_net_->load_model(rec_bin_path) != 0) {
        LOGE("Failed to load recognition model from files: %s, %s", rec_param_path, rec_bin_path);
        return false;
    }

    FILE* fp = fopen(dict_path, "rb");
    if (!fp) {
        LOGE("Failed to open dictionary file: %s", dict_path);
        return false;
    }
    fseek(fp, 0, SEEK_END);
    long size = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    std::string dict_content(size > 0 ? (size_t)size : 0, '\0');
    if (size > 0) fread(&dict_content[0], 1, (size_t)size, fp);
    fclose(fp);

    vocab_.clear();
    vocab_.push_back("");

    std::stringstream ss(dict_content);
    std::string line;
    while (std::getline(ss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        vocab_.push_back(line);
    }
    vocab_.push_back(" ");

    LOGI("Manga OCR Engine initialized from files! Vocab size: %zu", vocab_.size());
    loaded_ = true;
    return true;
}

std::vector<TextLine> MangaOcrEngine::process(const uint8_t* rgba_pixels,
                                              int width,
                                              int height,
                                              int stride,
                                              const OcrParams& params,
                                              OcrTiming& timing) {
    if (!loaded_ || width <= 0 || height <= 0) return {};

    auto t_start = std::chrono::high_resolution_clock::now();

    // 1. Detection Preprocessing: Fast Direct Resize from RGBA Pixels
    auto t_prep_start = std::chrono::high_resolution_clock::now();

    int target_max = std::max(height, width);
    float scale = (target_max > 960) ? 960.0f / target_max
                                     : ((target_max < 480) ? std::max(1.0f, 480.0f / target_max) : 1.0f);
    int th = std::max((int)std::round(height * scale / 32.0f) * 32, 64);
    int tw = std::max((int)std::round(width * scale / 32.0f) * 32, 64);

    const float mean_vals[3] = { 0.485f * 255.0f, 0.456f * 255.0f, 0.406f * 255.0f };
    const float norm_vals[3] = { 1.0f / (0.229f * 255.0f), 1.0f / (0.224f * 255.0f), 1.0f / (0.225f * 255.0f) };

    // Direct resize without copying giant 10MB pad buffer!
    ncnn::Mat det_in = ncnn::Mat::from_pixels_resize(
        rgba_pixels, ncnn::Mat::PIXEL_RGBA2RGB, width, height, stride, tw, th);
    det_in.substract_mean_normalize(mean_vals, norm_vals);

    auto t_prep_end = std::chrono::high_resolution_clock::now();
    timing.prep_ms = (long)std::chrono::duration_cast<std::chrono::milliseconds>(t_prep_end - t_prep_start).count();

    // 2. Detection Forward Pass
    auto t_det_start = std::chrono::high_resolution_clock::now();

    det_net_->opt.num_threads = params.num_threads;
    ncnn::Extractor det_ex = det_net_->create_extractor();
    det_ex.input("input", det_in);

    ncnn::Mat pred_map;
    det_ex.extract("output", pred_map);

    auto t_det_end = std::chrono::high_resolution_clock::now();
    timing.det_ms = (long)std::chrono::duration_cast<std::chrono::milliseconds>(t_det_end - t_det_start).count();

    // 3. Detection Postprocessing: Binarization, Contours, BoxScore, Unclip, MinAreaRect
    auto t_post_start = std::chrono::high_resolution_clock::now();

    int map_w = pred_map.w;
    int map_h = pred_map.h;
    std::vector<uint8_t> binary_mask(map_w * map_h, 0);

    for (int y = 0; y < map_h; y++) {
        const float* row = pred_map.row(y);
        uint8_t* mask_row = binary_mask.data() + y * map_w;
        for (int x = 0; x < map_w; x++) {
            if (row[x] > params.thresh) {
                mask_row[x] = 255;
            }
        }
    }

    std::vector<std::vector<Point2f>> contours = find_contours_binary(binary_mask.data(), map_w, map_h);
    std::vector<TextLine> raw_boxes;
    raw_boxes.reserve(contours.size());

    for (const auto& cnt : contours) {
        if (cnt.size() < 4) continue;

        Point2f center_cnt;
        float rw_cnt, rh_cnt, angle_cnt;
        std::vector<Point2f> box_4pts_cnt;
        min_area_rect(cnt, center_cnt, rw_cnt, rh_cnt, angle_cnt, box_4pts_cnt);

        if (std::max(rw_cnt, rh_cnt) < 4.0f) continue;

        float score = box_score_oriented(pred_map, box_4pts_cnt);
        if (score < params.box_thresh) continue;

        std::vector<Point2f> unclipped = unclip_polygon(cnt, params.unclip_ratio);
        if (unclipped.size() < 4) continue;

        for (auto& p : unclipped) {
            p.x = p.x * ((float)width / tw);
            p.y = p.y * ((float)height / th);
        }

        Point2f center;
        float rw, rh, angle;
        std::vector<Point2f> box_4pts;
        min_area_rect(unclipped, center, rw, rh, angle, box_4pts);

        rw += 4.0f;
        rh += 4.0f;
        float u_x = std::cos(angle);
        float u_y = std::sin(angle);
        float v_x = -u_y;
        float v_y = u_x;
        float h_w = rw * 0.5f;
        float h_h = rh * 0.5f;

        box_4pts.resize(4);
        box_4pts[0] = Point2f(center.x - h_w * u_x - h_h * v_x, center.y - h_w * u_y - h_h * v_y);
        box_4pts[1] = Point2f(center.x + h_w * u_x - h_h * v_x, center.y + h_w * u_y - h_h * v_y);
        box_4pts[2] = Point2f(center.x + h_w * u_x + h_h * v_x, center.y + h_w * u_y + h_h * v_y);
        box_4pts[3] = Point2f(center.x - h_w * u_x + h_h * v_x, center.y - h_w * u_y + h_h * v_y);

        for (auto& p : box_4pts) {
            p.x = clamp(p.x, 0.0f, (float)width);
            p.y = clamp(p.y, 0.0f, (float)height);
        }

        float xmin = box_4pts[0].x, xmax = box_4pts[0].x;
        float ymin = box_4pts[0].y, ymax = box_4pts[0].y;
        for (const auto& p : box_4pts) {
            xmin = std::min(xmin, p.x); xmax = std::max(xmax, p.x);
            ymin = std::min(ymin, p.y); ymax = std::max(ymax, p.y);
        }

        if ((xmax - xmin) < 6.0f || (ymax - ymin) < 6.0f) continue;

        order_corners(box_4pts);

        TextLine line;
        line.score = score;
        line.pts = box_4pts;
        line.xmin = xmin;
        line.xmax = xmax;
        line.ymin = ymin;
        line.ymax = ymax;
        line.cx = (xmin + xmax) * 0.5f;
        line.cy = (ymin + ymax) * 0.5f;
        line.is_vertical = (ymax - ymin) >= (xmax - xmin);
        line.is_furigana = false;
        raw_boxes.push_back(line);
    }

    timing.raw_box_count = (int)raw_boxes.size();

    // Orientation Voting
    float vert_weight = 0.0f;
    float horiz_weight = 0.0f;
    for (const auto& b : raw_boxes) {
        float bw = b.xmax - b.xmin;
        float bh = b.ymax - b.ymin;
        float area = bw * bh;
        if (bh > bw * 1.1f) vert_weight += area;
        else if (bw > bh * 1.1f) horiz_weight += area;
        else {
            if (height >= width) vert_weight += area * 0.5f;
            else horiz_weight += area * 0.5f;
        }
    }
    bool is_page_vertical = vert_weight >= horiz_weight;

    // Reading Order Sorting
    std::vector<TextLine> sorted_boxes = sort_reading_order(raw_boxes, is_page_vertical);

    auto t_post_end = std::chrono::high_resolution_clock::now();
    timing.post_ms = (long)std::chrono::duration_cast<std::chrono::milliseconds>(t_post_end - t_post_start).count();

    // 4. Cropping & Parallel Recognition
    auto t_rec_start = std::chrono::high_resolution_clock::now();
    int num_boxes = (int)sorted_boxes.size();
    std::vector<std::string> rec_results(num_boxes);
    std::vector<std::vector<float>> rec_char_spans(num_boxes);

    const float rec_mean[3] = { 127.5f, 127.5f, 127.5f };
    const float rec_norm[3] = { 1.0f / 127.5f, 1.0f / 127.5f, 1.0f / 127.5f };

    #pragma omp parallel for num_threads(params.num_threads) schedule(dynamic)
    for (int i = 0; i < num_boxes; i++) {
        const auto& b = sorted_boxes[i];
        int crop_w = 0, crop_h = 0;
        std::vector<uint8_t> crop_bgr = get_rotate_crop_bgr(
            rgba_pixels, width, height, stride, b.pts, crop_w, crop_h);

        if (crop_bgr.empty() || crop_w < 2 || crop_h < 2) continue;

        int target_w = std::max(16, std::min(640, (int)std::round(48.0f * crop_w / std::max(1, crop_h))));

        ncnn::Mat rec_in = ncnn::Mat::from_pixels_resize(
            crop_bgr.data(), ncnn::Mat::PIXEL_BGR2RGB, crop_w, crop_h, crop_w * 3, target_w, 48);
        rec_in.substract_mean_normalize(rec_mean, rec_norm);

        ncnn::Extractor rec_ex = rec_net_->create_extractor();
        rec_ex.input("input", rec_in);

        ncnn::Mat rec_out;
        rec_ex.extract("output", rec_out);

        std::string line_text;
        struct RawTokenSpan { int utf16_len; float t_start; float t_end; };
        std::vector<RawTokenSpan> token_spans;
        int prev_idx = -1;

        if (rec_out.dims == 2 && rec_out.h > 0) {
            for (int t = 0; t < rec_out.h; t++) {
                const float* ptr = rec_out.row(t);
                int max_idx = 0;
                float max_val = ptr[0];
                for (int v = 1; v < rec_out.w; v++) {
                    if (ptr[v] > max_val) {
                        max_val = ptr[v];
                        max_idx = v;
                    }
                }
                if (max_idx != 0 && max_idx != prev_idx) {
                    if (max_idx < (int)vocab_.size()) {
                        const std::string& tok = vocab_[max_idx];
                        int utf16_count = 0;
                        for (size_t k = 0; k < tok.size(); k++) {
                            unsigned char ch = (unsigned char)tok[k];
                            if ((ch & 0xC0) != 0x80) {
                                utf16_count += ((ch & 0xF8) == 0xF0) ? 2 : 1;
                            }
                        }
                        line_text += tok;
                        token_spans.push_back({ std::max(1, utf16_count), (float)t, (float)(t + 1) });
                    }
                } else if (max_idx != 0 && max_idx == prev_idx && !token_spans.empty()) {
                    token_spans.back().t_end = (float)(t + 1);
                }
                prev_idx = max_idx;
            }
        }

        // Expand token spans to per-UTF-16-code-unit intervals [s, e] normalized to [0, 1]
        std::vector<std::pair<float, float>> char_intervals;
        if (!token_spans.empty() && rec_out.h > 0) {
            const float inv_T = 1.0f / (float)rec_out.h;
            for (size_t ti = 0; ti < token_spans.size(); ti++) {
                float s = token_spans[ti].t_start - 0.5f;
                float e = token_spans[ti].t_end + 0.5f;
                if (ti > 0) {
                    float prev_mid = 0.5f * (token_spans[ti - 1].t_end + token_spans[ti].t_start);
                    s = std::max(s, prev_mid);
                }
                if (ti + 1 < token_spans.size()) {
                    float next_mid = 0.5f * (token_spans[ti].t_end + token_spans[ti + 1].t_start);
                    e = std::min(e, next_mid);
                }
                s = clamp(s * inv_T, 0.0f, 1.0f);
                e = clamp(e * inv_T, s, 1.0f);
                int n = token_spans[ti].utf16_len;
                for (int c = 0; c < n; c++) {
                    float c0 = s + (e - s) * ((float)c / (float)n);
                    float c1 = s + (e - s) * ((float)(c + 1) / (float)n);
                    char_intervals.emplace_back(c0, c1);
                }
            }
        }

        while (!line_text.empty() && (line_text.front() == ' ' || line_text.front() == '\t')) {
            line_text.erase(line_text.begin());
            if (!char_intervals.empty()) char_intervals.erase(char_intervals.begin());
        }
        while (!line_text.empty() && (line_text.back() == ' ' || line_text.back() == '\t')) {
            line_text.pop_back();
            if (!char_intervals.empty()) char_intervals.pop_back();
        }

        std::vector<float> flat_spans;
        flat_spans.reserve(char_intervals.size() * 2);
        for (const auto& iv : char_intervals) {
            flat_spans.push_back(iv.first);
            flat_spans.push_back(iv.second);
        }

        rec_results[i] = std::move(line_text);
        rec_char_spans[i] = std::move(flat_spans);
    }

    std::vector<TextLine> recognized_lines;
    recognized_lines.reserve(num_boxes);
    for (int i = 0; i < num_boxes; i++) {
        if (!rec_results[i].empty()) {
            sorted_boxes[i].text = std::move(rec_results[i]);
            sorted_boxes[i].char_spans = std::move(rec_char_spans[i]);
            recognized_lines.push_back(sorted_boxes[i]);
        }
    }

    // 5. Semantic & Geometry Furigana check
    if (recognized_lines.size() > 1) {
        for (size_t i = 0; i < recognized_lines.size(); i++) {
            for (size_t j = 0; j < recognized_lines.size(); j++) {
                if (i == j) continue;
                if (is_furigana_pair(recognized_lines[i], recognized_lines[j], is_page_vertical)) {
                    recognized_lines[i].is_furigana = true;
                    break;
                }
            }
        }
    }

    auto t_rec_end = std::chrono::high_resolution_clock::now();
    timing.rec_ms = (long)std::chrono::duration_cast<std::chrono::milliseconds>(t_rec_end - t_rec_start).count();

    // 6. Filter furigana if requested and assign order ID
    std::vector<TextLine> final_lines;
    int order = 1;
    for (auto& l : recognized_lines) {
        if (params.filter_furigana && l.is_furigana) {
            continue;
        }
        l.order_id = order++;
        final_lines.push_back(l);
    }

    auto t_end = std::chrono::high_resolution_clock::now();
    timing.total_ms = (long)std::chrono::duration_cast<std::chrono::milliseconds>(t_end - t_start).count();

    return final_lines;
}

} // namespace manga_ocr
