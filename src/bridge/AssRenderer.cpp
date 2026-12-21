// AssRenderer.cpp — R25：libass 封装实现
#include "AssRenderer.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace {

// libass 的日志分级：0=FATAL 1=ERROR 2=WARNING 3=INFO 4=VERBOSE 5=DEBUG 6=TRACE
// 只放行 <=WARNING：VERBOSE 级别会把"Loading font file xxx"按字体目录逐个刷出来
// （实测 Windows\Fonts 有数百个文件，一次装载刷几百行），INFO 也有噪音
void assLogBridge(int level, const char* fmt, va_list args, void* /*data*/)
{
    if (level > 2)
        return;
    char buf[512];
    vsnprintf(buf, sizeof(buf), fmt, args);
    // 定向抑制三类已知噪音：provider=NONE 时 libass 会逐个打开 fonts_dir 下的每个文件，
    // 而 C:\Windows\Fonts 里有大量老式 .fon 位图字体，对它们必然报这三条。实测一次装载
    // 刷出约 39KB 日志（几千行），把真正的报错淹没掉。它们是"这个文件不是 TrueType"的
    // 正常报告，不代表字幕有问题。
    static const char* kFontScanNoise[] = {
        "Error getting metadata for embedded font",
        "No charmap autodetected",
        "Error opening memory font",
    };
    for (const char* pat : kFontScanNoise) {
        if (std::strstr(buf, pat))
            return;
    }
    std::fprintf(stderr, "[ass] %s", buf); // libass 的 fmt 自带换行
}

// 兜底字体文件：优先中文可用的字体，最后回退 Arial。
// 只在 provider=NONE 时是"必填项"，见 AssRenderer.h 的说明。
std::string pickDefaultFontFile(const std::string& fontsDir)
{
    static const char* kCandidates[] = {
        "msyh.ttc",   // 微软雅黑（Win7+）
        "msyh.ttf",
        "simhei.ttf", // 黑体
        "simsun.ttc", // 宋体
        "arial.ttf",
    };
    namespace fs = std::filesystem;
    for (const char* name : kCandidates) {
        const fs::path p = fs::path(fontsDir) / name;
        std::error_code ec;
        if (fs::exists(p, ec) && !ec)
            return p.string();
    }
    return {};
}

// 默认样式头部：白字 + 黑描边 + 底部居中，与 R3 纯文本路径观感一致。
// MarginV=38（PlayResY=288 的 ~13%）对齐 QML 文本层 bottomMargin=80 的视觉位置：
// 80 窗口像素在典型"显示区 600 高 / 帧 360 高"下换算到帧内约 48px，48/(360/288)=38.4。
// 早先用 12 时字幕几乎贴着画面底边，用户只要往下调一点偏移（R17 的 offsetY）
// 就整行出画，看起来像"字幕功能失效"。
const char* kDefaultAssHeader =
    "[Script Info]\n"
    "ScriptType: v4.00+\n"
    "PlayResX: 384\n"
    "PlayResY: 288\n"
    "WrapStyle: 0\n"
    "ScaledBorderAndShadow: yes\n"
    "\n"
    "[V4+ Styles]\n"
    "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
    "BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
    "BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
    "Style: Default,Arial,18,&H00FFFFFF,&H000000FF,&H00000000,&H80000000,"
    "0,0,0,0,100,100,0,0,1,2,0,2,10,10,38,1\n";

// R45：双语次行样式——颜色/边距可配（MarginV 减小 gap 让次行贴在主行上方内测）。
// 第二条 Style 复用 Default 全部参数，只覆写 PrimaryColour 与 MarginV。
std::string secondStyleLine(int gap, const std::string& secondColorAss)
{
    const std::string color =
        secondColorAss.empty() ? "&H00D3D3D3" : secondColorAss; // 默认浅灰次行
    const int marginV = gap > 0 ? 38 + gap : 38;
    return "Style: Sub2,Arial,18," + color + ",&H000000FF,&H00000000,&H80000000,"
           "0,0,0,0,100,100,0,0,1,2,0,2,10,10," + std::to_string(marginV) + ",1\n";
}

// 双语样式头：Default（主行）+ Sub2（次行，仅启用双语时追加）
std::string assHeader(const AssRenderer& r)
{
    // 通过 Renderer 暴露的双语参数取值（成员私有，用友元太重——直接经两个 getter）
    std::string h = kDefaultAssHeader;
    if (r.bilingualGap() > 0)
        h += secondStyleLine(r.bilingualGap(), r.bilingualColorAss());
    h += "\n[Events]\n"
         "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n";
    return h;
}

