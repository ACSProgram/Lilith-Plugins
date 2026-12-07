#include "mixgrade_core.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kMaxHueDegrees = 30.0f;   // 色相滑块 ±100 对应的最大偏移
constexpr float kMaxEv = 1.5f;            // 明度滑块 ±100 对应的曝光增益
constexpr float kSatGateLo = 0.02f;
constexpr float kSatGateHi = 0.12f;

// 色相表：0..360° 等分取样，线性插值。cos²/sin² 权重本身连续且端点导数为 0，
// 2048 段插值误差远小于 1/255 的可视阈值，省掉每像素的 2 次 cos + 2 次 sin。
constexpr int kHueLutSteps = 2048;
constexpr float kHueLutScale = (float)kHueLutSteps / 360.0f;

// 每块调色参数只依赖色相，按运行参数预计算一次，整幅/逐块复用。
struct HueEntry {
    float hueDeg;   // 满门控时叠加的色相偏移（度）
    float sat;      // 满门控时的饱和度增益（滑块/100）
    float ev;       // 满门控时的曝光增益（EV）
    float gain;     // exp2(ev)，门控为 1 时的快捷值
};

struct HueLut {
    HueEntry e[kHueLutSteps + 1];
};

struct PreparedMix {
    HueLut lut;
    float key[MixerParams::kBandCount * 3];
    bool ready = false;
};

void BuildHueLut(const MixerParams& p, HueLut& lut) {
    for (int i = 0; i <= kHueLutSteps; i++) {
        float h = 360.0f * (float)i / (float)kHueLutSteps;
        int band = (int)(h / 60.0f);
        if (band > MixerParams::kBandCount - 1) band = MixerParams::kBandCount - 1;
        int next = (band + 1) % MixerParams::kBandCount;
        float t = (h - (float)band * 60.0f) / 60.0f;
        t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
        float w0 = std::cos(kPi * t * 0.5f);
        w0 *= w0;
        float w1 = std::sin(kPi * t * 0.5f);
        w1 *= w1;

        float hueSlider = w0 * p.hue[band] + w1 * p.hue[next];
        float satSlider = w0 * p.sat[band] + w1 * p.sat[next];
        float lumSlider = w0 * p.lum[band] + w1 * p.lum[next];

        HueEntry& s = lut.e[i];
        s.hueDeg = hueSlider / 100.0f * kMaxHueDegrees;
        s.sat = satSlider / 100.0f;
        s.ev = lumSlider / 100.0f * kMaxEv;
        s.gain = std::exp2(s.ev);
    }
}

PreparedMix& GetPrepared(const MixerParams& p) {
    static thread_local PreparedMix prepared;
    const float* src = &p.hue[0];
    if (!prepared.ready) {
        for (int i = 0; i < MixerParams::kBandCount * 3; i++) prepared.key[i] = src[i];
        BuildHueLut(p, prepared.lut);
        prepared.ready = true;
        return prepared;
    }
    bool same = true;
    for (int i = 0; i < MixerParams::kBandCount * 3; i++) {
        if (prepared.key[i] != src[i]) { same = false; break; }
    }
    if (!same) {
        for (int i = 0; i < MixerParams::kBandCount * 3; i++) prepared.key[i] = src[i];
        BuildHueLut(p, prepared.lut);
    }
    return prepared;
}

// 让宿主每块调用复用同一组工作线程，避免逐块创建和销毁 std::thread。
// 与 LightGrade 的 RowWorkerPool 同一套做法。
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

struct SrgbTables {
    float decode[1025];
    float encode[4097];

    SrgbTables() {
        for (int i = 0; i <= 1024; i++) {
            float x = (float)i / 1024.0f;
            decode[i] = x <= 0.04045f ? x / 12.92f : std::pow((x + 0.055f) / 1.055f, 2.4f);
        }
        for (int i = 0; i <= 4096; i++) {
            float x = (float)i / 4096.0f;
            encode[i] = x <= 0.0031308f ? x * 12.92f : 1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f;
        }
    }
};

const SrgbTables& Tables() {
    static SrgbTables tables;
    return tables;
}

