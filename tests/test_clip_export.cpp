// tests/test_clip_export.cpp — R95（O-10）ClipExporter 流拷贝导出单测（FFmpeg）
//
// 覆盖：
//   1) 区间非法 / 输入不存在 → 返回失败且不建输出；
//   2) 真实素材 t3.mp4（30s）0→2s 与带 seek 的 1→2s → 成功且产物非空；
//   3) 入点越界（远超时长）→ 返回失败且**不留下**残缺/空的输出文件
//      （旧实现 seek 失败会静默从文件头拷到出点并提示"已导出"）。

#include "core/ClipExporter.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <future>
#include <iterator>
#include <string>

namespace {

int g_fail = 0;
int g_checks = 0;

void check(bool cond, const std::string& what)
{
    ++g_checks;
    if (cond)
        std::printf("  [PASS] %s\n", what.c_str());
    else {
        ++g_fail;
        std::printf("  [FAIL] %s\n", what.c_str());
    }
}

std::string utf8(const std::filesystem::path& p)
{
    const auto s = p.u8string();
    return {reinterpret_cast<const char*>(s.data()), s.size()};
}

bool exists(const std::string& p)
{
    return std::filesystem::exists(std::filesystem::u8path(p));
}

long long sizeOf(const std::string& p)
{
    std::error_code ec;
    const auto s = std::filesystem::file_size(std::filesystem::u8path(p), ec);
    return ec ? -1 : (long long)s;
}

} // namespace

int main()
{
    std::printf("== wp-clip-tests（R97 / O-10）==\n");
    namespace fs = std::filesystem;
    const fs::path tmp = fs::temp_directory_path() / (L"片段测试-" + std::to_wstring(std::random_device{}()));
    std::error_code ec;
    const std::string src = std::string(WP_SOURCE_DIR) + "/third_party/testmedia/t3.mp4";
    if (!exists(src)) {
        std::printf("  [SKIP] 测试素材缺失：%s\n", src.c_str());
        return 1; // 素材是仓库追踪文件，缺失不能算通过
    }

    if (!fs::create_directory(tmp, ec)) return 1; // 只清理本进程独占创建的目录
    const auto file = [&](const char* name) { return utf8(tmp / name); };
    {
        const auto r = core::exportClipStreamCopy(src, 2.0, 2.0, file("bad_range.mp4"));
        check(!r.ok && !exists(file("bad_range.mp4")),
              "区间非法（end<=start）→ 失败且无输出");
        check(r.err.find("区间") != std::string::npos, "区间非法错误文案可读");
    }
    {
        const auto r = core::exportClipStreamCopy(file("no_such_input.mp4"), 0.0, 1.0, file("no_input.mp4"));
        check(!r.ok && !exists(file("no_input.mp4")),
              "输入不存在 → 失败且无输出");
    }
    {
        const std::string out = file("clip_0_2.mp4");
        const auto r = core::exportClipStreamCopy(src, 0.0, 2.0, out);
        check(r.ok, "t3.mp4 0→2s 流拷贝成功");
        check(exists(out) && sizeOf(out) > 1000, "0→2s 产物存在且非空");
    }
    {
        const std::string out = file("clip_1_2.mp4");
        const auto r = core::exportClipStreamCopy(src, 1.0, 2.0, out);
        check(r.ok, "t3.mp4 1→2s（带入点 seek）流拷贝成功");
        check(exists(out) && sizeOf(out) > 1000, "1→2s 产物存在且非空");
    }
    {
        const std::string out = file("clip_oob.mp4");
        const auto r = core::exportClipStreamCopy(src, 99999.0, 100000.0, out);
        check(!r.ok, "入点越界（99 999s）→ 失败（不再从头拷并报成功）");
        check(!exists(out), "入点越界失败后不留下残缺输出文件");
    }

    const auto bytes = [](const fs::path& path) {
        std::ifstream f(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), {});
    };
    const auto prior = tmp / "prior.mp4";
    std::ofstream(prior, std::ios::binary) << "keep-original";
    const auto clash = core::exportClipStreamCopy(src, 0, 2, utf8(prior));
    check(!clash.ok && bytes(prior) == "keep-original", "重名时拒绝覆盖已有文件");
    const auto copy = tmp / "source.mp4";
    fs::copy_file(fs::u8path(src), copy);
    const auto same = core::exportClipStreamCopy(utf8(copy), 0, 2, utf8(copy));
    check(!same.ok && bytes(copy) == bytes(fs::u8path(src)), "输入输出同路径时源文件逐字节不变");
    const auto invalid = tmp / "invalid.mp4";
    const auto nanEnd = core::exportClipStreamCopy(src, 0, std::numeric_limits<double>::quiet_NaN(), utf8(invalid));
    check(!nanEnd.ok && !fs::exists(invalid), "非有限终点不得导出整片");
    const auto race = tmp / "race.mp4";
    auto run = [&] { return core::exportClipStreamCopy(src, 0, 2, utf8(race)).ok; };
    auto first = std::async(std::launch::async, run);
    const bool second = run();
    check(first.get() != second && bytes(race) == bytes(tmp / "clip_0_2.mp4"), "同名并发只有一个成功且内容完整");
    check(std::distance(fs::directory_iterator(tmp), fs::directory_iterator{}) == 5, "不残留临时文件");
    fs::remove_all(tmp, ec);
    check(!ec, "独立测试目录清理完成");
    std::printf("\n%s (%d checks, %d failed)\n", g_fail ? "FAILED" : "ALL PASSED",
                g_checks, g_fail);
    return g_fail ? 1 : 0;
}