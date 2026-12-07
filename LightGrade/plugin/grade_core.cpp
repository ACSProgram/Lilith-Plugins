// LightGrade 核心实现。
#include "grade_core.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <condition_variable>
#include <functional>
#include <limits>
#include <mutex>
#include <new>
#include <thread>
#include <vector>

namespace {

inline float Clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline int   Clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float Sqr(float v) { return v * v; }

struct ProgressState {
    GradeProgressCallback callback;
    void* context;
    int lastDone = 0;
};

// 让宿主每块调用复用同一组工作线程，避免逐块创建和销毁 std::thread。
class RowWorkerPool {
public:
    RowWorkerPool() {
        int count = (int)std::thread::hardware_concurrency();
        if (count < 2) return;
        if (count > 8) count = 8;
        try {
            workers_.reserve((size_t)count - 1);
            for (int i = 1; i < count; i++) workers_.emplace_back([this, i] { Worker(i); });
        } catch (...) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                stopping_ = true;
                ++generation_;
            }
            workAvailable_.notify_all();
            for (std::thread& worker : workers_)
                if (worker.joinable()) worker.join();
            workers_.clear();
        }
    }

    ~RowWorkerPool() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            ++generation_;
        }
        workAvailable_.notify_all();
        for (std::thread& worker : workers_) worker.join();
    }

    void Run(int yFrom, int yTo, int threadCount,
             const std::function<void(int, int)>& processRows) {
        if (threadCount <= 1 || workers_.empty()) {
            processRows(yFrom, yTo);
            return;
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            yFrom_ = yFrom;
            yTo_ = yTo;
            threadCount_ = (std::min)(threadCount, (int)workers_.size() + 1);
            processRows_ = &processRows;
            pendingWorkers_ = threadCount_ - 1;
            ++generation_;
        }
        workAvailable_.notify_all();

        int split = yFrom + (yTo - yFrom) / threadCount_;
        processRows(yFrom, split);

        std::unique_lock<std::mutex> lock(mutex_);
        workFinished_.wait(lock, [this] { return pendingWorkers_ == 0; });
        processRows_ = nullptr;
    }

private:
    void Worker(int index) {
        size_t observedGeneration = 0;
        for (;;) {
            std::unique_lock<std::mutex> lock(mutex_);
            workAvailable_.wait(lock, [this, observedGeneration] {
                return stopping_ || generation_ != observedGeneration;
            });
            if (stopping_) return;
            observedGeneration = generation_;
            int threadCount = threadCount_;
            if (index >= threadCount) continue;
            int yFrom = yFrom_ + (yTo_ - yFrom_) * index / threadCount;
            int yTo = yFrom_ + (yTo_ - yFrom_) * (index + 1) / threadCount;
            const std::function<void(int, int)>* processRows = processRows_;
            lock.unlock();
            (*processRows)(yFrom, yTo);
            lock.lock();
            if (--pendingWorkers_ == 0) workFinished_.notify_one();
        }
    }

    std::mutex mutex_;
    std::condition_variable workAvailable_;
    std::condition_variable workFinished_;
    std::vector<std::thread> workers_;
    const std::function<void(int, int)>* processRows_ = nullptr;
    int yFrom_ = 0;
    int yTo_ = 0;
    int threadCount_ = 1;
    int pendingWorkers_ = 0;
    size_t generation_ = 0;
    bool stopping_ = false;
};

RowWorkerPool& GetRowWorkerPool() {
    static thread_local RowWorkerPool pool;
    return pool;
}

bool ForwardProgress(int done, int total, void* context) {
    ProgressState* state = (ProgressState*)context;
    if (done <= state->lastDone) return true;
    state->lastDone = done;
    return !state->callback || state->callback(done, total, state->context);
}