float Clamp01(float v) {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

float SmoothStep(float lo, float hi, float v) {
    if (v <= lo) return 0.0f;
    if (v >= hi) return 1.0f;
    float t = (v - lo) / (hi - lo);
    return t * t * (3.0f - 2.0f * t);
}

float DecodeGamma(float v) {
    const SrgbTables& t = Tables();
    float f = Clamp01(v) * 1024.0f;
    int i = (int)f;
    if (i >= 1024) return t.decode[1024];
    float a = f - (float)i;
    return t.decode[i] * (1.0f - a) + t.decode[i + 1] * a;
}

float EncodeGamma(float v) {
    const SrgbTables& t = Tables();
    float f = Clamp01(v) * 4096.0f;
    int i = (int)f;
    if (i >= 4096) return t.encode[4096];
    float a = f - (float)i;
    return t.encode[i] * (1.0f - a) + t.encode[i + 1] * a;
}

inline float NormHue(float h) {
    // 调用点的输入只在 [-30, 390) 区间，用两次比较比 floor/fmod 便宜。
    if (h < 0.0f) h += 360.0f;
    else if (h >= 360.0f) h -= 360.0f;
    return h;
}

// RGB(0..1, gamma sRGB) -> HSL。灰色返回 S=0。
void RgbToHsl(float r, float g, float b, float* h, float* s, float* l) {
    float mx = (std::max)(r, (std::max)(g, b));
    float mn = (std::min)(r, (std::min)(g, b));
    float lv = (mx + mn) * 0.5f;
    float d = mx - mn;
    float sv = 0.0f;
    float hv = 0.0f;
    if (d > 1e-6f) {
        float denom = 1.0f - std::fabs(2.0f * lv - 1.0f);
        sv = denom > 1e-6f ? Clamp01(d / denom) : 0.0f;
        // (g-b)/d、(b-r)/d、(r-g)/d 都落在 [-1,1]，不需要 fmod。
        if (mx == r) { hv = 60.0f * ((g - b) / d); if (hv < 0.0f) hv += 360.0f; }
        else if (mx == g) hv = 60.0f * ((b - r) / d + 2.0f);
        else hv = 60.0f * ((r - g) / d + 4.0f);
    }
    *h = hv;
    *s = sv;
    *l = lv;
}

// HSL -> RGB(0..1, gamma sRGB)。
void HslToRgb(float h, float s, float l, float* r, float* g, float* b) {
    h = NormHue(h);
    s = Clamp01(s);
    l = Clamp01(l);

    float c = (1.0f - std::fabs(2.0f * l - 1.0f)) * s;
    float hp = h / 60.0f;
    float hx = hp - 2.0f * std::floor(hp * 0.5f);   // hp mod 2，落在 [0,2)
    float x = c * (1.0f - std::fabs(hx - 1.0f));
    float m = l - c * 0.5f;
    float rr = 0.0f, gg = 0.0f, bb = 0.0f;
    if (hp < 1.0f)      { rr = c; gg = x; }
    else if (hp < 2.0f) { rr = x; gg = c; }
    else if (hp < 3.0f) { gg = c; bb = x; }
    else if (hp < 4.0f) { gg = x; bb = c; }
    else if (hp < 5.0f) { rr = x; bb = c; }
    else                { rr = c; bb = x; }
    *r = rr + m;
    *g = gg + m;
    *b = bb + m;
}

// 线性光下的保色相压回：以亮度为中心缩小色度，直到落回 [0,1]。
// 对 1e-4 级的越界只做裁剪，不触发整颗去饱和：色相表插值会让贴顶点像素带上
// 百万分级别的增益偏差，硬阈值会把它整颗压暗，看起来像亮度跳变。
void GamutMapLinear(float* r, float* g, float* b) {
    constexpr float kEps = 1e-4f;
    if (*r >= -kEps && *r <= 1.0f + kEps &&
        *g >= -kEps && *g <= 1.0f + kEps &&
        *b >= -kEps && *b <= 1.0f + kEps) {
        *r = Clamp01(*r);
        *g = Clamp01(*g);
        *b = Clamp01(*b);
        return;
    }

    float y = 0.2126f * (*r) + 0.7152f * (*g) + 0.0722f * (*b);
    y = Clamp01(y);
    float scale = 1.0f;
    for (int i = 0; i < 8; i++) {
        *r = y + (*r - y) * scale;
        *g = y + (*g - y) * scale;
        *b = y + (*b - y) * scale;
        if (*r >= 0.0f && *r <= 1.0f && *g >= 0.0f && *g <= 1.0f && *b >= 0.0f && *b <= 1.0f)
            return;
        scale *= 0.75f;
    }
    *r = Clamp01(*r);
    *g = Clamp01(*g);
    *b = Clamp01(*b);
}

// 4x4 Bayer，幅度约 ±0.5/255。
const float kBayer[4][4] = {
    { -0.5f,  0.0f, -0.375f,  0.125f },
    {  0.25f, -0.25f,  0.375f, -0.125f },
    { -0.3125f, 0.1875f, -0.4375f, 0.0625f },
    {  0.4375f, -0.0625f, 0.3125f, -0.1875f }
};

inline uint8_t ToByteDithered(float v, int x, int y) {
    float d = kBayer[y & 3][x & 3] / 255.0f;
    float out = Clamp01(v + d) * 255.0f;
    return (uint8_t)(out + 0.5f);
}

inline void SampleHue(const HueLut& lut, float h, float* hueDeg, float* sat, float* ev, float* gain) {
    float f = h * kHueLutScale;
    int i = (int)f;
    if (i < 0) i = 0;
    if (i >= kHueLutSteps) i = kHueLutSteps - 1;
    float t = f - (float)i;
    const HueEntry& a = lut.e[i];
    const HueEntry& b = lut.e[i + 1];
    *hueDeg = a.hueDeg + (b.hueDeg - a.hueDeg) * t;
    *sat = a.sat + (b.sat - a.sat) * t;
    *ev = a.ev + (b.ev - a.ev) * t;
    *gain = a.gain + (b.gain - a.gain) * t;
}

} // namespace

