// shared/host 离线自测：用 mock host 覆盖分块路径、整图路径与宿主协议边界。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "lilith_entry.h"
#include "lilith_host.h"
#include "mock_host.h"

namespace {

int g_fail = 0;

void Check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    if (!ok) g_fail++;
}

struct Spec {
    int w = 10;
    int h = 7;
    lilith::RectI rect{ 0, 0, 10, 7 };
    int pixelBytes = 4;
    bool gray = false;
    int order = kTriglavPlugInOffscreenChannelOrderRGBAlpha;
    int rgb[3] = { 0, 1, 2 };
    std::vector<lilith::RectI> blocks;
};

Spec DefaultSpec() {
    Spec s;
    s.blocks = {
        { 0, 0, 4, 3 }, { 4, 0, 7, 3 }, { 7, 0, 10, 3 },
        { 0, 3, 5, 7 }, { 5, 3, 10, 7 },
    };
    return s;
}

void OffsetSpec(Spec& s, int dx, int dy) {
    s.rect = { s.rect.l + dx, s.rect.t + dy, s.rect.r + dx, s.rect.b + dy };
    for (lilith::RectI& b : s.blocks)
        b = { b.l + dx, b.t + dy, b.r + dx, b.b + dy };
}

void BuildHost(mock::Host& host, const Spec& spec, uint8_t dstAlpha) {
    host.src.width = spec.w;
    host.src.height = spec.h;
    host.src.rect = spec.rect;
    host.src.pixelBytes = spec.pixelBytes;
    host.src.channelOrder = spec.order;
    for (int i = 0; i < 3; i++) host.src.rgb[i] = spec.rgb[i];

    host.dst.width = spec.w;
    host.dst.height = spec.h;
    host.dst.rect = spec.rect;
    host.dst.pixelBytes = spec.pixelBytes;
    host.dst.channelOrder = spec.order;
    for (int i = 0; i < 3; i++) host.dst.rgb[i] = spec.rgb[i];

    for (const lilith::RectI& r : spec.blocks) {
        mock::AddBlock(host.src, r);
        mock::AddBlock(host.dst, r);
    }

    for (mock::Block& blk : host.src.blocks) {
        for (int y = blk.rect.t; y < blk.rect.b; y++) {
            for (int x = blk.rect.l; x < blk.rect.r; x++) {
                uint8_t* p = mock::PixelAt(blk, x, y);
                if (spec.gray) {
                    p[0] = (uint8_t)((x * 13 + y * 7) & 255);
                    p[1] = 77;  // alpha
                } else {
                    p[0] = (uint8_t)((x * 17 + y * 5) & 255);
                    p[1] = (uint8_t)((x * 7 + y * 13) & 255);
                    p[2] = (uint8_t)((x * 11 + y * 3) & 255);
                    p[3] = 77;
                }
            }
        }
    }

    for (mock::Block& blk : host.dst.blocks) {
        for (int y = blk.rect.t; y < blk.rect.b; y++) {
            for (int x = blk.rect.l; x < blk.rect.r; x++) {
                uint8_t* p = mock::PixelAt(blk, x, y);
                if (spec.gray) {
                    p[0] = 5;
                    p[1] = dstAlpha;
                } else {
                    p[0] = 5;
                    p[1] = 6;
                    p[2] = 7;
                    p[3] = dstAlpha;
                }
            }
        }
    }

    host.sel.width = spec.w;
    host.sel.height = spec.h;
    host.sel.rect = spec.rect;
    for (const lilith::RectI& r : spec.blocks) mock::AddBlock(host.sel, r);
    for (mock::Block& blk : host.sel.blocks) {
        for (int y = blk.rect.t; y < blk.rect.b; y++) {
            for (int x = blk.rect.l; x < blk.rect.r; x++) {
                const int phase = (x + y) % 3;
                mock::PixelAt(blk, x, y)[0] = phase == 0 ? 0 : (phase == 1 ? 128 : 255);
            }
        }
    }

    host.hasSelection = false;
    host.selRect = spec.rect;
    host.Wire();
}

