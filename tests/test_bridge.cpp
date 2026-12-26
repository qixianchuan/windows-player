// tests/test_bridge.cpp — R95（O-02 / O-03）桥接层纯逻辑单测（Qt6::Core）
//
// 覆盖：
//   1) HotkeyRules：其他 action 的默认键位 / 用户改键后的生效键位 / Main.qml 固定快捷键
//      都能在 setHotkey 之前被识别为冲突；自身原键、空序列、未占用键放行。
//   2) JsonFile：writeJsonFile 写读回环、覆盖已有文件、失败不破坏已有目标、不残留临时文件。

#include "bridge/HotkeyRules.h"
#include "bridge/JsonFile.h"
#include "bridge/MediaLibrary.h"
#include <QCoreApplication>

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QString>

#include <cstdio>

namespace {

int g_fail = 0;
int g_checks = 0;

void check(bool cond, const char* what)
{
    ++g_checks;
    if (cond)
        std::printf("  [PASS] %s\n", what);
    else {
        ++g_fail;
        std::printf("  [FAIL] %s\n", what);
    }
}

void testHotkeys()
{
    std::printf("== HotkeyRules（R95 / O-02）==\n");
    const auto& defs = wp::hotkeyDefaults();
    const QHash<QString, QString> empty;

    check(defs.size() == 23, "默认键位表 23 个 action");
    check(defs.value("pause") == "Space" && defs.value("fullscreen") == "F",
          "默认键位抽样：pause=Space / fullscreen=F");

    // 旧实现只查 hotkeys_（用户改过的表）→ 这两类冲突全部漏报
    check(wp::hotkeyConflict("pause", "F", defs, empty) == "fullscreen",
          "撞上其他 action 的默认键位（pause→F 与 fullscreen 默认 F）");
    check(wp::hotkeyConflict("pause", "f", defs, empty) == "fullscreen",
          "冲突比较大小写不敏感");
    check(wp::hotkeyConflict("pause", "F1", defs, empty).contains("F1"),
          "撞上固定快捷键 F1（快捷键提示卡）");
    check(wp::hotkeyConflict("pause", "ctrl+l", defs, empty).contains("Ctrl+L"),
          "撞上固定快捷键 Ctrl+L（大小写不敏感）");
    check(wp::hotkeyConflict("pause", "Ctrl+B", defs, empty).contains("Ctrl+B"),
          "撞上固定快捷键 Ctrl+B");
    check(wp::hotkeyConflict("pause", "Ctrl+P", defs, empty).contains("Ctrl+P"),
          "撞上固定快捷键 Ctrl+P");
    check(wp::hotkeyConflict("pause", "F4", defs, empty).contains("F4"),
          "撞上固定快捷键 F4");
    check(wp::hotkeyConflict("pause", "Alt+Left", defs, empty).contains("Alt+Left"),
          "撞上固定快捷键 Alt+Left");
    check(wp::hotkeyConflict("pause", "alt+right", defs, empty).contains("Alt+Right"),
          "撞上固定快捷键 Alt+Right（大小写不敏感）");
    check(wp::hotkeyConflict("pause", "Esc", defs, empty).contains("Esc"),
          "撞上固定快捷键 Esc");

    // 用户改键后的生效键位优先于默认值
    QHash<QString, QString> custom;
    custom.insert("mute", "J");
    check(wp::hotkeyConflict("pause", "j", defs, custom) == "mute",
          "撞上用户改键后的生效键位（mute→J）");
    custom.clear();
    custom.insert("mute", "F");
    check(wp::hotkeyConflict("pause", "M", defs, custom).isEmpty(),
          "被改走的默认键位已释放（mute→F 后 pause→M 不再冲突）");

    // 放行：自身当前值 / 空串（恢复默认） / 未被占用
    check(wp::hotkeyConflict("pause", "Space", defs, empty).isEmpty(),
          "改回自己的默认键位不算冲突");
    check(wp::hotkeyConflict("pause", "", defs, empty).isEmpty(),
          "空序列 = 恢复默认，不参与冲突检测");
    check(wp::hotkeyConflict("pause", "Ctrl+Alt+X", defs, empty).isEmpty(),
          "未占用组合放行");
    QHash<QString, QString> custom2;
    custom2.insert("pause", "Q");
    check(wp::hotkeyConflict("pause", "Q", defs, custom2).isEmpty(),
          "保持自己当前的自定义键位不算冲突");
}

void testJsonFile()
{
    std::printf("\n== JsonFile 原子写（R95 / O-03）==\n");
    QTemporaryDir dir;
    check(dir.isValid(), "临时目录可用");
    if (!dir.isValid())
        return;
    const QString p = dir.filePath("settings.json");

    QJsonObject a;
    a.insert("volume", 0.5);
    a.insert("hotkeys", QJsonObject{ { "pause", "Q" } });
    check(wp::writeJsonFile(p, a), "首次写入返回成功");
    QFile f(p);
    check(f.open(QIODevice::ReadOnly), "读回：文件存在可打开");
    const QJsonObject got = QJsonDocument::fromJson(f.readAll()).object();
    f.close();
    check(got == a, "读回 JSON 与写入一致");

    QJsonObject b;
    b.insert("volume", 0.25);
    b.insert("hotkeys", QJsonObject{ { "pause", "W" } });
    check(wp::writeJsonFile(p, b), "覆盖已有文件返回成功");
    check(f.open(QIODevice::ReadOnly), "覆盖后可读");
    const QJsonObject got2 = QJsonDocument::fromJson(f.readAll()).object();
    f.close();
    check(got2 == b, "覆盖后内容为新值");
    check(QDir(dir.path()).entryList(QDir::Files).size() == 1,
          "目录里只剩目标文件（无 .tmp 等残留）");

    // 失败路径：目标是目录 → 打开/提交失败，不改动已有目录
    const QString sub = dir.filePath("subdir");
    QDir().mkpath(sub);
    QJsonObject c;
    c.insert("x", 1);
    check(!wp::writeJsonFile(sub, c), "目标路径是目录 → 返回失败");
    check(QDir().exists(sub), "失败后既有目录仍在");
}

void testLibraryRecovery()
{
    QTemporaryDir dir;
    check(dir.isValid(), "媒体库使用独立临时目录");
    if (!dir.isValid()) return;
    const QString path = dir.filePath("library.json");
    const QString bak = path + ".corrupt";
    auto put = [](const QString& p, const QByteArray& bytes) {
        QFile f(p);
        return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size() && f.flush();
    };
    auto read = [](const QString& p) {
        QFile f(p);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    const QByteArray broken = R"({"entries":[{"path":"电影.mp4"})";
    check(put(path, broken), "写入截断的媒体库");
    {
        MediaLibrary lib(nullptr, path);
        check(lib.entries().isEmpty() && !QFile::exists(path) && read(bak) == broken,
              "截断库逐字节备份后以空库启动");
        lib.setLastDir("D:/video");
    }
    MediaLibrary reopened(nullptr, path);
    check(reopened.lastDir() == "D:/video" && read(bak) == broken, "重建后重开不破坏备份");
    const QByteArray badSchema = R"({"entries":"invalid"})";
    check(put(path, badSchema), "写入结构异常的合法 JSON");
    MediaLibrary malformed(nullptr, path);
    check(read(bak) == broken && read(bak + ".1") == badSchema, "再次损坏不覆盖旧备份");
    const QByteArray mixed = R"({"entries":[{"path":"ok.mp4"},null]})";
    check(put(path, mixed), "写入带无效尾项的库");
    MediaLibrary partial(nullptr, path);
    check(partial.entries().isEmpty() && read(bak + ".2") == mixed, "整库验证后再加载，避免部分写回");
    const QString blocked = dir.filePath("blocked.json");
    check(put(blocked, broken) && QDir().mkdir(blocked + ".corrupt"), "用同名目录模拟备份失败");
    MediaLibrary locked(nullptr, blocked);
    locked.setLastDir("D:/new");
    check(read(blocked) == broken, "备份失败后保存不能覆盖原库");
    check(put(path, R"([{"path":"a.mp4","pos":12}])"), "写入旧版数组库");
    MediaLibrary legacy(nullptr, path);
    check(legacy.entries().size() == 1 && legacy.entries().first().toMap().value("pos").toInt() == 12,
          "旧格式条目及续播位置正常加载");
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    testLibraryRecovery();
    testHotkeys();
    testJsonFile();
    std::printf("\n%s (%d checks, %d failed)\n", g_fail ? "FAILED" : "ALL PASSED",
                g_checks, g_fail);
    return g_fail ? 1 : 0;
}