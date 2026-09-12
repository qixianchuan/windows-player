// qmlreg_force_include.h — 用 /FI 强制注入到 player-app 的每个编译单元。
// 目的：自动生成的 player-app_qmltyperegistrations.cpp 不含 #include（本环境
// metatypes 提取的 inputFile 为空），却在代码里引用这些类型；强制包含补齐声明。
#pragma once
#include <QQuickItem>
#include <QQuickRhiItem>
#include <QtQml/QtQml>
#include "bridge/VideoRhiItem.h"