std::vector<uint8_t> Canvas(const mock::Offscreen& off, const Spec& spec) {
    std::vector<uint8_t> out((size_t)spec.w * (size_t)spec.h * (size_t)spec.pixelBytes, 0);
    for (const mock::Block& blk : off.blocks) {
        for (int y = blk.rect.t; y < blk.rect.b; y++) {
            const uint8_t* srcRow = blk.pixels.data() +
                (size_t)(y - blk.rect.t) * (size_t)blk.rowBytes;
            uint8_t* dstRow = out.data() +
                ((size_t)(y - spec.rect.t) * (size_t)spec.w +
                 (size_t)(blk.rect.l - spec.rect.l)) * (size_t)spec.pixelBytes;
            memcpy(dstRow, srcRow,
                   (size_t)(blk.rect.r - blk.rect.l) * (size_t)spec.pixelBytes);
        }
    }
    return out;
}

enum Op { kInvert = 0, kConstant = 1 };

void Transform(uint8_t rgb[3], int op) {
    if (op == kInvert) {
        rgb[0] = (uint8_t)(255 - rgb[0]);
        rgb[1] = (uint8_t)(255 - rgb[1]);
        rgb[2] = (uint8_t)(255 - rgb[2]);
    } else {
        rgb[0] = 10;
        rgb[1] = 20;
        rgb[2] = 30;
    }
}

struct ApplyCtx {
    int op = kInvert;
    int calls = 0;
    std::vector<std::pair<int, int>> origins;
};

bool MockApply(void* data, uint8_t* rgba, int width, int height, int stride, int originX,
               int originY, std::wstring*) {
    ApplyCtx* ctx = (ApplyCtx*)data;
    ctx->calls++;
    ctx->origins.push_back({ originX, originY });
    for (int y = 0; y < height; y++) {
        uint8_t* row = rgba + (size_t)y * (size_t)stride;
        for (int x = 0; x < width; x++) Transform(row + (size_t)x * 4u, ctx->op);
    }
    return true;
}

std::vector<uint8_t> Reference(const Spec& spec, const std::vector<uint8_t>& src,
                               const std::vector<uint8_t>& dstInitial, int op) {
    std::vector<uint8_t> out = dstInitial;
    const int pb = spec.pixelBytes;
    for (int y = spec.rect.t; y < spec.rect.b; y++) {
        for (int x = spec.rect.l; x < spec.rect.r; x++) {
            const size_t idx = ((size_t)(y - spec.rect.t) * (size_t)spec.w +
                                (size_t)(x - spec.rect.l)) * (size_t)pb;
            const uint8_t* sp = src.data() + idx;
            uint8_t* dp = out.data() + idx;

            if (spec.gray) {
                uint8_t v = sp[0];
                if (op == kInvert) v = (uint8_t)(255 - v);
                else v = 10;
                dp[0] = v;
                continue;
            }

            uint8_t rgb[3] = { sp[spec.rgb[0]], sp[spec.rgb[1]], sp[spec.rgb[2]] };
            Transform(rgb, op);
            dp[spec.rgb[0]] = rgb[0];
            dp[spec.rgb[1]] = rgb[1];
            dp[spec.rgb[2]] = rgb[2];
        }
    }
    return out;
}

struct RunResult {
    lilith::PassOutcome outcome = lilith::PassOutcome::Failed;
    std::wstring err;
    ApplyCtx ctx;
};

RunResult RunBlockPass(mock::Host& host, bool callStart, bool allowDirect, int op) {
    RunResult result;
    result.ctx.op = op;
    lilith::PanelState panel;
    lilith::PassOutcome outcome = lilith::PassOutcome::Completed;
    if (!lilith::BeginRun(&host.server, panel, callStart, &outcome)) {
        result.outcome = outcome;
        return result;
    }
    lilith::LayerPair layer;
    if (!lilith::ResolveLayerPair(&host.server, &layer, &result.err)) {
        result.outcome = lilith::PassOutcome::Failed;
        return result;
    }
    lilith::BlockPassOptions options;
    options.allowDirectRgba = allowDirect;
    result.outcome = lilith::RunBlockPass(&host.server, panel, layer, options, &MockApply,
                                          &result.ctx, &result.err);
    return result;
}

struct PrepareCtx {
    int op = kInvert;
    int calls = 0;
};

bool MockPrepare(void* data, uint8_t* rgba, int width, int height, int stride,
                 lilith::PrepareTick tick, void* tickCtx, std::wstring*) {
    PrepareCtx* ctx = (PrepareCtx*)data;
    ctx->calls++;
    for (int i = 1; i <= 10; i++) {
        if (!tick(tickCtx, i * 100, 1000)) return false;
    }
    for (int y = 0; y < height; y++) {
        uint8_t* row = rgba + (size_t)y * (size_t)stride;
        for (int x = 0; x < width; x++) Transform(row + (size_t)x * 4u, ctx->op);
    }
    return true;
}