// 把任意文本转成可安全放进 ASS Dialogue 的形式：
// 换行 -> \N；剥掉花括号 —— 否则正文里的 {...} 会被 ASS 当成覆盖标签（样式指令）
std::string toAssText(const std::string& text)
{
    std::string out;
    out.reserve(text.size() + 8);
    for (char c : text) {
        if (c == '\n')
            out += "\\N";
        else if (c == '\r')
            continue;
        else if (c == '{' || c == '}')
            continue;
        else
            out += c;
    }
    return out;
}

// R45：带样式名的 Dialogue 行（双语次行走 Sub2）；dialogueLine 是其 Default 特例
std::string dialogueStyled(double start, double end, const std::string& text,
                           const std::string& style);
std::string dialogueLine(double start, double end, const std::string& text)
{
    return dialogueStyled(start, end, text, "Default");
}

// R45：带样式名的 Dialogue 行（双语次行走 Sub2）
std::string dialogueStyled(double start, double end, const std::string& text,
                           const std::string& style)
{
    std::string line = "Dialogue: 0,";
    line += core::assTimecode(start);
    line += ',';
    line += core::assTimecode(end);
    line += ',';
    line += style;
    line += ",,0,0,0,,";
    line += toAssText(text);
    line += '\n';
    return line;
}

} // namespace

AssRenderer::AssRenderer()
{
    lib_ = ass_library_init();
    if (!lib_)
        return; // 渲染器拿不到 library 时整个类退化为 no-op
    // 必须在 renderer_init 之前挂：library 初始化阶段产生的消息也要能被过滤
    ass_set_message_cb(lib_, assLogBridge, nullptr);
    ren_ = ass_renderer_init(lib_);
}

AssRenderer::~AssRenderer()
{
    if (track_)
        ass_free_track(track_);
    if (ren_)
        ass_renderer_done(ren_);
    if (lib_)
        ass_library_done(lib_);
}

void AssRenderer::setFrameSize(int w, int h)
{
    if (!ren_ || w <= 0 || h <= 0)
        return;
    if (w == frameW_ && h == frameH_)
        return;
    frameW_ = w;
    frameH_ = h;
    ass_set_frame_size(ren_, w, h);
    // storage size 不设时 libass 当作与 frame size 相同；显式设置可为 anamorphic 源
    // 提供正确的 SAR 推断依据，且两值相同时无副作用
    ass_set_storage_size(ren_, w, h);
    invalidate();
}

void AssRenderer::setFonts(const std::string& fontsDir, const std::string& defaultFontFile,
                           const std::string& defaultFamily)
{
    if (!lib_ || !ren_)
        return;
    fontsDir_ = fontsDir.empty() ? std::string("C:\\Windows\\Fonts") : fontsDir;
    family_ = defaultFamily;
    fontFile_ = defaultFontFile.empty() ? pickDefaultFontFile(fontsDir_) : defaultFontFile;

    // 顺序有讲究：ass_set_fonts_dir 只写 library 的字段，真正的字体扫描发生在
    // ass_set_fonts 里。半成品把两者写反了（先 set_fonts 后 set_fonts_dir），
    // 结果 fonts_dir 永远只对下一次 provider 初始化生效。
    ass_set_fonts_dir(lib_, fontsDir_.c_str());

    const char* ff = fontFile_.empty() ? nullptr : fontFile_.c_str();
    const char* fam = family_.empty() ? nullptr : family_.c_str();
    // provider=NONE + 显式 default_font：不依赖 fontconfig/DirectWrite 是否可用，
    // update=0 表示不重建字体缓存（只有 fontconfig provider 用到该参数）
    ass_set_fonts(ren_, ff, fam, ASS_FONTPROVIDER_NONE, nullptr, 0);

    if (frameW_ > 0 && frameH_ > 0)
        ass_set_frame_size(ren_, frameW_, frameH_);
    invalidate();
}

void AssRenderer::setScale(double scale)
{
    // 与 PlayerController 的 0.5~3.0 口径一致；非法值忽略而不是静默截断
    if (!(scale > 0.0) || !std::isfinite(scale))
        return;
    if (scale == scale_)
        return;
    scale_ = scale;
    invalidate(); // 字号变了但 libass 的 detect_change 感知不到，必须强制重合成
}

void AssRenderer::setOffsetY(int px)
{
    if (px == offsetY_)
        return;
    offsetY_ = px;
    invalidate(); // 偏移是我们在合成阶段做的，libass 完全不知情
}

