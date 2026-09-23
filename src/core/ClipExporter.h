#pragma once
// R30：片段截取 v1——流拷贝导出（等价 ffmpeg -ss X -to Y -c copy）：
// 不重编码，包原样转封装，速度快但切点对齐到关键帧（入点前最近的关键帧起）。
#include <string>

namespace core {

struct ClipResult {
    bool ok = false;
    std::string err;
};

// 输入容器 inPath，截取 [startSec, endSec)，流拷贝写出到 outPath（容器按扩展名推断）
ClipResult exportClipStreamCopy(const std::string& inPath,
                                double startSec, double endSec,
                                const std::string& outPath);

}
