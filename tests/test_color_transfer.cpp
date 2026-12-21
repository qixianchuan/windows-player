// test_color_transfer.cpp — HDR 传递函数与 yuv.frag 源码守卫（R91）
//
// 由来：REVIEW-R8 的两个 P0（PQ 全白、HLG 发灰）都出在 shader 的传递函数上，
// 而此前二十轮没有任何自动化覆盖——CI 无 GPU、无 HDR 素材，只能靠人眼逐像素看。
// 本套件做两件事：
//   1. 用 ST 2084 / ARIB STD-B67 的公开锚点值验证一份独立参考实现；
//   2. 直接读 app/shaders/yuv.frag（先去注释），校验公式与常量没被改回错误形态。
// 它不替代 GPU 逐像素取样，但能让"公式级回退"在提交前就变红。

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#ifndef WP_SOURCE_DIR
#define WP_SOURCE_DIR "."
#endif

static int fails = 0;

#define CHECK(cond, msg) do { \
    if (cond) std::printf("  [PASS] %s\n", msg); \
    else { std::printf("  [FAIL] %s\n", msg); ++fails; } \
} while (0)

static bool near(double a, double b, double eps)
{
    return std::fabs(a - b) <= eps;
}

// SMPTE ST 2084 EOTF：输入信号 0~1，输出 1.0 = 10000 nits
static double pqToLinear(double s)
{
    const double m1 = 0.1593017578125;
    const double m2 = 78.84375;
    const double c1 = 0.8359375;
    const double c2 = 18.8515625;
    const double c3 = 18.6875;
    const double p = std::pow(std::max(s, 0.0), 1.0 / m2);
    const double num = std::max(p - c1, 0.0);
    const double den = std::max(c2 - c3 * p, 1e-6);
    return std::pow(num / den, 1.0 / m1);
}

// ARIB STD-B67 逆 OETF（场景光）
static double hlgInvOetf(double x)
{
    const double a = 0.17883277;
    const double b = 0.28466892;
    const double c = 0.55991073;
    x = std::max(x, 0.0);
    return x <= 0.5 ? (x * x) / 3.0 : (std::exp((x - c) / a) + b) / 12.0;
}

// 逆 OETF + OOTF（参考显示器 gamma=1.2），输出 1.0 = 名义峰值
static double hlgToLinear(double x)
{
    return std::pow(std::max(hlgInvOetf(x), 0.0), 1.2);
}

static std::string readFile(const std::string& path)
{
    std::ifstream in(path);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// 去掉 // 行注释：yuv.frag 的注释里写着旧错误公式，
// 不先剥掉会把"注释里提到过"误判成"代码里还在用"。
static std::string stripLineComments(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    bool comment = false;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (comment) {
            if (s[i] == '\n') { comment = false; out.push_back(s[i]); }
            continue;
        }
        if (s[i] == '/' && i + 1 < s.size() && s[i + 1] == '/') { comment = true; ++i; continue; }
        out.push_back(s[i]);
    }
    return out;
}

int main()
{
    std::printf("== PQ（SMPTE ST 2084）锚点 ==\n");
    CHECK(near(pqToLinear(0.0), 0.0, 1e-12), "PQ(0) = 0（黑场不抬灰）");
    CHECK(near(pqToLinear(1.0), 1.0, 1e-6), "PQ(1.0) = 1（10000 nits 满量程）");
    CHECK(near(pqToLinear(0.5081), 0.0100, 2e-4), "PQ(0.5081) ≈ 0.01（100 nits）");
    CHECK(near(pqToLinear(0.7518), 0.1000, 1e-3), "PQ(0.7518) ≈ 0.10（1000 nits）");
    // 错误分母（c3*(c1-p) + 1e-6 夹底）会让 p>c1 后全部饱和到 1.0；
    // 正确实现到 0.9 信号时约为 0.391（约 3906 nits），远未到满量程。
    CHECK(near(pqToLinear(0.9), 0.3906, 2e-3), "PQ(0.9) ≈ 0.391（未饱和到全白）");

    std::printf("== HLG（ARIB STD-B67 / BT.2100）锚点 ==\n");
    CHECK(near(hlgToLinear(0.0), 0.0, 1e-12), "HLG(0) = 0（黑场不抬到中灰）");
    CHECK(near(hlgInvOetf(0.5), 1.0 / 12.0, 1e-9), "逆 OETF(0.5) = 1/12（分段点连续）");
    CHECK(near(hlgToLinear(0.5), 0.050697, 1e-5), "HLG(0.5) ≈ 0.0507（含 OOTF）");
    CHECK(near(hlgToLinear(0.75), 0.203152, 1e-5), "HLG(0.75) ≈ 0.2032");
    CHECK(near(hlgToLinear(1.0), 1.0, 2e-3), "HLG(1.0) ≈ 1（名义峰值）");
    bool hlgMono = true;
    for (int i = 1; i <= 100; ++i) {
        const double a = hlgToLinear((i - 1) / 100.0);
        const double b = hlgToLinear(i / 100.0);
        if (!(b >= a - 1e-12)) hlgMono = false;
    }
    CHECK(hlgMono, "HLG 全区间单调不回卷");

    std::printf("== yuv.frag 源码守卫（R8 P0 回归）==\n");
    const std::string path = std::string(WP_SOURCE_DIR) + "/app/shaders/yuv.frag";
    const std::string src = readFile(path);
    if (src.empty()) {
        std::printf("  [FAIL] 读不到 %s\n", path.c_str());
        ++fails;
        return 1;
    }
    const std::string code = stripLineComments(src);
    auto has = [&code](const char* needle) { return code.find(needle) != std::string::npos; };

    CHECK(has("den = max(c2 - c3 * p, 1e-6)"), "PQ 分母是 c2 - c3*p");
    CHECK(!has("c3 * (c1"), "不含旧错误分母 c3*(c1-p)");
    CHECK(has("(xc * xc) / 3.0"), "HLG 低段是 x^2/3");
    CHECK(has("+ vec3(b)) / 12.0"), "HLG 高段是 (exp((x-c)/a)+b)/12");
    CHECK(has("10000.0 / srcPeak") && has("1000.0 / srcPeak"),
          "PQ/HLG 白点分别按 10000 / 1000 归一");
    CHECK(has("0.1593017578125") && has("78.84375") && has("0.8359375")
              && has("18.8515625") && has("18.6875"),
          "PQ 五个常量未漂移");

    std::printf("\n%s（%d 项失败）\n", fails == 0 ? "ALL PASS" : "FAILED", fails);
    return fails == 0 ? 0 : 1;
}