bool MixerParams::IsNeutral() const {
    for (int i = 0; i < kBandCount; i++) {
        if (std::fabs(hue[i]) > 0.01f) return false;
        if (std::fabs(sat[i]) > 0.01f) return false;
        if (std::fabs(lum[i]) > 0.01f) return false;
    }
    return true;
}

bool MixerApplyRgba8(uint8_t* rgba, int width, int height, int stride,
                     const MixerParams& params, std::string* err,
                     int originX, int originY) {
    if (!rgba || width <= 0 || height <= 0 || stride < width * 4) {
        if (err) *err = "invalid image buffer";
        return false;
    }
    if (params.IsNeutral()) return true;

    // 参数只在本线程首次使用或变更时重建色相表；工作线程共用同一份表。
    const HueLut& lut = GetPrepared(params).lut;

    auto processRows = [&](int yFrom, int yTo) {
        for (int y = yFrom; y < yTo; y++) {
            uint8_t* row = rgba + (size_t)y * (size_t)stride;
            for (int x = 0; x < width; x++) {
                uint8_t* p = row + (size_t)x * 4u;
                float r = (float)p[0] * (1.0f / 255.0f);
                float g = (float)p[1] * (1.0f / 255.0f);
                float b = (float)p[2] * (1.0f / 255.0f);

                float h = 0.0f, s = 0.0f, l = 0.0f;
                RgbToHsl(r, g, b, &h, &s, &l);

                float gate = SmoothStep(kSatGateLo, kSatGateHi, s);

                float hueDeg = 0.0f, satDelta = 0.0f, ev = 0.0f, gainAtFull = 1.0f;
                SampleHue(lut, h, &hueDeg, &satDelta, &ev, &gainAtFull);

                h += hueDeg * gate;
                s = Clamp01(s * (1.0f + satDelta * gate));

                HslToRgb(h, s, l, &r, &g, &b);

                // 明度在线性光里做等比增益，避免 HSL 的 L 把颜色洗淡。
                // 门控贴 1 的像素直接取表里的 exp2，其余才现算。
                float scaledEv = ev * gate;
                float gain = (gate > 0.999f) ? gainAtFull : std::exp2(scaledEv);
                float lr = DecodeGamma(r) * gain;
                float lg = DecodeGamma(g) * gain;
                float lb = DecodeGamma(b) * gain;
                GamutMapLinear(&lr, &lg, &lb);

                p[0] = ToByteDithered(EncodeGamma(lr), x + originX, y + originY);
                p[1] = ToByteDithered(EncodeGamma(lg), x + originX, y + originY);
                p[2] = ToByteDithered(EncodeGamma(lb), x + originX, y + originY);
            }
        }
    };

    // 小块不摊线程：CSP 的分块尺寸可能只有几十行，起线程反而是负收益。
    int nt = (int)std::thread::hardware_concurrency();
    if (nt < 1) nt = 1;
    if (nt > 8) nt = 8;
    int usefulThreads = (int)(std::min)((long long)nt, (long long)width * height / 16384LL);
    if (usefulThreads < 1) usefulThreads = 1;
    if (usefulThreads < nt) nt = usefulThreads;
    int rowThreads = height / 32;
    if (rowThreads < 1) rowThreads = 1;
    if (rowThreads < nt) nt = rowThreads;

    if (nt <= 1) {
        processRows(0, height);
    } else {
        GetRowWorkerPool().Run(0, height, nt, processRows);
    }
    return true;
}