// R45：双语叠放参数——次行间距（PlayRes 像素）与次行颜色。
// R93：已装载的 track 立即重建（原实现只对"下次装载"生效，设置页拖完没反应）
void AssRenderer::setBilingual(int lineGap, const std::string& secondColorAss)
{
    if (lineGap == secondGap_ && secondColorAss == secondColorAss_)
        return;
    secondGap_ = lineGap;
    secondColorAss_ = secondColorAss;
    // 原生 ASS 自带 [V4+ Styles]，我们生成的 Sub2 头对它无用 → 不必重载；
    // srt/内挂流是我们拼的样式头，必须重建才能换掉 Sub2 的 MarginV/颜色。
    if (track_ && (source_ == Source::Srt || source_ == Source::Stream))
        rebuildForStyle();
    else
        invalidate();
}

// 只建 track，不记来源。loadAss/loadFromSrt/rebuild 共用，避免来源字段被中间态覆盖。
bool AssRenderer::loadAssRaw(const std::string& content)
{
    if (!lib_)
        return false;
    clearTrack();
    if (content.empty())
        return false;
    // ass_read_memory 的第 4 个参数是 **codepage**（编码名），不是容器格式名。
    // 半成品按 "ass"/"srt" 传，等于让 libass 去做一次无意义的码页转换；
    // 上层的 SrtParser/文件读取已统一成 UTF-8，这里传 nullptr 让它按 UTF-8 处理。
    std::string buf = content; // 参数是非 const char*，且 libass 不接管所有权
    track_ = ass_read_memory(lib_, buf.data(), (int)buf.size(), nullptr);
    invalidate();
    return track_ != nullptr;
}

bool AssRenderer::loadAss(const std::string& content)
{
    const bool ok = loadAssRaw(content);
    if (ok) {
        source_ = Source::AssText;
        assSource_ = content;
        srtSource_.clear();
        streamEvents_.clear();
    }
    return ok;
}

// 一次性拼完整 ASS 文本。半成品对每条字幕调一次 ass_process_data，
// 而该函数每条都会重新解析一遍 [Script Info]/[V4+ Styles] 段 —— 千条 srt
// 就是上千次重复解析，实测明显卡顿。
std::string AssRenderer::buildSrtAss(const std::vector<core::SubtitleEntry>& entries) const
{
    std::string ass;
    ass.reserve(entries.size() * 96 + 1024);
    ass += assHeader(*this);

    const bool bilingual = bilingualGap() > 0;
    for (const auto& e : entries) {
        if (!bilingual) {
            ass += dialogueLine(e.start, e.end, e.text);
            continue;
        }
        // R45：双语拆分——文本按首个 \n 分成主/次两行，各用一条事件
        //（主行 Style=Default 白字，次行 Style=Sub2 灰字 + 间距 MarginV）。
        // 单行文本不拆（没有次行）。
        const std::string::size_type nl = e.text.find('\n');
        if (nl == std::string::npos) {
            ass += dialogueLine(e.start, e.end, e.text);
            continue;
        }
        const std::string main = e.text.substr(0, nl);
        std::string second = e.text.substr(nl + 1);
        // 次行内剩余换行压平（双语场景最多两行）
        std::replace(second.begin(), second.end(), '\n', ' ');
        ass += dialogueLine(e.start, e.end, main);
        // 次行走 Sub2 样式（Layer 0 同层即可：MarginV 已错开，不会重叠）
        ass += dialogueStyled(e.start, e.end, second, "Sub2");
    }
    return ass;
}

bool AssRenderer::loadFromSrt(const std::vector<core::SubtitleEntry>& entries)
{
    if (!lib_)
        return false;
    if (entries.empty()) {
        clear();
        return false;
    }
    const bool ok = loadAssRaw(buildSrtAss(entries));
    if (ok) {
        source_ = Source::Srt;
        srtSource_ = entries;
        assSource_.clear();
        streamEvents_.clear();
    }
    return ok;
}

// R25：内挂字幕流用"初始化空 track + 增量追加事件"两条腿。
// 与 loadFromSrt 的区别：后者是一次性全量重建（适合外挂文件，载入时就知道全部条目），
// 前者适合 demux 逐块到达、无法预知总条数的内挂流。
bool AssRenderer::beginStream()
{
    if (!lib_)
        return false;
    clearTrack();
    // 只喂头部、不喂事件：得到一个"样式已就绪但内容为空"的 track
    // R45：经 assHeader 生成——双语参数启用时会带上 Sub2 次行样式
    std::string buf = assHeader(*this);
    track_ = ass_read_memory(lib_, buf.data(), (int)buf.size(), nullptr);
    if (track_) {
        source_ = Source::Stream;
        streamEvents_.clear();
    }
    invalidate();
    return track_ != nullptr;
}