struct PreparedResult {
    lilith::PassOutcome outcome = lilith::PassOutcome::Failed;
    std::wstring err;
    PrepareCtx ctx;
};

PreparedResult RunPreparedPass(mock::Host& host, bool callStart, int op, size_t maxBufferBytes,
                               int prepareUnits = 1000) {
    PreparedResult result;
    result.ctx.op = op;
    lilith::PanelState panel;
    lilith::PassOutcome outcome = lilith::PassOutcome::Completed;
    if (!lilith::BeginRun(&host.server, panel, callStart, &outcome)) {
        result.outcome = outcome;
        return result;
    }
    lilith::LayerPair layer;
    if (!lilith::ResolveLayerPair(&host.server, &layer, &result.err)) {
        result.outcome = lilith::PassOutcome::Failed;
        return result;
    }
    lilith::PreparedPassOptions options;
    options.prepareUnits = prepareUnits;
    options.maxBufferBytes = maxBufferBytes;
    result.outcome = lilith::RunPreparedPass(&host.server, panel, layer, options, &MockPrepare,
                                             &result.ctx, &result.err);
    return result;
}

void TestDirectRgba() {
    mock::Host host;
    Spec spec = DefaultSpec();
    BuildHost(host, spec, 200);
    const std::vector<uint8_t> src = Canvas(host.src, spec);
    const std::vector<uint8_t> dst0 = Canvas(host.dst, spec);

    RunResult r = RunBlockPass(host, false, true, kInvert);
    Check(r.outcome == lilith::PassOutcome::Completed, "direct: 正常完成");
    Check(r.ctx.calls == (int)spec.blocks.size(), "direct: 每块调用一次 apply");
    Check(Canvas(host.dst, spec) == Reference(spec, src, dst0, kInvert),
          "direct: 输出与整图参考一致");
    Check(host.progressTotal == (int)spec.blocks.size(), "direct: 进度总数=块数");
    Check(host.progressDone.size() == spec.blocks.size(), "direct: 每块报告一次进度");
    Check(host.updates.size() == spec.blocks.size(), "direct: 每块更新一次预览范围");
    Check(!host.calls.empty() && host.calls.back().first ==
              kTriglavPlugInFilterRunProcessStateEnd,
          "direct: 结束时发 End");
    Check(Canvas(host.dst, spec)[3] == 200, "direct: alpha 保持不动");

    mock::Host buffered;
    BuildHost(buffered, spec, 200);
    RunResult r2 = RunBlockPass(buffered, false, false, kInvert);
    Check(r2.outcome == lilith::PassOutcome::Completed, "direct: 缓冲路径对照组完成");
    Check(Canvas(host.dst, spec) == Canvas(buffered.dst, spec),
          "direct: 与缓冲路径逐字节一致");
}

void TestBufferReorder() {
    mock::Host host;
    Spec spec = DefaultSpec();
    spec.rgb[0] = 2;
    spec.rgb[1] = 1;
    spec.rgb[2] = 0;  // 源/目标都是 BGR
    BuildHost(host, spec, 200);
    const std::vector<uint8_t> src = Canvas(host.src, spec);
    const std::vector<uint8_t> dst0 = Canvas(host.dst, spec);

    RunResult r = RunBlockPass(host, false, false, kInvert);
    Check(r.outcome == lilith::PassOutcome::Completed, "reorder: 正常完成");
    Check(Canvas(host.dst, spec) == Reference(spec, src, dst0, kInvert),
          "reorder: gather/scatter 与整图参考一致");
    Check(Canvas(host.dst, spec)[3] == dst0[3], "reorder: alpha 保持不动");
}

void TestGray() {
    mock::Host host;
    Spec spec = DefaultSpec();
    spec.gray = true;
    spec.pixelBytes = 2;
    spec.order = kTriglavPlugInOffscreenChannelOrderGrayAlpha;
    spec.rgb[0] = spec.rgb[1] = spec.rgb[2] = 0;
    BuildHost(host, spec, 200);
    const std::vector<uint8_t> src = Canvas(host.src, spec);
    const std::vector<uint8_t> dst0 = Canvas(host.dst, spec);

    RunResult r = RunBlockPass(host, false, true, kInvert);
    Check(r.outcome == lilith::PassOutcome::Completed, "gray: 正常完成");
    Check(Canvas(host.dst, spec) == Reference(spec, src, dst0, kInvert),
          "gray: 只写单通道，与参考一致");
    const std::vector<uint8_t> out = Canvas(host.dst, spec);
    bool alphaKept = true;
    for (size_t i = 1; i < out.size(); i += 2)
        if (out[i] != 200) alphaKept = false;
    Check(alphaKept, "gray: alpha 保持不动");
}