inline float SmoothStep(float a, float b, float x) {
    if (b <= a) return x >= b ? 1.f : 0.f;
    float t = Clampf((x - a) / (b - a), 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

// 软压缩频带增益，避免 clarity 出白边/黑边。
inline float SoftClip(float d) { return d / (1.f + 0.32f * std::fabs(d)); }

// -----------------------------------------------------------------------------
// sRGB LUT
// -----------------------------------------------------------------------------

float g_srgbDecode[256];
float g_srgbEncode[4097];

float SrgbEncodeF(float x) {
    if (x <= 0.f) return 0.f;
    if (x >= 1.f) return 1.f;
    if (x <= 0.0031308f) return 12.92f * x;
    return 1.055f * std::pow(x, 1.f / 2.4f) - 0.055f;
}

float SrgbDecodeF(float x) {
    if (x <= 0.f) return 0.f;
    if (x <= 0.04045f) return x / 12.92f;
    return std::pow((x + 0.055f) / 1.055f, 2.4f);
}

void EnsureSrgbLut() {
    static bool done = false;
    if (done) return;
    done = true;
    for (int i = 0; i < 256; i++) g_srgbDecode[i] = SrgbDecodeF((float)i / 255.f);
    for (int i = 0; i <= 4096; i++) g_srgbEncode[i] = SrgbEncodeF((float)i / 4096.f);
}

float SrgbEncodeLut(float x) {
    x = Clampf(x, 0.f, 1.f);
    float f = x * 4096.f;
    int i = (int)f;
    if (i >= 4096) return 1.f;
    float t = f - (float)i;
    return g_srgbEncode[i] * (1.f - t) + g_srgbEncode[i + 1] * t;
}

// -----------------------------------------------------------------------------
// 白平衡：Planckian 白点 + Bradford 适配，最后取通道增益
// -----------------------------------------------------------------------------

struct Mat3 { float m[9]; };

Mat3 MatIdentity() {
    Mat3 r{};
    r.m[0] = r.m[4] = r.m[8] = 1.f;
    return r;
}

Mat3 MatMul(const Mat3& a, const Mat3& b) {
    Mat3 r{};
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            float s = 0.f;
            for (int k = 0; k < 3; k++) s += a.m[i * 3 + k] * b.m[k * 3 + j];
            r.m[i * 3 + j] = s;
        }
    return r;
}

Mat3 MatInv(const Mat3& a) {
    float det = a.m[0] * (a.m[4] * a.m[8] - a.m[5] * a.m[7])
              - a.m[1] * (a.m[3] * a.m[8] - a.m[5] * a.m[6])
              + a.m[2] * (a.m[3] * a.m[7] - a.m[4] * a.m[6]);
    if (std::fabs(det) < 1e-12f) return MatIdentity();
    float id = 1.f / det;
    Mat3 r{};
    r.m[0] = (a.m[4] * a.m[8] - a.m[5] * a.m[7]) * id;
    r.m[1] = (a.m[2] * a.m[7] - a.m[1] * a.m[8]) * id;
    r.m[2] = (a.m[1] * a.m[5] - a.m[2] * a.m[4]) * id;
    r.m[3] = (a.m[5] * a.m[6] - a.m[3] * a.m[8]) * id;
    r.m[4] = (a.m[0] * a.m[8] - a.m[2] * a.m[6]) * id;
    r.m[5] = (a.m[2] * a.m[3] - a.m[0] * a.m[5]) * id;
    r.m[6] = (a.m[3] * a.m[7] - a.m[4] * a.m[6]) * id;
    r.m[7] = (a.m[1] * a.m[6] - a.m[0] * a.m[7]) * id;
    r.m[8] = (a.m[0] * a.m[4] - a.m[1] * a.m[3]) * id;
    return r;
}

void MatApply(const Mat3& m, const float in[3], float out[3]) {
    for (int i = 0; i < 3; i++)
        out[i] = m.m[i * 3 + 0] * in[0] + m.m[i * 3 + 1] * in[1] + m.m[i * 3 + 2] * in[2];
}

// 普朗克黑体轨迹 xy（Kim et al. 近似，4000K 以上分支）
void PlanckXY(float T, float& x, float& y) {
    float t = Clampf(T, 4000.f, 25000.f);
    float t2 = t * t;
    float t3 = t2 * t;
    x = -3.0258469e9f / t3 + 2.1070379e6f / t2 + 0.2226347e3f / t + 0.240390f;
    y = 3.0817580e9f / t3 - 5.8733867e6f / t2 + 3.75112997e3f / t - 0.37001483f;
    if (y < 1e-4f) y = 1e-4f;
}

Mat3 BradfordAdapt(float srcT, float dstT) {
    float x1, y1, x2, y2;
    PlanckXY(srcT, x1, y1);
    PlanckXY(dstT, x2, y2);
    float w1[3] = { x1 / y1, 1.f, (1.f - x1 - y1) / y1 };
    float w2[3] = { x2 / y2, 1.f, (1.f - x2 - y2) / y2 };

    Mat3 A{};
    A.m[0] = 0.8951f;  A.m[1] = 0.2664f;  A.m[2] = -0.1614f;
    A.m[3] = -0.7502f; A.m[4] = 1.7135f;  A.m[5] = 0.0367f;
    A.m[6] = 0.0389f;  A.m[7] = -0.0685f; A.m[8] = 1.0296f;

    float c1[3], c2[3];
    MatApply(A, w1, c1);
    MatApply(A, w2, c2);

    Mat3 D = MatIdentity();
    for (int i = 0; i < 3; i++) {
        float d = (std::fabs(c1[i]) > 1e-6f) ? c2[i] / c1[i] : 1.f;
        D.m[i * 3 + i] = d;
    }
    return MatMul(MatInv(A), MatMul(D, A));
}

void WhiteBalanceGains(float temp, float tint, float g[3]) {
    // 手调的暖/冷轴：比完整色适应矩阵更可控，也更接近 LR 滑块的手感。
    float t = Clampf(temp, -100.f, 100.f) * 0.01f;
    float ti = Clampf(tint, -100.f, 100.f) * 0.01f;

    g[0] = 1.f + 0.24f * t;
    g[1] = 1.f + 0.03f * t;
    g[2] = 1.f - 0.26f * t;

    g[0] *= 1.f + 0.05f * ti;
    g[1] *= 1.f - 0.14f * ti;
    g[2] *= 1.f + 0.05f * ti;

    float lum = 0.2126f * g[0] + 0.7152f * g[1] + 0.0722f * g[2];
    if (lum > 1e-6f) {
        g[0] /= lum; g[1] /= lum; g[2] /= lum;
    }
}

// -----------------------------------------------------------------------------
// 影调曲线（log2 亮度域，0 = 中灰 0.18）
// -----------------------------------------------------------------------------

const float kLogMin = -14.f;
const float kLogMax = 6.f;
const int   kLogLutN = 2048;

inline float Log2Lum(float y) {
    if (y < 1e-6f) return kLogMin;
    return std::log2(y / 0.18f);
}

// 全局曲线：曝光 / 对比度 / 白阶 / 黑阶
float GlobalTone(float v, const GradeParams& p) {
    float v0 = v + p.exposure;
    float midtoneWeight = std::exp(-Sqr(v0 / 3.5f));
    v0 += p.brightness * 0.01f * 1.5f * midtoneWeight;
    float c = p.contrast * 0.01f;
    v0 += c * 1.5f * std::tanh(v0 / 2.8f);

    float wv = p.whites * 0.01f;
    v0 += wv * 1.2f * SmoothStep(1.1f, 3.9f, v0);

    float bv = p.blacks * 0.01f;
    v0 += bv * 1.35f * SmoothStep(0.9f, 4.2f, -v0);
    return v0;
}

// 局部曲线：高光 / 阴影，只作用在 base 上
float LocalToneDelta(float b, const GradeParams& p) {
    float hi = p.highlights * 0.01f;
    float sh = p.shadows * 0.01f;

    // 高光：从略高于中灰开始，越亮权重越大
    float hiW = 1.f / (1.f + std::exp(-(b - 1.35f) / 1.05f));
    // 阴影：中暗部权重最大，中灰以上完全放手，接近纯黑时收一点，避免把黑位抬成灰
    float shW = 1.f / (1.f + std::exp((b + 1.2f) / 0.95f));
    shW *= (1.f - SmoothStep(-1.2f, -0.2f, b));
    shW *= SmoothStep(-9.2f, -6.0f, b);

    return hi * 2.2f * hiW + sh * 2.7f * shW;
}

void BuildToneLut(const GradeParams& p, std::vector<float>& gLut, std::vector<float>& lLut) {
    gLut.resize(kLogLutN + 1);
    lLut.resize(kLogLutN + 1);
    float span = kLogMax - kLogMin;
    float prevSum = -1e9f;
    for (int i = 0; i <= kLogLutN; i++) {
        float v = kLogMin + span * (float)i / (float)kLogLutN;
        gLut[i] = GlobalTone(v, p);
        lLut[i] = LocalToneDelta(v, p);
        // 极端组合下三个全局项可能把斜率压成负数，这里做一次单调钳制
        if (i > 0 && gLut[i] < gLut[i - 1]) gLut[i] = gLut[i - 1];
        // 局部曲线在纯黑收手处也可能出现轻微反折，一并钳制
        float sum = v + lLut[i];
        if (sum < prevSum) sum = prevSum;
        lLut[i] = sum - v;
        prevSum = sum;
    }
}

// 同一处理轮的多个宿主块共用白平衡增益和色调曲线缓存。
struct PreparedTone {
    GradeParams params{};
    float whiteBalance[3] = {};
    std::vector<float> globalLut;
    std::vector<float> localLut;
    std::vector<float> globalRatioLut;
    bool ready = false;
};

bool SameParams(const GradeParams& a, const GradeParams& b) {
    return a.brightness == b.brightness && a.contrast == b.contrast && a.exposure == b.exposure &&
        a.highlights == b.highlights && a.shadows == b.shadows && a.whites == b.whites &&
        a.blacks == b.blacks && a.temp == b.temp && a.tint == b.tint &&
        a.saturation == b.saturation && a.vibrance == b.vibrance && a.texture == b.texture &&
        a.clarity == b.clarity && a.dehaze == b.dehaze;
}

PreparedTone& GetPreparedTone(const GradeParams& params) {
    static thread_local PreparedTone prepared;
    if (!prepared.ready || !SameParams(prepared.params, params)) {
        prepared.params = params;
        WhiteBalanceGains(params.temp, params.tint, prepared.whiteBalance);
        BuildToneLut(params, prepared.globalLut, prepared.localLut);
        prepared.globalRatioLut.clear();
        prepared.ready = true;
    }
    return prepared;
}

inline float EvalLut(const std::vector<float>& lut, float v) {
    float f = Clampf((v - kLogMin) / (kLogMax - kLogMin), 0.f, 1.f) * (float)kLogLutN;
    int i = (int)f;
    if (i >= kLogLutN) return lut[kLogLutN];
    float t = f - (float)i;
    return lut[i] * (1.f - t) + lut[i + 1] * t;
}

constexpr int kGlobalRatioLutSize = 65536;
constexpr float kGlobalRatioLutMaxY = 2.0f;

void BuildGlobalRatioLut(const std::vector<float>& globalTone, std::vector<float>& ratioLut) {
    try {
        ratioLut.resize(kGlobalRatioLutSize);
    } catch (const std::bad_alloc&) {
        ratioLut.clear();
        return;
    }
    for (int i = 0; i < kGlobalRatioLutSize; i++) {
        float y = kGlobalRatioLutMaxY * (float)i / (float)(kGlobalRatioLutSize - 1);
        float v = Log2Lum(y);
        float adjusted = EvalLut(globalTone, v);
        ratioLut[i] = std::exp2(Clampf(adjusted - v, -4.f, 4.f));
    }
}

float SampleGlobalRatioLut(const std::vector<float>& ratioLut, float y) {
    float f = Clampf(y / kGlobalRatioLutMaxY, 0.f, 1.f) * (float)(kGlobalRatioLutSize - 1);
    int i = (int)f;
    if (i >= kGlobalRatioLutSize - 1) return ratioLut.back();
    float t = f - (float)i;
    return ratioLut[i] * (1.f - t) + ratioLut[i + 1] * t;
}

// -----------------------------------------------------------------------------
// 金字塔 / 模糊
// -----------------------------------------------------------------------------

void Down2(const std::vector<float>& in, int w, int h,
           std::vector<float>& out, int& ow, int& oh) {
    ow = (w + 1) / 2;
    oh = (h + 1) / 2;
    out.assign((size_t)ow * (size_t)oh, 0.f);
    for (int y = 0; y < oh; y++) {
        int y0 = y * 2;
        int y1 = (std::min)(y0 + 1, h - 1);
        for (int x = 0; x < ow; x++) {
            int x0 = x * 2;
            int x1 = (std::min)(x0 + 1, w - 1);
            out[(size_t)y * ow + x] = 0.25f * (in[(size_t)y0 * w + x0] + in[(size_t)y0 * w + x1]
                                             + in[(size_t)y1 * w + x0] + in[(size_t)y1 * w + x1]);
        }
    }
}

bool BuildInitialLogPlane(const uint8_t* pixels, int width, int height, int stride,
                          const float gains[3], std::vector<float>& out, int& outWidth, int& outHeight,
                          GradeProgressCallback progress, void* progressContext) {
    outWidth = width / 2 + width % 2;
    outHeight = height / 2 + height % 2;
    out.assign((size_t)outWidth * (size_t)outHeight, 0.f);
    for (int y = 0; y < outHeight; y++) {
        int y0 = y * 2;
        int y1 = (std::min)(y0 + 1, height - 1);
        const uint8_t* row0 = pixels + (size_t)y0 * stride;
        const uint8_t* row1 = pixels + (size_t)y1 * stride;
        for (int x = 0; x < outWidth; x++) {
            int x0 = x * 2;
            int x1 = (std::min)(x0 + 1, width - 1);
            float sum = 0.f;
            const int xs[4] = { x0, x1, x0, x1 };
            const uint8_t* rows[4] = { row0, row0, row1, row1 };
            for (int i = 0; i < 4; i++) {
                const uint8_t* q = rows[i] + (size_t)xs[i] * 4;
                float r = g_srgbDecode[q[0]] * gains[0];
                float g = g_srgbDecode[q[1]] * gains[1];
                float b = g_srgbDecode[q[2]] * gains[2];
                sum += Log2Lum(0.2126f * r + 0.7152f * g + 0.0722f * b);
            }
            out[(size_t)y * outWidth + x] = sum * 0.25f;
        }
        if (progress && ((y + 1) % 128 == 0 || y + 1 == outHeight)) {
            int done = (int)((long long)(y + 1) * 100 / outHeight);
            if (!progress(done, 1000, progressContext)) return false;
        }
    }
    return true;
}

bool BoxBlurH(const float* in, float* out, int w, int h, int r,
              GradeProgressCallback progress, void* progressContext,
              int progressStart, int progressSpan) {
    int win = 2 * r + 1;
    float inv = 1.f / (float)win;
    for (int y = 0; y < h; y++) {
        const float* row = in + (size_t)y * w;
        float sum = 0.f;
        for (int i = -r; i <= r; i++) sum += row[Clampi(i, 0, w - 1)];
        for (int x = 0; x < w; x++) {
            out[(size_t)y * w + x] = sum * inv;
            sum += row[Clampi(x + r + 1, 0, w - 1)] - row[Clampi(x - r, 0, w - 1)];
        }
        if (progress && ((y + 1) % 128 == 0 || y + 1 == h)) {
            int done = progressStart + (int)((long long)(y + 1) * progressSpan / h);
            if (!progress(done, 1000, progressContext)) return false;
        }
    }
    return true;
}

bool BoxBlurV(const float* in, float* out, int w, int h, int r,
              GradeProgressCallback progress, void* progressContext,
              int progressStart, int progressSpan) {
    int win = 2 * r + 1;
    float inv = 1.f / (float)win;
    for (int x = 0; x < w; x++) {
        float sum = 0.f;
        for (int i = -r; i <= r; i++) sum += in[(size_t)Clampi(i, 0, h - 1) * w + x];
        for (int y = 0; y < h; y++) {
            out[(size_t)y * w + x] = sum * inv;
            sum += in[(size_t)Clampi(y + r + 1, 0, h - 1) * w + x]
                 - in[(size_t)Clampi(y - r, 0, h - 1) * w + x];
        }
        if (progress && ((x + 1) % 128 == 0 || x + 1 == w)) {
            int done = progressStart + (int)((long long)(x + 1) * progressSpan / w);
            if (!progress(done, 1000, progressContext)) return false;
        }
    }
    return true;
}

bool BlurPlane(std::vector<float>& p, int w, int h, int r,
               GradeProgressCallback progress, void* progressContext,
               int progressStart, int progressSpan) {
    if (r < 1 || w < 2 || h < 2) return true;
    std::vector<float> tmp(p.size());
    int horizontalSpan = progressSpan / 2;
    if (!BoxBlurH(p.data(), tmp.data(), w, h, r, progress, progressContext,
                  progressStart, horizontalSpan)) return false;
    if (!BoxBlurV(tmp.data(), p.data(), w, h, r, progress, progressContext,
                  progressStart + horizontalSpan, progressSpan - horizontalSpan)) return false;
    return true;
}

float SamplePlane(const std::vector<float>& p, int pw, int ph, float u, float v) {
    u = Clampf(u, 0.f, (float)(pw - 1));
    v = Clampf(v, 0.f, (float)(ph - 1));
    int x0 = (int)u, y0 = (int)v;
    int x1 = (std::min)(x0 + 1, pw - 1);
    int y1 = (std::min)(y0 + 1, ph - 1);
    float fx = u - (float)x0, fy = v - (float)y0;
    float a = p[(size_t)y0 * pw + x0], b = p[(size_t)y0 * pw + x1];
    float c = p[(size_t)y1 * pw + x0], d = p[(size_t)y1 * pw + x1];
    return (a * (1.f - fx) + b * fx) * (1.f - fy) + (c * (1.f - fx) + d * fx) * fy;
}

// -----------------------------------------------------------------------------
// 去朦胧：1/8 分辨率的暗通道 + 透射率
// -----------------------------------------------------------------------------

struct HazeMap {
    int w = 0, h = 0;
    std::vector<float> t;
    float A = 0.9f;       // sRGB 域的空气光
};

bool BuildHazeMap(const uint8_t* px, int w, int h, int stride,
                  int w3, int h3, float strength, HazeMap& out) {
    if (w3 <= 0 || h3 <= 0 || strength <= 0.5f) return false;

    out.w = w3;
    out.h = h3;
    std::vector<float> dark((size_t)w3 * h3, 1.f);
    float sx = (float)w / (float)w3;
    float sy = (float)h / (float)h3;

    for (int y = 0; y < h3; y++) {
        int cy = Clampi((int)((y + 0.5f) * sy - 0.5f), 0, h - 1);
        const uint8_t* row = px + (size_t)cy * stride;
        for (int x = 0; x < w3; x++) {
            int cx = Clampi((int)((x + 0.5f) * sx - 0.5f), 0, w - 1);
            const uint8_t* q = row + (size_t)cx * 4;
            float mn = (float)(std::min)({ q[0], q[1], q[2] }) / 255.f;
            dark[(size_t)y * w3 + x] = mn;
        }
    }

    // 3x3 最小值滤波
    std::vector<float> dmin(dark.size(), 1.f);
    for (int y = 0; y < h3; y++) {
        for (int x = 0; x < w3; x++) {
            float mn = 1.f;
            for (int dy = -1; dy <= 1; dy++) {
                int yy = Clampi(y + dy, 0, h3 - 1);
                for (int dx = -1; dx <= 1; dx++) {
                    int xx = Clampi(x + dx, 0, w3 - 1);
                    mn = (std::min)(mn, dark[(size_t)yy * w3 + xx]);
                }
            }
            dmin[(size_t)y * w3 + x] = mn;
        }
    }

    // 99.5 分位作为空气光
    int hist[256] = { 0 };
    for (float d : dmin) hist[Clampi((int)(d * 255.f), 0, 255)]++;
    int target = (int)((float)dmin.size() * 0.995f);
    if (target < 1) target = 1;
    int acc = 0;
    int bin = 255;
    for (int i = 0; i < 256; i++) {
        acc += hist[i];
        if (acc >= target) { bin = i; break; }
    }
    float A = Clampf((float)bin / 255.f, 0.45f, 0.98f);

    out.A = A;
    out.t.assign(dmin.size(), 1.f);
    for (size_t i = 0; i < dmin.size(); i++) {
        float t = 1.f - 0.55f * strength * dmin[i] / A;
        out.t[i] = Clampf(t, 0.22f, 1.f);
    }
    return true;
}

// -----------------------------------------------------------------------------
// 主流程
// -----------------------------------------------------------------------------

bool AllNeutral(const GradeParams& p) {
    return std::fabs(p.brightness) < 0.01f
        && std::fabs(p.temp) < 0.01f && std::fabs(p.tint) < 0.01f
        && std::fabs(p.exposure) < 0.001f && std::fabs(p.contrast) < 0.01f
        && std::fabs(p.highlights) < 0.01f && std::fabs(p.shadows) < 0.01f
        && std::fabs(p.whites) < 0.01f && std::fabs(p.blacks) < 0.01f
        && std::fabs(p.texture) < 0.01f && std::fabs(p.clarity) < 0.01f
        && std::fabs(p.dehaze) < 0.01f && std::fabs(p.vibrance) < 0.01f
        && std::fabs(p.saturation) < 0.01f;
}

} // namespace

