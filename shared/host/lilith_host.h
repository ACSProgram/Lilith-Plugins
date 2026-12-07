// 共享分块引擎：图层解析、gather/scatter、选区混合、Start/Continue/End 协议。
// 三个滤镜各编译一份；算法本身仍留在各插件（通过回调传入）。
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

#include "TriglavPlugInSDK/TriglavPlugInSDK.h"
#include "lilith_entry.h"
#include "lilith_props.h"

namespace lilith {

// 画布坐标系矩形，右/下边界不包含。
struct RectI {
    int l = 0;
    int t = 0;
    int r = 0;
    int b = 0;
};

bool Empty(const RectI& rect);
RectI FromSdk(const TriglavPlugInRect& rect);
TriglavPlugInRect ToSdk(const RectI& rect);
RectI Intersect(const RectI& a, const RectI& b);

// 源/目标各自的 RGB 通道下标；灰度时三项都是 0。
struct ChannelMap {
    TriglavPlugInInt r = 0;
    TriglavPlugInInt g = 1;
    TriglavPlugInInt b = 2;
};

// 一次运行里不变的图层信息。由 ResolveLayerPair 填充。
struct LayerPair {
    TriglavPlugInOffscreenObject src = nullptr;
    TriglavPlugInOffscreenObject dst = nullptr;
    RectI rect{};          // 图层有效区域
    int width = 0;
    int height = 0;
    bool gray = false;     // 灰度层：只写 dstCh.r 一个通道
    ChannelMap srcCh{};
    ChannelMap dstCh{};
    bool hasSelection = false;
    RectI selRect{};       // 已与图层 rect 求交
    TriglavPlugInOffscreenObject selObj = nullptr;
};

// 宿主是否选中了图层蒙版。接口缺失按“未选中”处理。
bool IsLayerMaskSelected(TriglavPlugInServer* server);

// 枚举 offscreen 对象在 bounds 内的块，块矩形已与 bounds 求交（丢弃空块）。
// 读块失败或块数异常时写 err 并返回 false；块数为 0 时返回 true 且 out 为空。
// 返回的矩形可能比真实块小，引擎据此把它的 l/t 当作 getBlockImageProc 的 pos：
// 宿主返回的块以 pos 为左上角，缓冲下标也用同一个原点（mock host 按此口径实现）。
bool EnumerateBlocks(TriglavPlugInOffscreenObject object, TriglavPlugInOffscreenService* os,
                     const RectI& bounds, std::vector<RectI>* out, std::wstring* err);

// 读取源/目标图层、尺寸、通道序与选区。失败时写 err 并返回 false。
bool ResolveLayerPair(TriglavPlugInServer* server, LayerPair* out, std::wstring* err);

// 分块处理的回调：rgba 是 RGBA8 中间缓冲（或直写路径下的目标像素），
// stride 单位为字节，origin 是这块缓冲区左上角在画布里的坐标（抖动相位用）。
// 返回 false 表示计算失败，err 里给出给用户看的消息。
using BlockApply = bool (*)(void* ctx, uint8_t* rgba, int width, int height, int stride,
                            int originX, int originY, std::wstring* err);

struct BlockPassOptions {
    // 无选区且源/目标都是 RGBA 直排时，把源块拷进目标块后就地处理，省一次 gather。
    bool allowDirectRgba = true;
};

enum class PassOutcome {
    Completed,  // 正常走完并发了 End
    Restarted,  // 宿主要求重跑；不要补发 End
    Exited,     // 宿主要求退出；不要补发 End
    Failed,     // 出错，err 有效
};

// 只在本轮首 pass 调 Start；返回 false 时 outcome 已置 Restarted/Exited。
bool BeginRun(TriglavPlugInServer* server, PanelState& panel, bool callStart, PassOutcome* outcome);

// 逐块 gather → apply → scatter → updateDestinationOffscreenRect。
// 空写区按“成功 + 日志”处理，并照常发 End。
// apply 收到的是 RGBA8 中间缓冲（或直写路径下的目标像素），alpha 不会被写回。
PassOutcome RunBlockPass(TriglavPlugInServer* server, PanelState& panel, const LayerPair& layer,
                         const BlockPassOptions& options, BlockApply apply, void* ctx,
                         std::wstring* err);

// 整图预处理路径：先把源层 gather 成 W*H*4 的 RGBA8，再调用 prepare 一次，
// 最后按块把结果 scatter 回目标层（选区混合规则与 RunBlockPass 一致）。
struct PreparedPassOptions {
    // prepare 阶段占总进度的份额。tick 报的 done/total 会按这个份额归一化，
    // 所以 prepare 自己用什么刻度都行。0 表示不上报进度（仍用于检测取消）。
    int prepareUnits = 1000;
    size_t maxBufferBytes = 0;        // 0 表示不限制；超过时失败
};

// 返回 false 表示取消（主循环据此重跑或退出）。
using PrepareTick = bool (*)(void* ctx, int done, int total);

using PrepareBuffer = bool (*)(void* ctx, uint8_t* rgba, int width, int height, int stride,
                               PrepareTick tick, void* tickCtx, std::wstring* err);

PassOutcome RunPreparedPass(TriglavPlugInServer* server, PanelState& panel, const LayerPair& layer,
                            const PreparedPassOptions& options, PrepareBuffer prepare, void* ctx,
                            std::wstring* err);

// 一次滤镜运行的外层循环：重入保护 + 每 pass 重置合并状态 + Restart 上限。
// pass 负责一轮的实际工作，返回 Restarted 时本函数会再跑一轮。
using PassFn = PassOutcome (*)(void* ctx, bool callStart);
void RunPassLoop(PanelState& panel, void* ctx, PassFn pass);

}  // namespace lilith