void TestSelection() {
    mock::Host host;
    Spec spec = DefaultSpec();
    BuildHost(host, spec, 200);
    host.hasSelection = true;
    host.selRect = spec.rect;

    const std::vector<uint8_t> src = Canvas(host.src, spec);
    std::vector<uint8_t> dst0 = Canvas(host.dst, spec);
    const std::vector<uint8_t> sel = Canvas(host.sel, spec);

    RunResult r = RunBlockPass(host, false, false, kConstant);
    Check(r.outcome == lilith::PassOutcome::Completed, "selection: 正常完成");

    std::vector<uint8_t> expected = dst0;
    for (int y = spec.rect.t; y < spec.rect.b; y++) {
        for (int x = spec.rect.l; x < spec.rect.r; x++) {
            const size_t idx = ((size_t)(y - spec.rect.t) * (size_t)spec.w +
                                (size_t)(x - spec.rect.l)) * 4u;
            const int mask = sel[idx];
            if (mask <= 0) continue;
            const uint8_t value[3] = { 10, 20, 30 };
            for (int c = 0; c < 3; c++) {
                const int base = dst0[idx + (size_t)c];
                expected[idx + (size_t)c] = (uint8_t)(
                    (value[c] * mask + base * (255 - mask)) / 255);
            }
        }
    }
    Check(Canvas(host.dst, spec) == expected, "selection: 0/128/255 混合结果正确");
    (void)src;
}

void TestNonZeroOrigin() {
    mock::Host host;
    Spec spec = DefaultSpec();
    OffsetSpec(spec, 5, 9);
    BuildHost(host, spec, 200);
    const std::vector<uint8_t> src = Canvas(host.src, spec);
    const std::vector<uint8_t> dst0 = Canvas(host.dst, spec);

    RunResult r = RunBlockPass(host, false, false, kInvert);
    Check(r.outcome == lilith::PassOutcome::Completed, "origin: 非 0 原点正常完成");
    Check(Canvas(host.dst, spec) == Reference(spec, src, dst0, kInvert),
          "origin: 非 0 原点像素一致");
    bool originsOk = r.ctx.origins.size() == spec.blocks.size();
    for (size_t i = 0; originsOk && i < spec.blocks.size(); i++) {
        originsOk = r.ctx.origins[i].first == spec.blocks[i].l &&
            r.ctx.origins[i].second == spec.blocks[i].t;
    }
    Check(originsOk, "origin: apply 收到画布坐标");
}

void TestEmptyBlocks() {
    mock::Host host;
    Spec spec = DefaultSpec();
    spec.blocks.clear();
    BuildHost(host, spec, 200);
    RunResult r = RunBlockPass(host, false, true, kInvert);
    Check(r.outcome == lilith::PassOutcome::Completed, "empty: 空目标块按成功处理");
    Check(r.ctx.calls == 0, "empty: 没有调用 apply");
    Check(host.updates.empty(), "empty: 没有更新预览");
    Check(!host.calls.empty() && host.calls.back().first ==
              kTriglavPlugInFilterRunProcessStateEnd,
          "empty: 仍发 End");
}

void TestInvalidLayout() {
    mock::Host host;
    Spec spec = DefaultSpec();
    BuildHost(host, spec, 200);
    host.src.blocks[1].forcedPixelBytes = 0;
    const std::vector<uint8_t> src = Canvas(host.src, spec);
    const std::vector<uint8_t> dst0 = Canvas(host.dst, spec);

    RunResult r = RunBlockPass(host, false, false, kInvert);
    Check(r.outcome == lilith::PassOutcome::Completed, "invalid: 非法块跳过，其余正常");
    Check(r.ctx.calls == (int)spec.blocks.size() - 1, "invalid: 只处理合法块");
    Check(host.updates.size() == spec.blocks.size() - 1, "invalid: 非法块不更新预览");

    // 合法块按参考写入；非法块保持初始值。
    const std::vector<uint8_t> got = Canvas(host.dst, spec);
    const std::vector<uint8_t> expected = Reference(spec, src, dst0, kInvert);
    const mock::Block& bad = host.dst.blocks[1];
    bool ok = true;
    for (size_t i = 0; i < got.size() && ok; i++) {
        const int y = (int)(i / (size_t)(spec.w * 4));
        const int x = (int)((i % (size_t)(spec.w * 4)) / 4);
        if (x >= bad.rect.l && x < bad.rect.r && y >= bad.rect.t && y < bad.rect.b)
            ok = got[i] == dst0[i];
        else
            ok = got[i] == expected[i];
    }
    Check(ok, "invalid: 非法块不写像素");
}

