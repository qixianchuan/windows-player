// AssRenderer.h — R25：libass 渲染封装
//
// 职责：把字幕事件（外挂 srt 转成的 ASS 文本 / 原生 .ass 文本）喂给 ass_track，
// 按视频时间渲染并**在 CPU 侧合成为一张全帧 RGBA8 位图**，交给渲染件当第 4 张纹理叠加。
//
// 为什么在 CPU 侧合成而不是把每块 ASS_Image 交给 GPU：
//   libass 的一次 render 产出的是一个**链表**，每块有自己的 dst_x/dst_y 与颜色，
//   而 R5 渲染件只有"一个全屏 quad + 一次 draw"的管线。把多块变成多次 draw 需要
//   per-block 的动态顶点/变换；合成成一张全帧纹理则是"零顶点改动 + 1 次 draw"。
//   开销可接受：只在 libass 报告内容/位置变化时才重新合成（见 render() 的 detect_change）。
//
// 字段语义的事实依据（实测，见 core/AssCompose.h 顶部注释）：
//   ASS_Image::bitmap 是 1 字节/像素的覆盖度，不是 RGBA 像素；
//   ASS_Image::color 是 0xRRGGBBAA，且 alpha 沿用 ASS 的反向语义（0=不透明）。
#pragma once

#include <core/AssCompose.h>
#include <core/SrtParser.h>

#include <ass/ass.h>

#include <cstdint>
#include <string>
#include <vector>

// 全帧渲染结果：RGBA8，straight alpha，未覆盖区域 alpha=0。
// rgba 是复用缓冲（避免每帧 8MB 的分配抖动），只在下次 render 前有效。
struct AssFrame
{
    int w = 0, h = 0;
    std::vector<uint8_t> rgba; // w * h * 4
    bool valid() const { return w > 0 && h > 0 && rgba.size() == (size_t)w * h * 4; }
    void reset()
    {
        w = h = 0;
        rgba.clear();
    }
};

class AssRenderer
{
public:
    AssRenderer();
    ~AssRenderer();
    AssRenderer(const AssRenderer&) = delete;
    AssRenderer& operator=(const AssRenderer&) = delete;

    // libass 句柄是否创建成功（失败时所有操作退化为 no-op）
    bool ready() const { return lib_ != nullptr && ren_ != nullptr; }
    bool hasTrack() const { return track_ != nullptr; }

    // 视频帧尺寸（首次 render 前必须设置，否则 libass 按未配置处理）
    void setFrameSize(int w, int h);
    // 字体目录 + 默认字体文件 + 默认字体族。
    // defaultFontFile 在 provider=NONE 时是**必填**的（libass 文档原话：Must be supplied
    // if all system fontproviders are disabled or unavailable），留空会让 libass 退化成
    // "整个 fonts_dir 全目录扫描"，实测每次装载都要重新加载几百个字体文件。
    void setFonts(const std::string& fontsDir, const std::string& defaultFontFile,
                  const std::string& defaultFamily);

    // R17 样式对接：字号缩放与垂直像素偏移
    void setScale(double scale);
    void setOffsetY(int px);
    // R45：双语叠放——次行与主行的间距（PlayRes 像素）与次行颜色（ASS &HAABBGGRR）。
    // R93：已装载的 track 会立即按新样式重建（第七轮 review 挂账：原先只对下次装载生效）
    void setBilingual(int lineGap, const std::string& secondColorAss);
    // 样式头生成（assHeader 自由函数）读取的双语参数
    int bilingualGap() const { return secondGap_; }
    const std::string& bilingualColorAss() const { return secondColorAss_; }

    // 原生 ASS/SSA 文本（内容已是 UTF-8）
    bool loadAss(const std::string& content);
    // 外挂 srt 条目：内部拼成一份最小 ASS 文本后一次性装载
    bool loadFromSrt(const std::vector<core::SubtitleEntry>& entries);
    // R25：以默认样式初始化一条**空** track，供流式字幕增量追加事件。
    // 内挂字幕流是 demux 逐块到达的，每条都重建整条 track 既浪费、又会打断当前渲染，
    // 所以走"初始化一次 + 逐条 appendEvent"。
    bool beginStream();
    // R25：向当前 track 追加一条事件（单位秒）。需要先 loadAss/loadFromSrt/beginStream。
    // 追加后强制下一帧重合成 —— libass 的 detect_change 只跟踪 track 内部的时间轴推进，
    // 对"外部往 track 里塞了新事件"完全无感，会一直返回 0。
    bool appendEvent(double start, double end, const std::string& text);
    // 卸载当前 track
    void clear();

    // 渲染 posSec（**秒**，内部换算成毫秒喂 libass）。
    // 返回内部帧缓冲的指针（下次 render 前有效）；nullptr = 未就绪。
    // 返回非空但整幅透明 = 该时刻无字幕（调用方应当上传它以擦掉上一帧的字幕）。
    // changed 出参 = libass 的 detect_change：0 表示与上次调用完全相同，
    // 调用方据此跳过纹理上传；装载/样式变更后强制为 2。
    const AssFrame* render(double posSec, int* changed);

private:
    // 装载新内容后必须让下一帧强制重合成：libass 的 detect_change 只跟踪 track 内部
    // 的时间轴变化，换 track / 改样式它无从感知，会一直返回 0
    void invalidate() { forceRedraw_ = true; }

    // R93：记录"当前 track 从哪来"，使 setBilingual 能在播放中重建样式。
    // 只存来源不存解析产物：源文本/条目已经在下面的字段里。
    enum class Source { None, AssText, Srt, Stream };
    bool loadAssRaw(const std::string& content);          // 只建 track，不记来源
    std::string buildSrtAss(const std::vector<core::SubtitleEntry>& entries) const;
    bool rebuildForStyle();                               // 按 source_ 重建当前 track
    void clearTrack();                                    // 只释放 track/帧缓冲，不清来源

    ASS_Library* lib_ = nullptr;
    ASS_Renderer* ren_ = nullptr;
    ASS_Track* track_ = nullptr;

    Source source_ = Source::None;
    std::string assSource_;                              // Source::AssText 的原文
    std::vector<core::SubtitleEntry> srtSource_;         // Source::Srt 的条目
    std::vector<core::SubtitleEntry> streamEvents_;      // Source::Stream 已追加的事件

    std::string fontsDir_, fontFile_, family_;
    int frameW_ = 0, frameH_ = 0;
    double scale_ = 1.0;
    int offsetY_ = 0;
    // R45：双语叠放（次行间距 PlayRes 像素 / 次行颜色 ASS &HAABBGGRR；空 = 不拆双行）
    int secondGap_ = 0;
    std::string secondColorAss_;
    bool forceRedraw_ = true;

    AssFrame frame_;                          // 复用输出缓冲
    std::vector<core::AssImageBlock> blocks_; // 复用块列表
};
