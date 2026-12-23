// JsonFile.h — R95（O-03）：JSON 原子落盘（QtCore only，可单测）
//
// 旧实现（PlayerController::writeJson / writeBookmarks、MediaLibrary::save）是
// "写 .tmp → remove 目标 → rename .tmp 到目标"：remove 与 rename 之间进程被杀/断电，
// 旧文件已经删掉、新文件还没就位 → 整个配置/书签/媒体库丢失。
// QSaveFile 在 commit() 时才替换目标（Windows 走 MoveFileEx(REPLACE_EXISTING)），
// 中途失败或崩溃时旧文件保持原样。
#pragma once

#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QString>

namespace wp {

// 原子写 JSON 到 path；返回是否成功。写失败/提交失败时目标文件保持原内容（若存在）。
inline bool writeJsonFile(const QString& path, const QJsonObject& o)
{
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    const QByteArray bytes = QJsonDocument(o).toJson();
    if (f.write(bytes) != bytes.size()) {
        f.cancelWriting();
        return false;
    }
    // commit() 失败时 QSaveFile 自行清理临时文件；旧目标文件不动
    return f.commit();
}

} // namespace wp