void TestStartOutcomes() {
    {
        mock::Host host;
        Spec spec = DefaultSpec();
        BuildHost(host, spec, 200);
        host.startResults = { kTriglavPlugInFilterRunProcessResultRestart };
        RunResult r = RunBlockPass(host, true, true, kInvert);
        Check(r.outcome == lilith::PassOutcome::Restarted, "start: Restart 直接返回");
        Check(host.calls.size() == 1, "start: Restart 后不再处理块");
    }
    {
        mock::Host host;
        Spec spec = DefaultSpec();
        BuildHost(host, spec, 200);
        host.startResults = { kTriglavPlugInFilterRunProcessResultExit };
        RunResult r = RunBlockPass(host, true, true, kInvert);
        Check(r.outcome == lilith::PassOutcome::Exited, "start: Exit 直接返回");
        Check(host.calls.size() == 1, "start: Exit 后不再处理块");
    }
}

void TestContinueCancel() {
    mock::Host host;
    Spec spec = DefaultSpec();
    BuildHost(host, spec, 200);
    host.continueResults = { kTriglavPlugInFilterRunProcessResultContinue,
                             kTriglavPlugInFilterRunProcessResultRestart };
    RunResult r = RunBlockPass(host, false, false, kInvert);
    Check(r.outcome == lilith::PassOutcome::Restarted, "continue: 中途 Restart 生效");
    Check(host.calls.size() == 2, "continue: Restart 后停止");
    bool hasEnd = false;
    for (const auto& c : host.calls)
        if (c.first == kTriglavPlugInFilterRunProcessStateEnd) hasEnd = true;
    Check(!hasEnd, "continue: Restart 后不补发 End");
}

void TestEndRestart() {
    mock::Host host;
    Spec spec = DefaultSpec();
    BuildHost(host, spec, 200);
    host.endResults = { kTriglavPlugInFilterRunProcessResultRestart };
    RunResult r = RunBlockPass(host, false, true, kInvert);
    Check(r.outcome == lilith::PassOutcome::Restarted, "end: End 返回 Restart 生效");
}

int g_loopCalls = 0;

lilith::PassOutcome AlwaysRestart(void*, bool) {
    g_loopCalls++;
    return lilith::PassOutcome::Restarted;
}

void TestRestartLimit() {
    lilith::PanelState panel;
    g_loopCalls = 0;
    lilith::RunPassLoop(panel, nullptr, &AlwaysRestart);
    Check(g_loopCalls == lilith::kMaxRestartPasses, "loop: 连续 Restart 达到上限后停止");
    Check(!panel.inRun, "loop: 结束后重入保护复位");
}

void TestPreparedPass() {
    mock::Host host;
    Spec spec = DefaultSpec();
    BuildHost(host, spec, 200);
    const std::vector<uint8_t> src = Canvas(host.src, spec);
    const std::vector<uint8_t> dst0 = Canvas(host.dst, spec);

    PreparedResult r = RunPreparedPass(host, false, kInvert, 0);
    Check(r.outcome == lilith::PassOutcome::Completed, "prepared: 正常完成");
    Check(r.ctx.calls == 1, "prepared: prepare 只调用一次");
    Check(Canvas(host.dst, spec) == Reference(spec, src, dst0, kInvert),
          "prepared: 输出与整图参考一致");
    const int expectedTotal = (int)spec.blocks.size() + 1000 + (int)spec.blocks.size();
    Check(host.progressTotal == expectedTotal, "prepared: 进度总数含整图阶段");
    Check(host.progressDone.size() == spec.blocks.size() + 10 + spec.blocks.size(),
          "prepared: 进度覆盖读、算、写三阶段");
}

void TestPreparedTooLarge() {
    mock::Host host;
    Spec spec = DefaultSpec();
    BuildHost(host, spec, 200);
    PreparedResult r = RunPreparedPass(host, false, kInvert, 16);
    Check(r.outcome == lilith::PassOutcome::Failed, "prepared: 超过缓冲上限时失败");
    Check(!r.err.empty(), "prepared: 失败带错误消息");
}