bool AssRenderer::appendEvent(double start, double end, const std::string& text)
{
    // 只往"我们自己的流式 track"里追加。外挂 .ass 已装载时 source_ 不是 Stream，
    // 此时再追加会把内挂字幕混进外挂 track（第七轮 review 叠字/换轨连坐的根因之一）。
    if (!track_ || text.empty() || source_ != Source::Stream)
        return false;
    const std::string line = dialogueLine(start, end, text);
    // 对已初始化的 track 追加单条事件：ass_process_data 支持"按片段喂"，
    // 每条只解析自己这一行（不是把整份文件重解析一遍）
    ass_process_data(track_, line.c_str(), (int)line.size());
    streamEvents_.push_back(core::SubtitleEntry{start, end, text}); // 供改双语样式时重建
    invalidate();
    return true;
}

// 按当前 source_ 用最新样式重建 track。调用方已持 assMu_（与 render 串行）。
bool AssRenderer::rebuildForStyle()
{
    switch (source_) {
    case Source::Srt:
        return loadAssRaw(buildSrtAss(srtSource_));
    case Source::Stream: {
        std::string ass = assHeader(*this);
        ass.reserve(streamEvents_.size() * 64 + 1024);
        for (const auto& e : streamEvents_)
            ass += dialogueLine(e.start, e.end, e.text);
        return loadAssRaw(ass);
    }
    case Source::AssText: // 原生 ASS 自带样式，重建无意义
    case Source::None:
        invalidate();
        return true;
    }
    return false;
}

void AssRenderer::clearTrack()
{
    if (track_) {
        ass_free_track(track_);
        track_ = nullptr;
    }
    frame_.reset();
    blocks_.clear();
    invalidate();
}

void AssRenderer::clear()
{
    clearTrack();
    source_ = Source::None;
    assSource_.clear();
    srtSource_.clear();
    streamEvents_.clear();
}

const AssFrame* AssRenderer::render(double posSec, int* changed)
{
    if (changed)
        *changed = 0;
    if (!ren_ || !track_ || frameW_ <= 0 || frameH_ <= 0)
        return nullptr;
    if (!(posSec > 0.0) || !std::isfinite(posSec))
        posSec = 0.0;

    ass_set_font_scale(ren_, scale_);

    int detect = 0;
    const long long ms = (long long)std::llround(posSec * 1000.0);
    ASS_Image* head = ass_render_frame(ren_, track_, ms, &detect);

    const bool sizeChanged = (frame_.w != frameW_ || frame_.h != frameH_);
    if (changed)
        *changed = forceRedraw_ ? 2 : detect;

    // 无变化且缓冲仍然可用：沿用上次合成结果，省掉一次 w*h*4 的清零与逐像素混合。
    // 字幕静置时（绝大多数时间）这条路径会命中，滚动/卡拉OK 字幕则会走重新合成。
    const bool canReuse = (detect == 0) && !forceRedraw_ && !sizeChanged && frame_.valid();
    if (canReuse)
        return &frame_;
    forceRedraw_ = false;

    // 收集块。mask 指针在下次 ass_render_frame 后即失效，所以下面必须当场合成完。
    blocks_.clear();
    for (ASS_Image* im = head; im; im = im->next) {
        if (im->w <= 0 || im->h <= 0 || !im->bitmap || im->stride <= 0)
            continue;
        core::AssImageBlock b;
        b.x = im->dst_x;
        b.y = im->dst_y;
        b.w = im->w;
        b.h = im->h;
        b.stride = im->stride;
        b.rgba = im->color; // libass 的 color 已是 0xRRGGBBAA，**不要**再做任何字节重排
        b.mask = im->bitmap;
        blocks_.push_back(b);
    }

    frame_.w = frameW_;
    frame_.h = frameH_;
    frame_.rgba.assign((size_t)frameW_ * (size_t)frameH_ * 4u, 0);
    if (!blocks_.empty())
        core::composeBlocks(frame_.rgba.data(), frameW_, frameH_, blocks_, offsetY_);
    // 注意：即便 blocks_ 为空也要返回这幅"全透明帧"——调用方据此把上一帧的字幕擦掉
    return &frame_;
}