bool GradeRgba8(uint8_t* pixels, int width, int height, int strideBytes,
                const GradeParams& p, std::string* error,
                GradeProgressCallback progress, void* progressContext,
                int originX, int originY, bool allowParallel, bool useToneRatioTable) {
    if (error) error->clear();
    if (!pixels || width <= 0 || width > (std::numeric_limits<int>::max)() / 4 ||
        height <= 0 || strideBytes < width * 4) {
        if (error) *error = "invalid buffer";
        return false;
    }

    EnsureSrgbLut();

    ProgressState progressState{ progress, progressContext };
    if (AllNeutral(p)) {
        if (!ForwardProgress(1000, 1000, &progressState)) {
            if (error) *error = "processing cancelled";
            return false;
        }
        return true;
    }

    const int minDim = (std::min)(width, height);

    PreparedTone& tone = GetPreparedTone(p);
    const float* wbg = tone.whiteBalance;

    const int chunkCount = (height - 1) / kGradeRowsPerChunk + 1;
    const int progressTotal = 1000;
    auto reportProgress = [&](int done) {
        if (!ForwardProgress(done, progressTotal, &progressState)) {
            if (error) *error = "processing cancelled";
            return false;
        }
        return true;
    };

    // 仅局部调节需要低频亮度金字塔。全局颜色/影调调整可直接进入合成，
    // 避免在清晰度、纹理、高光、阴影均为零时先扫描并模糊整幅图。
    const bool useTexture = std::fabs(p.texture) > 0.01f;
    const bool useClarity = std::fabs(p.clarity) > 0.01f;
    const bool useLocalTone = std::fabs(p.highlights) > 0.01f || std::fabs(p.shadows) > 0.01f;
    const bool usePyramid = useTexture || useClarity || useLocalTone;
    bool useGlobalRatio = useToneRatioTable && !usePyramid && std::fabs(p.dehaze) <= 0.5f;

    std::vector<float> B1, B2, B3;
    int w1 = 0, h1 = 0, w2 = 0, h2 = 0;
    int w3 = (((width + 1) / 2 + 1) / 2 + 1) / 2;
    int h3 = (((height + 1) / 2 + 1) / 2 + 1) / 2;
    if (usePyramid) {
        // 1) 直接从源像素构建 1/2 对数亮度平面，避免额外保留整幅全分辨率 float 图。
        if (!BuildInitialLogPlane(pixels, width, height, strideBytes, wbg, B1, w1, h1,
                                  ForwardProgress, &progressState)) {
            if (error) *error = "processing cancelled";
            return false;
        }
        if (!reportProgress(100)) return false;
        if (!BlurPlane(B1, w1, h1, (std::max)(1, (int)std::lround((float)minDim * 0.00075f)),
                       ForwardProgress, &progressState, 101, 99)) {
            if (error) *error = "processing cancelled";
            return false;
        }
        if (!reportProgress(200)) return false;

        Down2(B1, w1, h1, B2, w2, h2);
        if (!BlurPlane(B2, w2, h2, (std::max)(1, (int)std::lround((float)minDim * 0.00125f)),
                       ForwardProgress, &progressState, 201, 99)) {
            if (error) *error = "processing cancelled";
            return false;
        }
        if (!reportProgress(300)) return false;

        Down2(B2, w2, h2, B3, w3, h3);
        if (!BlurPlane(B3, w3, h3, (std::max)(1, (int)std::lround((float)minDim * 0.0025f)),
                       ForwardProgress, &progressState, 301, 99)) {
            if (error) *error = "processing cancelled";
            return false;
        }
    }
    if (!reportProgress(400)) return false;

    // 3) 曲线
    const std::vector<float>& gLut = tone.globalLut;
    const std::vector<float>& lLut = tone.localLut;
    if (useGlobalRatio && tone.globalRatioLut.empty()) {
        BuildGlobalRatioLut(gLut, tone.globalRatioLut);
        useGlobalRatio = !tone.globalRatioLut.empty();
    }

    // 4) 去朦胧
    HazeMap haze;
    bool useHaze = false;
    if (std::fabs(p.dehaze) > 0.5f) {
        useHaze = BuildHazeMap(pixels, width, height, strideBytes, w3, h3,
                               std::fabs(p.dehaze) * 0.01f, haze);
    }
    float hazeStrength = Clampf(p.dehaze * 0.01f, -1.f, 1.f);
    if (!reportProgress(500)) return false;

    // 5) 逐像素合成
    const float texK = p.texture * 0.01f * 2.5f;
    const float clarK = p.clarity * 0.01f * 3.0f;
    const float vibK = p.vibrance * 0.01f;
    const float satK = p.saturation * 0.01f;

    static const float kBayer[16] = {
        0.f, 8.f, 2.f, 10.f,
        12.f, 4.f, 14.f, 6.f,
        3.f, 11.f, 1.f, 9.f,
        15.f, 7.f, 13.f, 5.f
    };

    auto processBand = [&](int yFrom, int yTo) {
    for (int y = yFrom; y < yTo; y++) {
        uint8_t* row = pixels + (size_t)y * strideBytes;
        for (int x = 0; x < width; x++) {
            uint8_t* q = row + (size_t)x * 4;
            float R = g_srgbDecode[q[0]] * wbg[0];
            float G = g_srgbDecode[q[1]] * wbg[1];
            float B = g_srgbDecode[q[2]] * wbg[2];
            float inputLum = 0.2126f * R + 0.7152f * G + 0.0722f * B;
            float ratio;
            if (useGlobalRatio) {
                ratio = SampleGlobalRatioLut(tone.globalRatioLut, inputLum);
            } else {
                float vv = Log2Lum(inputLum);
                float vt = EvalLut(gLut, vv);
                if (useLocalTone || useClarity) {
                    float base = SamplePlane(B3, w3, h3,
                                             ((float)x + 0.5f) * (float)w3 / (float)width - 0.5f,
                                             ((float)y + 0.5f) * (float)h3 / (float)height - 0.5f);
                    if (useLocalTone) vt += EvalLut(lLut, base);
                    if (useClarity) {
                        float v2s = SamplePlane(B2, w2, h2,
                                                ((float)x + 0.5f) * (float)w2 / (float)width - 0.5f,
                                                ((float)y + 0.5f) * (float)h2 / (float)height - 0.5f);
                        float midw = 1.f / (1.f + Sqr(Sqr(vv * 0.45f)));
                        vt += clarK * midw * SoftClip(v2s - base);
                    }
                }

                if (texK != 0.f) {
                    float v1s = SamplePlane(B1, w1, h1,
                                            ((float)x + 0.5f) * (float)w1 / (float)width - 0.5f,
                                            ((float)y + 0.5f) * (float)h1 / (float)height - 0.5f);
                    vt += texK * SoftClip(vv - v1s);
                }
                ratio = std::exp2(Clampf(vt - vv, -4.f, 4.f));
            }

            if (useHaze) {
                float t = SamplePlane(haze.t, haze.w, haze.h,
                                      ((float)x + 0.5f) * (float)haze.w / (float)width - 0.5f,
                                      ((float)y + 0.5f) * (float)haze.h / (float)height - 0.5f);
                float A = SrgbDecodeF(haze.A);
                if (hazeStrength > 0.f) {
                    R = (R - A * (1.f - t)) / t;
                    G = (G - A * (1.f - t)) / t;
                    B = (B - A * (1.f - t)) / t;
                    R = (std::max)(R, 0.f);
                    G = (std::max)(G, 0.f);
                    B = (std::max)(B, 0.f);
                } else {
                    float k = -hazeStrength * 0.35f;
                    R += k * (A - R);
                    G += k * (A - G);
                    B += k * (A - B);
                }
            }

            R *= ratio;
            G *= ratio;
            B *= ratio;

            // 鲜艳度 / 饱和度
            if (vibK != 0.f || satK != 0.f) {
                float mx = (std::max)({ R, G, B });
                float mn = (std::min)({ R, G, B });
                float lum = 0.2126f * R + 0.7152f * G + 0.0722f * B;
                if (mx > 1e-6f) {
                    float sat = (mx - mn) / mx;
                    float protect = 1.f;
                    if (R >= G && G >= B && (R - B) > 1e-6f) {
                        float hpos = (G - B) / (R - B);
                        if (hpos > 0.2f && hpos < 0.72f) protect = 0.5f; // 橙/肤色
                    }
                    float vibFactor = 1.f + vibK * 0.9f * Sqr(1.f - sat) * protect;
                    float satFactor = 1.f + satK;
                    float factor = Clampf(vibFactor * satFactor, 0.f, 4.f);
                    R = lum + (R - lum) * factor;
                    G = lum + (G - lum) * factor;
                    B = lum + (B - lum) * factor;
                }
            }

            int patternX = (x + (originX & 3)) & 3;
            int patternY = (y + (originY & 3)) & 3;
            float dith = (kBayer[patternY * 4 + patternX] - 7.5f) / 15.f * (1.f / 255.f);
            int r8 = (int)std::lround(SrgbEncodeLut(R) * 255.f + dith);
            int g8 = (int)std::lround(SrgbEncodeLut(G) * 255.f + dith);
            int b8 = (int)std::lround(SrgbEncodeLut(B) * 255.f + dith);

            q[0] = (uint8_t)Clampi(r8, 0, 255);
            q[1] = (uint8_t)Clampi(g8, 0, 255);
            q[2] = (uint8_t)Clampi(b8, 0, 255);
            // alpha 不动
        }
    }
    };

    int nt = (int)std::thread::hardware_concurrency();
    if (nt < 1) nt = 1;
    if (nt > 8) nt = 8;
    if (!allowParallel) nt = 1;
    int usefulThreads = (int)(std::min)((long long)nt, (long long)width * height / 16384LL);
    if (usefulThreads < 1) usefulThreads = 1;
    if (usefulThreads < nt) nt = usefulThreads;
    int rowThreads = height / 32;
    if (rowThreads < 1) rowThreads = 1;
    if (rowThreads < nt) nt = rowThreads;
    for (int chunk = 0; chunk < chunkCount; chunk++) {
        int yFrom = chunk * kGradeRowsPerChunk;
        int yTo = (std::min)(yFrom + kGradeRowsPerChunk, height);
        if (nt == 1 || yTo - yFrom < nt * 16) {
            processBand(yFrom, yTo);
        } else {
            GetRowWorkerPool().Run(yFrom, yTo, nt, processBand);
        }
        int done = 500 + (int)((long long)(chunk + 1) * 500 / chunkCount);
        if (!reportProgress(done)) return false;
    }

    return true;
}