void TestPreparedProgress() {
    const int blocks = (int)DefaultSpec().blocks.size();

    {
        mock::Host host;
        Spec spec = DefaultSpec();
        BuildHost(host, spec, 200);
        PreparedResult r = RunPreparedPass(host, false, kInvert, 0, 100);
        Check(r.outcome == lilith::PassOutcome::Completed, "progress: 自定义份额时正常完成");
        Check(host.progressTotal == blocks + 100 + blocks, "progress: 总数按份额归一化");
        Check(!host.progressDone.empty() && host.progressDone.back() == host.progressTotal,
              "progress: 最后一条进度等于总数");
        bool monotonic = true;
        for (size_t i = 1; i < host.progressDone.size(); i++)
            if (host.progressDone[i] < host.progressDone[i - 1]) monotonic = false;
        Check(monotonic, "progress: 进度单调不减");
    }

    {
        mock::Host host;
        Spec spec = DefaultSpec();
        BuildHost(host, spec, 200);
        PreparedResult r = RunPreparedPass(host, false, kInvert, 0, 0);
        Check(r.outcome == lilith::PassOutcome::Completed, "progress: 份额为 0 时正常完成");
        Check(host.progressDone.size() == (size_t)(blocks + blocks),
              "progress: 份额为 0 时整图阶段不上报进度");
    }
}

void TestGrayTwoPaths() {
    mock::Host blockHost;
    mock::Host preparedHost;
    Spec spec = DefaultSpec();
    spec.gray = true;
    spec.pixelBytes = 2;
    spec.order = kTriglavPlugInOffscreenChannelOrderGrayAlpha;
    spec.rgb[0] = spec.rgb[1] = spec.rgb[2] = 0;
    BuildHost(blockHost, spec, 200);
    BuildHost(preparedHost, spec, 200);

    RunResult block = RunBlockPass(blockHost, false, true, kInvert);
    PreparedResult prepared = RunPreparedPass(preparedHost, false, kInvert, 0);
    Check(block.outcome == lilith::PassOutcome::Completed, "gray paths: 分块路径完成");
    Check(prepared.outcome == lilith::PassOutcome::Completed, "gray paths: 整图路径完成");
    Check(Canvas(blockHost.dst, spec) == Canvas(preparedHost.dst, spec),
          "gray paths: 两条路径逐字节一致");
}

// 宿主返回空像素指针时必须跳过该块，不能解引用。（旧实现没有这个判断。）
void TestNullPixelBuffer() {
    mock::Host host;
    Spec spec = DefaultSpec();
    BuildHost(host, spec, 200);
    const std::vector<uint8_t> src = Canvas(host.src, spec);
    const std::vector<uint8_t> dst0 = Canvas(host.dst, spec);
    host.src.blocks[1].pixels.clear();

    RunResult r = RunBlockPass(host, false, false, kInvert);
    Check(r.outcome == lilith::PassOutcome::Completed, "null: 空像素块被跳过，其余完成");
    Check(r.ctx.calls == (int)spec.blocks.size() - 1, "null: 只处理有像素的块");
}

void TestSelectionMissingProc() {
    mock::Host host;
    Spec spec = DefaultSpec();
    BuildHost(host, spec, 200);
    host.hasSelection = true;
    host.selRect = spec.rect;
    host.os.getBlockSelectAreaProc = nullptr;
    RunResult r = RunBlockPass(host, false, false, kInvert);
    Check(r.outcome == lilith::PassOutcome::Failed, "selection: 蒙版接口缺失时失败");
    Check(!r.err.empty(), "selection: 失败带错误消息");
}

}  // namespace

int main() {
    TestDirectRgba();
    TestBufferReorder();
    TestGray();
    TestSelection();
    TestNonZeroOrigin();
    TestEmptyBlocks();
    TestInvalidLayout();
    TestStartOutcomes();
    TestContinueCancel();
    TestEndRestart();
    TestRestartLimit();
    TestPreparedPass();
    TestPreparedTooLarge();
    TestPreparedProgress();
    TestGrayTwoPaths();
    TestNullPixelBuffer();
    TestSelectionMissingProc();

    std::printf("\n%s (%d failure%s)\n", g_fail == 0 ? "ALL PASS" : "FAILED", g_fail,
                g_fail == 1 ? "" : "s");
    return g_fail == 0 ? 0 : 1;
}