void GradeDebugWbGains(float temp, float tint, float outGains[3]) {
    WhiteBalanceGains(temp, tint, outGains);
}

bool GradeCurveSelfCheck(std::string* error) {    if (error) error->clear();
    const float vals[] = { -100.f, -50.f, 50.f, 100.f };
    for (int a = 0; a < 4; a++) {
        for (int b = 0; b < 4; b++) {
            for (int c = 0; c < 4; c++) {
                GradeParams p;
                p.contrast = vals[a];
                p.whites = vals[b];
                p.blacks = vals[c];
                p.highlights = vals[a];
                p.shadows = vals[c];
                std::vector<float> g, l;
                BuildToneLut(p, g, l);
                float span = kLogMax - kLogMin;
                for (int i = 1; i <= kLogLutN; i++) {
                    float lPrev = (kLogMin + span * (float)(i - 1) / (float)kLogLutN) + l[i - 1];
                    float lCur = (kLogMin + span * (float)i / (float)kLogLutN) + l[i];
                    if (g[i] < g[i - 1] - 1e-3f || lCur < lPrev - 1e-3f) {
                        if (error) {
                            char msg[256];
                            snprintf(msg, sizeof(msg),
                                     "tone curve not monotonic at i=%d g=%.3f/%.3f l=%.3f/%.3f (contrast %.0f whites %.0f blacks %.0f hi %.0f sh %.0f)",
                                     i, g[i - 1], g[i], l[i - 1], l[i],
                                     p.contrast, p.whites, p.blacks, p.highlights, p.shadows);
                            *error = msg;
                        }
                        return false;
                    }
                }
            }
        }
    }
    return true;
}
