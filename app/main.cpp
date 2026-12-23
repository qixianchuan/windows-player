#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QtQml/QtQml>
#include <QTimer>
#include <QtQuickControls2/QQuickStyle> // R39：setStyle("Fusion")，见下方说明

// R27：热插拔验证钩子要注入 SDL 音频设备事件，故引入 SDL 头。
// SDL_MAIN_HANDLED 必须先定义：否则 SDL_main.h 会把本文件的 main 重命名为 SDL_main
#define SDL_MAIN_HANDLED
#include <SDL.h>

#include "bridge/MediaLibrary.h"
#include "bridge/PlayerController.h"
#include "bridge/Theme.h"
#include "bridge/UpdateChecker.h"
#include "bridge/VideoRhiItem.h"

#ifdef Q_OS_WIN
#include <windows.h>
#include <shobjidl.h>
#include <shellapi.h> // R83：DragAcceptFiles/DragQueryFileW（任务栏图标拖拽）
#include <QFileInfo>  // R83：后缀/目录判定
#include <shlobj.h>
#include <propvarutil.h>
#include <propsys.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")
#include <wrl/client.h>
#include <memory>

// R22 soak：无外部工具时的崩溃栈自举——访问违例时打印带符号调用栈到 stderr
LONG WINAPI wpCrashHandler(EXCEPTION_POINTERS* ep)
{
    fprintf(stderr, "\n[crash] 异常 0x%08lx @ %p\n",
            (unsigned long)ep->ExceptionRecord->ExceptionCode,
            ep->ExceptionRecord->ExceptionAddress);
    HANDLE proc = GetCurrentProcess();
    SymInitialize(proc, nullptr, TRUE);
    void* frames[32];
    const USHORT n = CaptureStackBackTrace(0, 32, frames, nullptr);
    SYMBOL_INFO* sym = (SYMBOL_INFO*)calloc(1, sizeof(SYMBOL_INFO) + 256);
    if (sym) {
        sym->MaxNameLen = 255;
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    }
    for (USHORT i = 0; i < n; ++i) {
        DWORD64 disp = 0;
        if (sym && SymFromAddr(proc, (DWORD64)frames[i], &disp, sym))
            fprintf(stderr, "[crash] #%02u %s + 0x%llx\n",
                    i, sym->Name, (unsigned long long)disp);
        else
            fprintf(stderr, "[crash] #%02u %p\n", i, frames[i]);
    }
    free(sym);
    fflush(stderr);

    // R51：minidump 落盘——符号化栈只有函数名，dump 才有完整寄存器/内存映像，
    // WinDbg/VS 可直接打开。崩溃现场要用 MiniDumpNormal 加 MiniDumpWithHandleData：
    // 太大的 FullMemory 会让离线包上百 MB，收集目标只是"可定位"而非"可复活"
    if (HMODULE dbg = LoadLibraryA("dbghelp.dll")) {
        auto pWriteDump = (BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE,
                                         PMINIDUMP_EXCEPTION_INFORMATION, PMINIDUMP_USER_STREAM_INFORMATION,
                                         PMINIDUMP_CALLBACK_INFORMATION))
            GetProcAddress(dbg, "MiniDumpWriteDump");
        if (pWriteDump) {
            const QString dumpPath = QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                                         .filePath("crash.dmp");
            if (HANDLE f = CreateFileW((const wchar_t*)dumpPath.utf16(), GENERIC_WRITE,
                                       0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                f != INVALID_HANDLE_VALUE) {
                // ClientPointers=TRUE：告诉 MiniDumpWriteDump "异常上下文由我提供"，
                // 传 FALSE 等于声明"没有异常上下文"——dump 里就没有 ExceptionRecord/
                // 寄存器现场，只剩线程栈，WinDbg 打开后无法定位到崩溃指令那一帧
                EXCEPTION_POINTERS ep2 = *ep;
                MINIDUMP_EXCEPTION_INFORMATION mei = { GetCurrentThreadId(), &ep2, TRUE };
                pWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f,
                           static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithHandleData),
                           &mei, nullptr, nullptr);
                CloseHandle(f);
                fprintf(stderr, "[crash] minidump: %s\n", dumpPath.toUtf8().constData());
            }
        }
        FreeLibrary(dbg);
    }

    // R51：崩溃报告说明（离线包三件套：dmp + 日志 + 版本；复现步骤由用户补填）。
    // 注意：本程序日志走 stderr（无内置文件日志），打包场景下由启动方式决定落点
    fprintf(stderr, "[crash] 离线包三件套：\n"
                    "  1. 本目录 crash.dmp（上方路径，WinDbg/VS 可直接打开）\n"
                    "  2. 启动时重定向的 stderr 日志（若有；如 soak/脚本启动的 *.log）\n"
                    "  3. exe 版本 %s（关于页可见）\n"
                    "  复现步骤请按时间顺序补记在反馈里\n",
            UpdateChecker::currentVersion().toUtf8().constData());
    return EXCEPTION_EXECUTE_HANDLER;
}

// PKEY_Title 的 MSVC 内联定义依赖 initguid.h 顺序技巧，直接手动定义更稳
// （FMTID = 文档摘要信息标准 GUID {F29F85E0-...}, pid 2 = Title）
namespace {
constexpr PROPERTYKEY kPKEY_Title = {
    {0xf29f85e0, 0x4ff9, 0x1068, {0xab, 0x91, 0x08, 0x00, 0x2b, 0x27, 0xb3, 0xd9}}, 2};
// System.AppUserModel.ID（pid 5）：.lnk 与进程靠它关联（跳列表/任务栏分组）
constexpr PROPERTYKEY kPKEY_AppUserModelId = {
    {0x9f4c2855, 0x9f79, 0x4b39, {0xa8, 0xd0, 0xe1, 0xd4, 0x2d, 0xe1, 0xd5, 0xf3}}, 5};
} // namespace

#include <QDir>
#include <QDateTime> // R66：bootMark 计时
#include <QElapsedTimer> // R77：进度节流
#include <QPainter>
#include <QPolygon>

// R43：全局热键——WM_HOTKEY 转发（id 0=暂停 1=下一集，由 controller 注册时约定）
class GlobalHotkeyFilter : public QAbstractNativeEventFilter {
public:
    explicit GlobalHotkeyFilter(PlayerController* c) : controller_(c) {}

    bool nativeEventFilter(const QByteArray& type, void* msg, qintptr*) override
    {
        if (type != "windows_generic_MSG") return false;
        MSG* m = static_cast<MSG*>(msg);
        if (m->message != WM_HOTKEY) return false;
        controller_->onGlobalHotkey((int)m->wParam);
        return true; // 已消费，不进窗口过程
    }

private:
    PlayerController* controller_;
};

// R21-1：首实例监听 WM_COPYDATA，接收第二实例转发的文件路径并播放
class FileForwardFilter : public QAbstractNativeEventFilter {
public:
    FileForwardFilter(PlayerController* c, QQuickWindow* w) : controller_(c), win_(w) {}

    bool nativeEventFilter(const QByteArray& type, void* msg, qintptr* result) override
    {
        if (type != "windows_generic_MSG") return false;
        MSG* m = static_cast<MSG*>(msg);
        // R83：拖到任务栏图标（窗口最小化时的唯一拖拽入口）——DragAcceptFiles 启用后，
        // shell 对无 OLE 落点的位置投递 WM_DROPFILES 到主窗口。语义对齐 QML DropArea
        // （字幕装载/文件夹展开/视频 open+入列）；完成后前置窗口——最小化拖拽必须有
        // 可见反馈。窗口可见时拖入客户区仍走 QML DropArea（OLE 目标优先，不双触发）
        if (m->message == WM_DROPFILES && m->hwnd == (HWND)win_->winId()) {
            HDROP hd = reinterpret_cast<HDROP>(m->wParam);
            const UINT n = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
            QStringList videos;
            for (UINT i = 0; i < n; ++i) {
                const UINT len = DragQueryFileW(hd, i, nullptr, 0);
                if (len == 0) continue;
                std::wstring buf(len + 1, L'\0'); // +1 容 null 终结符
                DragQueryFileW(hd, i, buf.data(), len + 1);
                const QString path = QString::fromWCharArray(buf.data());
                if (QFileInfo(path).isDir()) {
                    videos << controller_->lsDir(
                        path, {".mp4", ".mkv", ".avi", ".mov", ".webm", ".flv", ".ts"});
                    continue;
                }
                const QString ext = QFileInfo(path).suffix().toLower();
                if (ext == "srt" || ext == "ass" || ext == "ssa")
                    controller_->loadSubtitle(path);
                else
                    videos << path;
            }
            DragFinish(hd);
            if (!videos.isEmpty()) {
                controller_->open(videos.first());
                if (videos.size() > 1)
                    controller_->addToPlaylist(videos.mid(1)); // 追加不清理——保守不丢现有列表
            }
            win_->show();
            win_->raise();
            win_->requestActivate();
            if (result) *result = 0;
            return true;
        }
        if (m->message != WM_COPYDATA || m->hwnd != (HWND)win_->winId())
            return false;
        auto* cd = reinterpret_cast<COPYDATASTRUCT*>(m->lParam);
        if (!cd || cd->dwData != kMagic)
            return false;
        // 载荷 = 以 '\0' 分隔的路径序列，末尾再加一个 '\0'（多选打开时不止一个文件；
        // 早期实现只转发 argv[1]，资源管理器多选打开其余文件被静默丢弃）。
        // 按 wchar_t 计数并去掉末尾那个空终结符
        const int nch = static_cast<int>(cd->cbData / sizeof(wchar_t));
        if (nch <= 0)
            return false;
        const QString blob = QString::fromWCharArray(
            reinterpret_cast<const wchar_t*>(cd->lpData), nch);
        QStringList paths = blob.split(QChar('\0'), Qt::SkipEmptyParts);
        if (paths.isEmpty())
            return false;
        fprintf(stderr, "[single] 收到转发文件 %lld 个: %s\n",
                (long long)paths.size(), paths.first().toUtf8().constData());
        controller_->open(paths.first());
        // 其余入列但不自动播放（与 WM_DROPFILES 同一口径：首个播、其余备选）
        if (paths.size() > 1)
            controller_->addToPlaylist(paths.mid(1));
        win_->show();
        win_->raise();
        win_->requestActivate();
        if (result) *result = TRUE;
        return true;
    }

    static constexpr DWORD kMagic = 0x5749504C; // 'WIPL'
private:
    PlayerController* controller_;
    QQuickWindow* win_;
};

// R21-2：任务栏缩略图按钮（ITaskbarList3 ThumbBar）——上一集/播放暂停/下一集。
// 图标不依赖资源文件，QPainter 现画后转 32bpp ARGB HICON；
// WM_COMMAND 由 QAbstractNativeEventFilter 捕获（Qt 不暴露给 QML 层）
class ThumbBar : public QAbstractNativeEventFilter {
public:
    static constexpr UINT WM_WP_THUMB = WM_APP + 0x51; // 按钮点击自定义命令段
    enum { BTN_PREV = 0, BTN_PLAY = 1, BTN_NEXT = 2 };

    ThumbBar(PlayerController* c, QQuickWindow* w) : controller_(c), win_(w) {}
    ~ThumbBar() override
    {
        // R77：退出时清掉进度层——taskbar COM 对象析构本身也会卸载，显式清理防
        // 窗口先亡于对象时的残留显示
        if (taskbar_ && hwnd_)
            taskbar_->SetProgressState(hwnd_, TBPF_NOPROGRESS);
    }

    // R77：任务栏进度条——playing=绿色进行中，paused=黄色暂停，停止=清除。
    // SetProgressValue 高频调用会拖任务栏重绘，按 1s 节流（状态变化不节流）
    void updateProgress(bool playing, bool paused, double pos, double dur)
    {
        if (!taskbar_ || !hwnd_)
            return;
        if (!playing || dur <= 0) {
            if (last_state_ != 0) {
                last_state_ = 0;
                taskbar_->SetProgressState(hwnd_, paused ? TBPF_PAUSED : TBPF_NOPROGRESS);
            }
            return;
        }
        const int state = paused ? 2 : 1; // 2=PAUSED 1=NORMAL
        if (state != last_state_) {
            last_state_ = state;
            taskbar_->SetProgressState(hwnd_, paused ? TBPF_PAUSED : TBPF_NORMAL);
            last_progress_ms_.invalidate(); // 状态切换立即刷值（isValid 变 false 跳过节流）
        }
        if (last_progress_ms_.isValid() && last_progress_ms_.elapsed() < 1000)
            return;
        last_progress_ms_.start();
        taskbar_->SetProgressValue(hwnd_, (ULONGLONG)(pos * 1000 + 0.5), (ULONGLONG)(dur * 1000 + 0.5));
    }

    bool init(HWND hwnd)
    {
        hwnd_ = hwnd;
        HRESULT hr = CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_ITaskbarList3, reinterpret_cast<void**>(taskbar_.ReleaseAndGetAddressOf()));
        if (FAILED(hr)) {
            fprintf(stderr, "[thumb] CoCreateInstance(TaskbarList) 失败 hr=0x%08lx\n", (unsigned long)hr);
            return false;
        }
        taskbar_->HrInit(); // taskbar 对象初始化（窗口重建后需重调，单实例场景一次即可）

        buttons_[BTN_PREV].hIcon = makeIcon(IconKind::Prev);
        buttons_[BTN_PLAY].hIcon = makeIcon(IconKind::Play);
        buttons_[BTN_NEXT].hIcon = makeIcon(IconKind::Next);
        for (int i = 0; i < 3; ++i) {
            buttons_[i].dwMask = THB_BITMAP | THB_TOOLTIP;
            buttons_[i].iId = i + 1; // 1-based 按钮命令 id
            wcscpy_s(buttons_[i].szTip,
                     i == BTN_PREV ? L"上一集" : i == BTN_PLAY ? L"播放/暂停" : L"下一集");
        }
        buttons_[BTN_PREV].dwFlags = THBF_ENABLED;
        buttons_[BTN_PLAY].dwFlags = THBF_ENABLED;
        buttons_[BTN_NEXT].dwFlags = THBF_ENABLED;

        hr = taskbar_->ThumbBarAddButtons(hwnd_, 3, buttons_);
        fprintf(stderr, "[thumb] ThumbBarAddButtons hr=0x%08lx\n", (unsigned long)hr);
        return SUCCEEDED(hr);
    }

    bool nativeEventFilter(const QByteArray& type, void* msg, qintptr*) override
    {
        if (type != "windows_generic_MSG") return false;
        MSG* m = static_cast<MSG*>(msg);
        if (m->message != WM_COMMAND || m->hwnd != hwnd_)
            return false;
        const UINT id = LOWORD(m->wParam);
        if (id == BTN_PREV + 1) {
            fprintf(stderr, "[thumb] prev\n");
            controller_->playAt(controller_->currentIndex() - 1);
            return true;
        }
        if (id == BTN_PLAY + 1) {
            fprintf(stderr, "[thumb] toggle\n");
            controller_->togglePause();
            return true;
        }
        if (id == BTN_NEXT + 1) {
            fprintf(stderr, "[thumb] next\n");
            controller_->playAt(controller_->currentIndex() + 1);
            return true;
        }
        return false;
    }

    // 播放状态变化：切换 play/pause 图标
    void updatePlayIcon(bool playing, bool paused)
    {
        if (!taskbar_ || !hwnd_) return;
        // 旧 HICON 必须销毁，否则每次暂停/恢复都泄漏一个 GDI 句柄，长会话耗尽句柄表。
        // 时序：shell 只借用句柄（需存活到 Update 完成）——先 Update 后 Destroy 旧的；
        // Update 失败则反过来回滚（销毁新的、恢复旧的），两分支都不泄漏也不提前失效
        HICON old = buttons_[BTN_PLAY].hIcon;
        buttons_[BTN_PLAY].hIcon = makeIcon(playing && !paused ? IconKind::Pause : IconKind::Play);
        HRESULT hr = taskbar_->ThumbBarUpdateButtons(hwnd_, 3, buttons_);
        if (FAILED(hr)) {
            DestroyIcon(buttons_[BTN_PLAY].hIcon);
            buttons_[BTN_PLAY].hIcon = old;
            fprintf(stderr, "[thumbbar] UpdateButtons 失败 0x%lx（图标已回滚）\n", (unsigned long)hr);
        } else if (old) {
            DestroyIcon(old);
        }
    }

private:
    enum class IconKind { Play, Pause, Prev, Next };

    static QImage drawIconBase(IconKind kind, QColor color)
    {
        QImage img(32, 32, QImage::Format_ARGB32);
        img.fill(Qt::transparent);
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        switch (kind) {
        case IconKind::Play: {
            QPolygon tri;
            tri << QPoint(11, 7) << QPoint(25, 16) << QPoint(11, 25);
            p.drawPolygon(tri);
            break;
        }
        case IconKind::Pause:
            p.drawRect(9, 7, 5, 18);
            p.drawRect(18, 7, 5, 18);
            break;
        case IconKind::Prev: {
            p.drawRect(8, 7, 4, 18);
            QPolygon tri1;
            tri1 << QPoint(24, 7) << QPoint(24, 25) << QPoint(13, 16);
            p.drawPolygon(tri1);
            break;
        }
        case IconKind::Next: {
            p.drawRect(20, 7, 4, 18);
            QPolygon tri2;
            tri2 << QPoint(8, 7) << QPoint(8, 25) << QPoint(19, 16);
            p.drawPolygon(tri2);
            break;
        }
        }
        return img;
    }

    // QImage → 32bpp ARGB HICON（CreateIconIndirect，mask 位图留空）
    static HICON makeIcon(IconKind kind)
    {
        const QImage img = drawIconBase(kind, QColor(220, 228, 236)).convertToFormat(QImage::Format_ARGB32);
        BITMAPV5HEADER bi{};
        bi.bV5Size = sizeof(bi);
        bi.bV5Width = img.width();
        bi.bV5Height = -img.height(); // top-down
        bi.bV5Planes = 1;
        bi.bV5BitCount = 32;
        bi.bV5Compression = BI_BITFIELDS;
        bi.bV5RedMask = 0x00FF0000;
        bi.bV5GreenMask = 0x0000FF00;
        bi.bV5BlueMask = 0x000000FF;
        bi.bV5AlphaMask = 0xFF000000;

        HDC dc = GetDC(nullptr);
        void* bits = nullptr;
        HBITMAP color = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
        ReleaseDC(nullptr, dc);
        if (!color) return nullptr;
        memcpy(bits, img.constBits(), img.sizeInBytes());

        HBITMAP mask = CreateBitmap(img.width(), img.height(), 1, 1, nullptr);
        ICONINFO ii{};
        ii.fIcon = TRUE;
        ii.hbmColor = color;
        ii.hbmMask = mask;
        HICON icon = CreateIconIndirect(&ii);
        DeleteObject(color);
        DeleteObject(mask);
        return icon;
    }

    PlayerController* controller_;
    QQuickWindow* win_;
    HWND hwnd_ = nullptr;
    Microsoft::WRL::ComPtr<ITaskbarList3> taskbar_;
    THUMBBUTTON buttons_[3]{};
    // R77：进度状态记忆（state 节流）+ 1s 进度节拍（SetProgressValue 高频拖任务栏重绘）
    int last_state_ = -1;
    QElapsedTimer last_progress_ms_;
};

// R21-3：跳列表（任务栏右键）——"最近播放"自定义分类，条目 = exe + 文件参数。
// 点击条目即以新文件启动进程，再由 R21-1 单实例转发给首实例播放，闭环成立
class JumpList {
public:
    // 稳定身份串：任务栏分组 / 跳列表 / 通知都按它索引。**一旦发布不要再改**
    // （Windows 按 AppID 把固定项与进程分组，改了等于换身份，会让已固定项另起一个图标）。
    // 历史值 "AtomGit.windows-player" 是仓库还在 AtomGit 时的遗留，迁到 gitee 后统一如下。
    static constexpr wchar_t kAppId[] = L"Qixianchuan.WindowsPlayer";

    static void setAppId()
    {
        SetCurrentProcessExplicitAppUserModelID(kAppId);
    }

    // 读回已存在 .lnk 里的 AppUserModelID（读不到返回空串）
    static QString shortcutAppId(const QString& lnk_path)
    {
        Microsoft::WRL::ComPtr<IShellLink> link;
        if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(link.ReleaseAndGetAddressOf()))))
            return {};
        Microsoft::WRL::ComPtr<IPersistFile> pf;
        if (FAILED(link.As(&pf)))
            return {};
        if (FAILED(pf->Load(reinterpret_cast<LPCOLESTR>(lnk_path.utf16()), STGM_READ)))
            return {};

        Microsoft::WRL::ComPtr<IPropertyStore> store;
        if (FAILED(link.As(&store)))
            return {};
        PROPVARIANT pv;
        PropVariantInit(&pv);
        QString out;
        if (SUCCEEDED(store->GetValue(kPKEY_AppUserModelId, &pv))
            && pv.vt == VT_LPWSTR && pv.pwszVal)
            out = QString::fromWCharArray(pv.pwszVal);
        PropVariantClear(&pv);
        return out;
    }

    // R95（O-05）：把指定路径的快捷方式写成"指向本 exe 且带本应用 AppID"。
    // 返回是否保存成功（对全机开始菜单写失败通常是无管理员权限）。
    static bool saveShortcutWithAppId(const QString& lnk_path, const wchar_t* exe)
    {
        Microsoft::WRL::ComPtr<IShellLink> link;
        HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(link.ReleaseAndGetAddressOf()));
        if (FAILED(hr))
            return false;
        link->SetPath(exe);

        // 写入 AppUserModelID 属性——这是跳列表认可的"安装"凭证
        IPropertyStore* props = nullptr;
        if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&props)))) {
            PROPVARIANT pv;
            if (SUCCEEDED(InitPropVariantFromString(kAppId, &pv))) {
                props->SetValue(kPKEY_AppUserModelId, pv);
                PropVariantClear(&pv);
            }
            props->Commit();
            props->Release();
        }

        Microsoft::WRL::ComPtr<IPersistFile> persist;
        if (FAILED(link.As(&persist)))
            return false;
        hr = persist->Save(reinterpret_cast<LPCOLESTR>(lnk_path.utf16()), TRUE);
        fprintf(stderr, "[jumplist] 写快捷方式 %s hr=0x%08lx\n",
                lnk_path.toUtf8().constData(), (unsigned long)hr);
        return SUCCEEDED(hr);
    }

    // 跳列表要求 AppID 关联到一个"已安装"的快捷方式（.lnk 内写入相同 AppID），
    // 否则 AppendCategory 报 E_ACCESSDENIED。便携版首次启动时自装到用户开始菜单
    static void ensureShortcut()
    {
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const QString appId = QString::fromWCharArray(kAppId);
        auto hasAppId = [&appId](const QString& lnk) {
            return QFileInfo::exists(lnk) && shortcutAppId(lnk) == appId;
        };

        wchar_t start_menu[MAX_PATH]{};
        if (!SHGetSpecialFolderPathW(nullptr, start_menu, CSIDL_PROGRAMS, FALSE))
            return;
        const QString lnk_path = QString::fromWCharArray(start_menu)
            + QStringLiteral("\\windows-player.lnk");
        if (hasAppId(lnk_path))
            return; // 当前用户开始菜单已有带正确 AppID 的快捷方式（安装器或自装）

        // R95（O-05）：安装器以管理员运行时 {autoprograms} 落到"所有用户"开始菜单。
        // 旧实现只查当前用户目录 → 又自装一份，开始菜单出现两个同名快捷方式。
        // 先看全机目录：已有带正确 AppID 的快捷方式就收工；旧版安装器留下的无 AppID
        // 快捷方式先尝试就地补写，无权限则不再自装第二份（宁可跳列表分类暂不可用，
        // 也不要双快捷方式）。
        wchar_t common_programs[MAX_PATH]{};
        if (SHGetSpecialFolderPathW(nullptr, common_programs, CSIDL_COMMON_PROGRAMS, FALSE)) {
            const QString common_lnk = QString::fromWCharArray(common_programs)
                + QStringLiteral("\\windows-player.lnk");
            if (QFileInfo::exists(common_lnk)) {
                if (shortcutAppId(common_lnk) == appId)
                    return;
                if (saveShortcutWithAppId(common_lnk, exe))
                    return;
                fprintf(stderr, "[jumplist] 全机快捷方式缺 AppID 且无法更新，跳过自装以避免双快捷方式\n");
                return;
            }
        }

        if (QFileInfo::exists(lnk_path)) {
            // 当前用户目录里有一份旧 AppID 的快捷方式：删掉重建
            QFile::remove(lnk_path);
            fprintf(stderr, "[jumplist] 快捷方式 AppID 过期，重建 %s\n",
                    lnk_path.toUtf8().constData());
        }
        if (saveShortcutWithAppId(lnk_path, exe)) {
            // 通知资源管理器扫描新 .lnk——不通知它可能永远不解析，AppID 注册不生效
            SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, start_menu, nullptr);
        }
    }

    // 自动"最近"目标：SHAddToRecentDocs 只要求进程 AppID，无需自定义分类注册。
    // AppendCategory 被拒（未安装场景）时，跳列表仍会显示系统自动维护的 Recent。
    // 返回是否真正喂入（调用方用于"取第一条存在的文件"遍历）
    static bool addRecentAuto(const QString& path)
    {
        const QString local = path.startsWith("file://") ? QUrl(path).toLocalFile() : path;
        if (local.isEmpty() || !QFileInfo::exists(local))
            return false;
        IShellItem* item = nullptr;
        if (FAILED(SHCreateItemFromParsingName(reinterpret_cast<LPCWSTR>(local.utf16()),
                                               nullptr, IID_PPV_ARGS(&item))))
            return false;
        SHARDAPPIDINFO info{};
        info.pszAppID = kAppId;
        info.psi = item;
        SHAddToRecentDocs(SHARD_APPIDINFO, &info);
        item->Release();
        fprintf(stderr, "[jumplist] auto-recent: %s\n", local.toUtf8().constData());
        return true;
    }

    void rebuild(const QStringList& recent)
    {
        Microsoft::WRL::ComPtr<ICustomDestinationList> list;
        HRESULT hr = CoCreateInstance(CLSID_DestinationList, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(list.ReleaseAndGetAddressOf()));
        if (FAILED(hr)) {
            fprintf(stderr, "[jumplist] CoCreateInstance 失败 hr=0x%08lx\n", (unsigned long)hr);
            return;
        }
        UINT max_slots = 0;
        IObjectArray* removed = nullptr;
        hr = list->BeginList(&max_slots, IID_PPV_ARGS(&removed));
        if (FAILED(hr)) {
            fprintf(stderr, "[jumplist] BeginList 失败 hr=0x%08lx\n", (unsigned long)hr);
            return;
        }
        // removed 里是用户取消固定的旧条目，直接忽略即可
        if (removed) removed->Release();

        Microsoft::WRL::ComPtr<IObjectCollection> items;
        hr = CoCreateInstance(CLSID_EnumerableObjectCollection, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(items.ReleaseAndGetAddressOf()));
        if (FAILED(hr)) {
            list->AbortList();
            return;
        }

        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);

        // 最新优先，最多留 max_slots-2 条（留余量给系统"固定/关闭"类条目）
        const int cap = qBound(1, (int)max_slots - 2, 10);
        int added = 0;
        for (const QString& path : recent) {
            if (added >= cap) break;
            const QString local = path.startsWith("file://") ? QUrl(path).toLocalFile() : path;
            if (local.isEmpty() || !QFileInfo::exists(local)) continue;

            Microsoft::WRL::ComPtr<IShellLink> link;
            hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(link.ReleaseAndGetAddressOf()));
            if (FAILED(hr)) continue;
            link->SetPath(exe);
            link->SetArguments(reinterpret_cast<LPCWSTR>(local.utf16()));
            // 每个条目要有独立标题（默认取链接目标名，会全部显示成 exe 名）
            IPropertyStore* props = nullptr;
            if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&props)))) {
                PROPVARIANT pv;
                const QString title = QFileInfo(local).completeBaseName();
                if (SUCCEEDED(InitPropVariantFromString(reinterpret_cast<LPCWSTR>(title.utf16()), &pv)))
                    props->SetValue(kPKEY_Title, pv);
                props->Commit();
                PropVariantClear(&pv);
                props->Release();
            }
            if (SUCCEEDED(items->AddObject(link.Get())))
                ++added;
        }

        if (added > 0) {
            hr = list->AppendCategory(L"最近播放", items.Get());
            fprintf(stderr, "[jumplist] AppendCategory %d 条 hr=0x%08lx\n", added, (unsigned long)hr);
        }
        hr = list->CommitList();
        if (FAILED(hr))
            fprintf(stderr, "[jumplist] CommitList 失败 hr=0x%08lx\n", (unsigned long)hr);
    }
};

#endif

// ---- 单实例转发：定位「本应用首实例的主窗口」----
// 历史：原实现硬编码 "Qt683QWindowIcon"，Qt 一升级类名就变，转发静默失效；
// 之后改成按类名"族"匹配（Qt6<digits>QWindowIcon / Qt<digits>QWindowIcon）。
// R94（O-06）：类名族只能说明"这是个 Qt 窗口"——**任何** Qt 应用都是这个类名，
// 旧实现记下第一个枚举到的类名再 FindWindowW(cls) 取同类第一个顶层窗口，别的
// Qt 程序（或本进程别的同名类窗口）都可能被当成首实例，文件被发到别人的窗口上
// （对方不认 FileForwardFilter::kMagic，等于静默丢失）。现在候选窗口必须同时满足：
//   1) 可见（隐藏的 splash/工具窗口不是转发目标）；
//   2) 类名属于 Qt 窗口类族（对 Qt 小版本升级免疫）；
//   3) **属于本应用**：窗口级 AppUserModelID == JumpList::kAppId（首实例主窗口在
//      main() 里显式写入，见 markWindowAppId）；属性读不到时退一步比对窗口所属
//      进程的 exe 路径与本进程相同（同 exe 的另一实例）。
// 枚举到即直接返回该 HWND，不再 FindWindowW 二次查找（二次查找会忽略身份校验）。
// 注：EnumWindows 回调是无捕获要求的（Win32 直接调函数指针，不能有闭包状态），
//     需要的可变状态一律经 LPARAM 透传。
namespace {
struct QtWindowSearchCtx { HWND hwnd = nullptr; };

// 类名形如 Qt683QWindowIcon：前缀 "Qt" + 若干数字 + "QWindowIcon"（结尾）
bool looksLikeQtWindowClass(const std::wstring& cls)
{
    static const std::wstring kPrefix = L"Qt";
    static const std::wstring kSuffix = L"QWindowIcon";
    if (cls.size() <= kPrefix.size() + kSuffix.size())
        return false;
    if (cls.compare(0, kPrefix.size(), kPrefix) != 0)
        return false;
    if (cls.compare(cls.size() - kSuffix.size(), kSuffix.size(), kSuffix) != 0)
        return false;
    for (size_t i = kPrefix.size(); i < cls.size() - kSuffix.size(); ++i)
        if (cls[i] < L'0' || cls[i] > L'9')
            return false;
    return true;
}

// 读窗口自己的 AppUserModelID。注意 SHGetPropertyStoreForWindow 只返回**窗口级**
// 属性，不会回退到进程级 SetCurrentProcessExplicitAppUserModelID——所以首实例
// 必须显式给主窗口写一份（markWindowAppId）。
QString windowAppId(HWND w)
{
    Microsoft::WRL::ComPtr<IPropertyStore> store;
    if (FAILED(SHGetPropertyStoreForWindow(w, IID_PPV_ARGS(store.ReleaseAndGetAddressOf()))))
        return {};
    PROPVARIANT pv;
    PropVariantInit(&pv);
    QString out;
    if (SUCCEEDED(store->GetValue(kPKEY_AppUserModelId, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
        out = QString::fromWCharArray(pv.pwszVal);
    PropVariantClear(&pv);
    return out;
}

// 候选窗口所属进程的 exe 是否就是本进程的 exe（窗口 AppID 读不到时的兜底判据）
bool windowOwnedBySelfExe(HWND w)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (!pid)
        return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h)
        return false;
    wchar_t other[1024]{};
    wchar_t self[1024]{};
    DWORD n = static_cast<DWORD>(std::size(other));
    const DWORD m = GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self)));
    const bool same = QueryFullProcessImageNameW(h, 0, other, &n) && m > 0 && lstrcmpiW(other, self) == 0;
    CloseHandle(h);
    return same;
}

bool isOwnMainWindow(HWND w)
{
    if (!IsWindowVisible(w))
        return false;
    wchar_t buf[256]{};
    if (!GetClassNameW(w, buf, static_cast<int>(std::size(buf))))
        return false;
    if (!looksLikeQtWindowClass(std::wstring(buf)))
        return false;
    if (windowAppId(w) == QString::fromWCharArray(JumpList::kAppId))
        return true;
    return windowOwnedBySelfExe(w);
}

BOOL CALLBACK enumOwnWindow(HWND w, LPARAM lp)
{
    auto* c = reinterpret_cast<QtWindowSearchCtx*>(lp);
    if (c->hwnd)
        return FALSE; // 已找到，停
    if (isOwnMainWindow(w)) {
        c->hwnd = w;
        return FALSE;
    }
    return TRUE;
}

// 给主窗口写窗口级 AppUserModelID（与进程级同值，不影响任务栏分组）——
// 跨进程识别"这是本应用的窗口"只有窗口级属性读得到
void markWindowAppId(HWND w)
{
    Microsoft::WRL::ComPtr<IPropertyStore> store;
    if (FAILED(SHGetPropertyStoreForWindow(w, IID_PPV_ARGS(store.ReleaseAndGetAddressOf()))))
        return;
    PROPVARIANT pv;
    if (FAILED(InitPropVariantFromString(JumpList::kAppId, &pv)))
        return;
    if (SUCCEEDED(store->SetValue(kPKEY_AppUserModelId, pv)))
        store->Commit();
    PropVariantClear(&pv);
}
} // namespace

static HWND findOwnMainWindow()
{
    QtWindowSearchCtx ctx;
    EnumWindows(&enumOwnWindow, reinterpret_cast<LPARAM>(&ctx));
    return ctx.hwnd;
}

int main(int argc, char* argv[])
{
    // GUI 子系统下 stderr 重定向到文件是全缓冲，崩溃时尾部日志会丢失；
    // 无缓冲保证每条日志即时落盘（soak/崩溃诊断必需）
    setvbuf(stderr, nullptr, _IONBF, 0);

    // R66：启动剖析——WP_BOOT_PROF=1 时输出各阶段耗时（进程起点对齐的累计毫秒）。
    // 默认关闭（零成本：一次 qputenv 查询），剖析时 `set WP_BOOT_PROF=1` 即开
    const bool bootProf = qEnvironmentVariableIsSet("WP_BOOT_PROF");
    const qint64 bootT0 = bootProf ? QDateTime::currentMSecsSinceEpoch() : 0;
    auto bootMark = [&](const char* stage) {
        if (bootProf)
            fprintf(stderr, "[boot] %-18s %lld ms\n", stage,
                    QDateTime::currentMSecsSinceEpoch() - bootT0);
    };
    bootMark("proc-start");

    QGuiApplication app(argc, argv);
    bootMark("qt-app"); // QGuiApplication：平台插件/DPI/字体初始化
    app.setOrganizationName("windows-player");
    // 显式选 Fusion 风格：默认（Windows 11 上是 native 风格）不支持 background
    // 定制，QML 里的 Frame/Slider 自定义底色被静默丢弃（"The current style does
    // not support customization of this control"），控制栏与进度条外观全部走
    // 主题默认值。QQuickStyle 属 QuickControls2 模块，这里用其静态方法的 C++
    // 入口（Qt6: QQuickStyle::setStyle，在链接的 Qt6::QuickControls2 里）
    QQuickStyle::setStyle(QStringLiteral("Fusion"));

#ifdef Q_OS_WIN
    SetUnhandledExceptionFilter(wpCrashHandler); // R22 soak:崩溃栈自举
    // R21-3：AppUserModelID 须在任何窗口/跳列表操作前设置；
    // 自装快捷方式（跳列表要求 AppID 有已安装的 .lnk 凭证，否则 AppendCategory 报拒绝访问）
    JumpList::setAppId();
    JumpList::ensureShortcut();
#endif

#ifdef Q_OS_WIN
    // R21-1：单实例——已有一个实例时，把文件参数转发过去后本进程直接退出。
    // 命名互斥量泄漏无碍（进程死时内核自动释放）
    HANDLE instance_mutex = CreateMutexW(nullptr, FALSE, L"Local\\windows-player-instance");
    const bool already_running = instance_mutex && GetLastError() == ERROR_ALREADY_EXISTS;
    if (already_running) {
        if (argc > 1) {
            // 载荷：所有文件参数以 '\0' 分隔 + 末尾一个 '\0'。
            // 原实现只转发 argv[1]——资源管理器多选打开（拖多个文件到 exe 图标）
            // 时其余文件被静默丢弃，用户以为"程序只认一个文件"
            std::wstring blob;
            for (int i = 1; i < argc; ++i) {
                blob += QString::fromLocal8Bit(argv[i]).toStdWString();
                blob.push_back(L'\0');
            }
            // R94（O-06）：首实例的窗口比互斥量晚得多才出现（loadFromModule 之后），
            // 窗口出现后还要再等几行才装好 FileForwardFilter——两步都可能"差一点"。
            // 旧实现找不到窗口就直接放弃转发（文件静默丢失）。现在分两步等：
            //   ① 每 100ms 枚举一次，最多等 8s，等"本应用的主窗口"出现
            //      （findOwnMainWindow 只认带本应用 AppID / 本 exe 的 Qt 窗口，
            //      别的 Qt 程序的窗口不会被误认）；
            //   ② 发 WM_COPYDATA 用 SendMessageTimeout 并看回执：接收端处理成功
            //      返回 TRUE（见 FileForwardFilter），回 0 说明过滤器还没装好，
            //      隔 50ms 重发，最多 3s。超时仍无回执才放弃。
            if (!blob.empty()) {
                COPYDATASTRUCT cd{};
                cd.dwData = FileForwardFilter::kMagic;
                cd.cbData = static_cast<DWORD>(blob.size() * sizeof(wchar_t));
                cd.lpData = const_cast<wchar_t*>(blob.c_str());
                HWND hwnd = findOwnMainWindow();
                for (int i = 0; !hwnd && i < 80; ++i) {
                    Sleep(100);
                    hwnd = findOwnMainWindow();
                }
                bool delivered = false;
                if (hwnd) {
                    for (int i = 0; i < 60 && !delivered; ++i) {
                        DWORD_PTR ack = 0;
                        if (SendMessageTimeoutW(hwnd, WM_COPYDATA, 0,
                                                reinterpret_cast<LPARAM>(&cd),
                                                SMTO_ABORTIFHUNG | SMTO_NORMAL, 3000, &ack)
                            && ack)
                            delivered = true;
                        else
                            Sleep(50);
                    }
                }
                if (!hwnd)
                    fprintf(stderr, "[single] 首实例窗口未找到（等待 8s），放弃转发\n");
                else if (!delivered)
                    fprintf(stderr, "[single] 首实例未确认接收，放弃转发\n");
            }
        }
        fprintf(stderr, "[single] 已有实例运行，退出\n");
        return 0;
    }
#endif

    qmlRegisterType<VideoRhiItem>("player", 1, 0, "VideoRhiItem"); // R5：GPU 渲染项

    PlayerController controller;
    bootMark("controller"); // controller 构造：设置读回/设备枚举/媒体库句柄
    MediaLibrary library; // R15：媒体库
    UpdateChecker updater; // R24：更新检查（生命周期与 app 一致，QML 读开关/收提示）
    // R39：主题对象（C++ context property）。原为 QML 单例 Theme.qml，但 Qt 6.8.3
    // + 本机构建下 pragma Singleton 的属性读取返回 undefined——整屏 70+ 处
    // "Unable to assign [undefined] to QColor"，配色静默全失效。改走 QObject 属性
    Theme theme;
    theme.setLight(controller.themeLight());
    if (!controller.accentColor().isEmpty())
        theme.setAccent(controller.accentColor());
    // controller 侧的主题变更（设置页切换）实时同步到 Theme
    QObject::connect(&controller, &PlayerController::themeChanged, &theme, [&controller, &theme] {
        theme.setLight(controller.themeLight());
        theme.setAccent(controller.accentColor());
    });

    QQmlApplicationEngine* engine = new QQmlApplicationEngine();
    // 指针重载：QQmlEngine::addImageProvider(id, QQmlImageProviderBase*) 接管所有权
    // （引擎析构时 delete 它）。VideoImageProvider 无状态、只持有指向
    // controller.videoFrameSink() 的非拥有指针，因此"谁释放它"都安全
    // —— 详见 VideoImageProvider.h 关于历史堆损坏的注释
    engine->addImageProvider(QLatin1String("videoframes"),
                             new VideoImageProvider(&controller.videoFrameSink()));
    engine->rootContext()->setContextProperty(QLatin1String("controller"), &controller);
    engine->rootContext()->setContextProperty(QLatin1String("Theme"), &theme);
    engine->rootContext()->setContextProperty(QLatin1String("library"), &library);
    engine->rootContext()->setContextProperty(QLatin1String("updater"), &updater);
    // H5r5：关于页版本从构建宏取（单一真值源 project()），此前硬编码已落后两个版本
    engine->rootContext()->setContextProperty(
        QLatin1String("appVersion"), QStringLiteral(APP_VERSION));
    // 命令行传视频路径则启动即播放（M1 无人值守验证用；界面仍可 FileDialog 打开）。
    // 多选打开（资源管理器拖多个文件到 exe）时给的是列表，QML 侧取首个播放、
    // 其余入列——与单实例转发的处理口径一致
    {
        QStringList startupFiles;
        for (int i = 1; i < argc; ++i)
            startupFiles << QString::fromLocal8Bit(argv[i]);
        engine->rootContext()->setContextProperty(
            QLatin1String("startupFile"),
            startupFiles.isEmpty() ? QString() : startupFiles.first());
        engine->rootContext()->setContextProperty(
            QLatin1String("startupFiles"), startupFiles);
    }
    engine->loadFromModule("player", "Main");
    bootMark("qml-loaded"); // QML 编译缓存加载 + 全部 Component 实例化（通常是最大头）
    if (engine->rootObjects().isEmpty())
        return -1;    // H4：app.exec() 返回前（engine/VideoRhiItem 仍存活时）先停内核、join 视频线程，
    // 杜绝局部变量逆序析构（engine 先亡、controller 后亡）窗口内视频线程回调已释放的 rhiItem_
    QObject::connect(&app, &QGuiApplication::aboutToQuit, &controller,
                     [&controller] { controller.shutdown(); });
    // R24：启动后 15s 再查更新——避开启动高峰，无网/404 静默
    QTimer::singleShot(15000, &updater, [&updater] { updater.check(); });

    // R24 收尾：媒体库续播进度联动（此前 MediaLibrary::updatePosition 全项目无调用者，
    // 导致卡片进度角标恒不显示）。positionChanged 是**每帧**（解码线程）发射的，
    // 直接接会每帧写一次 library.json —— 这里用 5s 主线程节流，且只在位置有效时落盘。
    // 顺带过滤"刚开播"（<1s）与"已停/EOF"（currentFilePath() 已清空）两种无效态。
    {
        auto* posTimer = new QTimer(&controller); // 随 controller 生命周期
        posTimer->setInterval(5000);
        QObject::connect(posTimer, &QTimer::timeout, &library,
                         [&controller, &library] {
            const QString path = controller.currentFilePath();
            const double dur = controller.duration();
            if (path.isEmpty() || dur <= 0)
                return;
            const double pos = controller.position();
            if (pos < 1.0)
                return;
            library.updatePosition(path, pos);
        });
        posTimer->start();
    }

#ifdef Q_OS_WIN
    // R21-1：首实例安装 WM_COPYDATA 接收器（互斥量句柄故意不关，守住进程生命周期）
    auto* main_win = qobject_cast<QQuickWindow*>(engine->rootObjects().first());
    // ThumbBar / JumpList 用栈对象而非 static：**static 局部变量活到 main 返回**，
    // 比栈上的 QGuiApplication app 更晚析构。ThumbBar 析构要调 COM
    // （SetProgressState）、JumpList 的 ComPtr 也要 Release——那时 Qt 已析构、
    // COM 状态不确定，表现为退出时 0xc0000374 堆损坏。栈对象按逆序析构，
    // 它们在 app 之后声明 → 先于 app 销毁，COM 环境仍然有效
    ThumbBar thumb_bar(&controller, main_win);
    JumpList jump_list;
    if (main_win) {
        // R94（O-06）：主窗口写窗口级 AppUserModelID——第二实例靠它认出"自己的窗口"
        markWindowAppId((HWND)main_win->winId());
        // R83：启用任务栏图标拖拽——shell 投递 WM_DROPFILES，经上方 FileForwardFilter
        // 走与第二实例转发同一套 open/入列/前置逻辑（QML DropArea 只覆盖窗口内拖入）
        DragAcceptFiles((HWND)main_win->winId(), TRUE);
        // 过滤器不持有所有权语义需求，用 new 挂 app（进程级事件过滤器本就该活到 app 结束）
        app.installNativeEventFilter(new FileForwardFilter(&controller, main_win));

        // R43：全局热键——注入主窗口 HWND（RegisterHotKey 目标），
        // WM_HOTKEY 经此过滤器分发回 controller（最小化时也生效）
        controller.setHotkeyWindow((HWND)main_win->winId());
        app.installNativeEventFilter(new GlobalHotkeyFilter(&controller));

        // R21-2：任务栏缩略图按钮（上一集/播放暂停/下一集），随播放状态换图标
        app.installNativeEventFilter(&thumb_bar);
        if (thumb_bar.init((HWND)main_win->winId())) {
            QObject::connect(&controller, &PlayerController::stateChanged, main_win,
                             [&controller, &thumb_bar] {
                thumb_bar.updatePlayIcon(controller.isPlaying(), controller.isPaused());
                // R77：状态变化同步刷任务栏进度态（播放/暂停/停止）
                thumb_bar.updateProgress(controller.isPlaying(), controller.isPaused(),
                                         controller.position(), controller.duration());
            });
            // R77：进度跟随 positionChanged（50ms 高频——updateProgress 内部按 1s 节流）
            QObject::connect(&controller, &PlayerController::positionChanged, main_win,
                             [&controller, &thumb_bar] {
                thumb_bar.updateProgress(controller.isPlaying(), controller.isPaused(),
                                         controller.position(), controller.duration());
            });
        }

        // R21-3：最近播放变化时重建跳列表（含启动时已有历史的一次初始重建）；
        // recentChanged = open() 成功的信号，取最新一条喂系统自动 Recent
        //（AppendCategory 被拒时的兜底，只要求进程 AppID）
        jump_list.rebuild(controller.recent());
        // 启动时命令行/QML Component.onCompleted 的 open() 早于下面的 connect，
        // 首条 Recent 在这里补喂（recent 里可能有已删除文件，喂到第一条存在的为止）
        for (const QString& p : controller.recent())
            if (JumpList::addRecentAuto(p)) break;
        // recentChanged 信号无参数：零参 lambda。
        // 只捕获栈上仍存活的 &controller / &jump_list（两者都活到 main 返回，
        // 比 main_win 更久——main_win 由 engine 持有，engine 析构更早）
        QObject::connect(&controller, &PlayerController::recentChanged, main_win,
                         [&controller, &jump_list] {
            const QStringList rec = controller.recent();
            if (!rec.isEmpty())
                JumpList::addRecentAuto(rec.first());
            jump_list.rebuild(rec);
        });
    }
#endif

    // M3 同步诊断：每 5s 打印视频 pts / 音频时钟 / 偏差（stderr）
    QTimer sync_timer;
    QObject::connect(&sync_timer, &QTimer::timeout, &controller, [&controller] {
        if (!controller.isPlaying())
            return;
        const double vpos = controller.position();
        const double aclk = controller.audioClock();
        // EOF 后视频停在末帧而音频把缓冲排空（实测多走约 0.2s），
        // drift 会冻结在 -0.7s 左右并永远不归零 —— 那不是失步，是
        // "已经没有新的音频样本可播了"。此时报一个具体数字会误导：
        // 性能面板会让人以为播放结束这段出了音画不同步。
        // 实测（180s 素材，3 分钟播放）：播放中 drift 在 ±0.09s 内振荡、
        // 无累积趋势；EOF 瞬间跳到 -0.731s 后永久静止。
        // 判据：音频时钟已越过视频末帧（说明缓冲正在/已排空）即视为 N/A。
        const bool drained = aclk > 0.0 && vpos > 0.0 && aclk - vpos > 0.4;
        if (drained) {
            fprintf(stderr, "[sync] video=%.3fs audio=%.3fs drift=n/a (EOF 缓冲排空中) "
                            "underruns=%llu dropped=%llu\n",
                    vpos, aclk,
                    (unsigned long long)controller.audioUnderruns(),
                    (unsigned long long)controller.videoDropped());
            return;
        }
        fprintf(stderr, "[sync] video=%.3fs audio=%.3fs drift=%.3fs underruns=%llu dropped=%llu\n",
                vpos, aclk, vpos - aclk,
                (unsigned long long)controller.audioUnderruns(),
                (unsigned long long)controller.videoDropped());
    });
    sync_timer.start(5000);

    // 自动化验证钩子：WP_SEEK_AT=<秒> 时在播放 WP_SEEK_AT 秒后跳到 WP_SEEK_TO 秒；
    // WP_VOLUME=<0~1> 设置软件音量（WP_AUTOTEST 用，正常使用不受影响）
    const QString seekAt = qEnvironmentVariable("WP_SEEK_AT");
    const QString seekTo = qEnvironmentVariable("WP_SEEK_TO");
    const QString volStr = qEnvironmentVariable("WP_VOLUME");
    if (!volStr.isEmpty()) {
        bool ok = false;
        const float v = volStr.toFloat(&ok);
        if (ok) {
            controller.setVolume(v);
            fprintf(stderr, "[autotest] volume -> %.2f\n", v);
        }
    }
    // WP_SPEED=<倍率>：启动即设定倍速（自动化验证用）
    const QString speedStr = qEnvironmentVariable("WP_SPEED");
    if (!speedStr.isEmpty()) {
        bool ok = false;
        const float s = speedStr.toFloat(&ok);
        if (ok && s > 0) {
            controller.setSpeed(s);
            fprintf(stderr, "[autotest] speed -> %.2fx\n", s);
        }
    }
    // WP_PLAYLIST=<路径1,路径2,...>：启动入列并播第一集（M5 连播验证用）
    const QString playlistStr = qEnvironmentVariable("WP_PLAYLIST");
    if (!playlistStr.isEmpty()) {
        QStringList files = playlistStr.split(',', Qt::SkipEmptyParts);
        for (QString& f : files)
            f = f.trimmed();
        if (!files.isEmpty()) {
            fprintf(stderr, "[autotest] playlist %lld 项\n", (long long)files.size());
            // WP_LOOP=1：列表循环（R16 soak 复现条件——EOF→reopen→atempo 重建反复发生）
            if (qEnvironmentVariable("WP_LOOP") == "1") {
                controller.setLoopPlaylist(true);
                fprintf(stderr, "[autotest] loop on\n");
            }
            controller.addToPlaylist(files);
        }
    }
    if (!seekAt.isEmpty() && !seekTo.isEmpty()) {
        bool okA = false, okT = false;
        const int at = seekAt.toInt(&okA);
        const double to = seekTo.toDouble(&okT);
        if (okA && okT && at > 0) {
            QTimer::singleShot(at * 1000, [&controller, to] {
                fprintf(stderr, "[autotest] seek -> %.1fs\n", to);
                controller.seek(to);
            });
        }
    }

    // WP_SHOT=<秒>[,路径]：N 秒后应用内自截窗口存 PNG（黑屏验证用——
    // 外部 PrintWindow 抓不到 D3D 交换链，只能用 Qt 同管线 grabWindow）
    const QString shotStr = qEnvironmentVariable("WP_SHOT");
    if (!shotStr.isEmpty()) {
        const QStringList sp = shotStr.split(',');
        const int after = sp.value(0).toInt();
        const QString path = sp.value(1, "wp_shot.png");
        if (after > 0 && !engine->rootObjects().isEmpty()) {
            auto* win = qobject_cast<QQuickWindow*>(engine->rootObjects().first());
            QTimer::singleShot(after * 1000, win, [win, path] {
                const QImage img = win->grabWindow();
                const bool ok = img.save(path);
                fprintf(stderr, "[autotest] shot %s %dx%d -> %s\n",
                        ok ? "ok" : "FAIL", img.width(), img.height(),
                        path.toUtf8().constData());
            });
        }
    }

    // WP_LIBRARY_SCAN=<目录>：媒体库扫描验证（R15，缩略图/时长管道）
    const QString libScan = qEnvironmentVariable("WP_LIBRARY_SCAN");
    if (!libScan.isEmpty()) {
        library.scan(libScan);
        fprintf(stderr, "[library] 扫描 %s\n", libScan.toUtf8().constData());
    }

    // WP_SEEK_STRESS=<次数>：每 200ms 随机 seek 一次（R8 稳定性压力测试）
    const QString stressStr = qEnvironmentVariable("WP_SEEK_STRESS");
    if (!stressStr.isEmpty() && !engine->rootObjects().isEmpty()) {
        bool okS = false;
        const int stressN = stressStr.toInt(&okS);
        if (okS && stressN > 0) {
            auto* win = qobject_cast<QQuickWindow*>(engine->rootObjects().first());
            auto* timer = new QTimer(win);
            auto* done = new int(0); // 引用语义计数（值捕获会让每次回调各拿一份拷贝）
            QObject::connect(timer, &QTimer::timeout, win, [&controller, timer, stressN, done]() {
                if (*done >= stressN || !controller.isPlaying()) {
                    fprintf(stderr, "[stress] 完成 %d 次随机 seek\n", *done);
                    timer->stop();
                    timer->deleteLater();
                    delete done;
                    return;
                }
                const double dur = controller.duration();
                if (dur > 0) {
                    const double target = dur * QRandomGenerator::global()->bounded(1000) / 1000.0;
                    controller.seek(target);
                }
                ++*done;
            });
            timer->start(200);
            fprintf(stderr, "[stress] 随机 seek 压力测试开始：%d 次\n", stressN);
        }
    }

    // R27：WP_AUDIO_SWITCH=<延迟秒>:<设备名>：播放中热切换输出设备。
    // 用于验证"切换不断播"——判据是切换前后的"未播秒数"不应归零（缓冲被保留），
    // 以及 underruns 增量。设备名写"默认"表示切回系统默认。
    // 例：WP_AUDIO_SWITCH="4:耳机 (2- Realtek(R) Audio)"
    const QString audioSwitch = qEnvironmentVariable("WP_AUDIO_SWITCH");
    if (!audioSwitch.isEmpty() && !engine->rootObjects().isEmpty()) {
        const int colon = audioSwitch.indexOf(':');
        bool okD = false;
        const int delaySec = colon > 0 ? audioSwitch.left(colon).toInt(&okD) : -1;
        const QString devName = colon > 0 ? audioSwitch.mid(colon + 1) : QString();
        if (okD && delaySec >= 0 && !devName.isEmpty()) {
            auto* dtimer = new QTimer(&controller);
            dtimer->setSingleShot(true);
            QObject::connect(dtimer, &QTimer::timeout, &controller,
                             [&controller, devName, dtimer]() {
                                 const QString target = (devName == QLatin1String("默认"))
                                     ? QStringLiteral("系统默认") : devName;
                                 const uint64_t before = controller.audioUnderruns();
                                 fprintf(stderr, "[audio-test] 播放中切换输出设备 -> \"%s\"\n",
                                         target.toUtf8().constData());
                                 controller.setAudioDevice(target);
                                 fprintf(stderr, "[audio-test] 结果: %s；underruns %llu -> %llu\n",
                                         controller.audioStatus().toUtf8().constData(),
                                         (unsigned long long)before,
                                         (unsigned long long)controller.audioUnderruns());
                                 dtimer->deleteLater();
                             });
            dtimer->start(delaySec * 1000);
            fprintf(stderr, "[audio-test] %d 秒后切换到 \"%s\"\n", delaySec,
                    devName.toUtf8().constData());
        }
    }

    // R27：WP_SETTINGS=1：启动后自动打开设置对话框（配合 WP_SHOT 截图核对设置页布局）
    if (qEnvironmentVariable("WP_SETTINGS") == "1" && !engine->rootObjects().isEmpty()) {
        if (auto* win = qobject_cast<QQuickWindow*>(engine->rootObjects().first())) {
            // openSettings() 定义在 QML 根对象（ApplicationWindow）上，而它本身就是这个窗口
            QTimer::singleShot(900, win, [win]() {
                QMetaObject::invokeMethod(win, "openSettings");
            });
        }
    }

    // R27：WP_AUDIO_FAKE_REMOVE=<延迟秒>：向 SDL 事件队列注入一个"设备被移除"事件，
    // 用来验证热插拔处理**不会误切**——真实的设备还在列表里，判定逻辑应当按兵不动。
    // （真拔设备需要物理条件，本机无法自动复现，故用注入事件压"假阳性"这一侧）
    const QString fakeRemove = qEnvironmentVariable("WP_AUDIO_FAKE_REMOVE");
    if (!fakeRemove.isEmpty() && !engine->rootObjects().isEmpty()) {
        bool okF = false;
        const int fakeSec = fakeRemove.toInt(&okF);
        if (okF && fakeSec >= 0) {
            auto* ftimer = new QTimer(&controller);
            ftimer->setSingleShot(true);
            QObject::connect(ftimer, &QTimer::timeout, &controller, [&controller, ftimer]() {
                SDL_Event ev{};
                ev.type = SDL_AUDIODEVICEREMOVED;
                ev.adevice.which = 1;
                SDL_PushEvent(&ev);
                fprintf(stderr, "[audio-test] 已注入 AUDIODEVICEREMOVED（设备实际仍在，不应切换）\n");
                QTimer::singleShot(1200, &controller, [&controller]() {
                    fprintf(stderr, "[audio-test] 注入后仍在用: \"%s\"（应保持不变）\n",
                            controller.currentAudioDevice().toUtf8().constData());
                });
                ftimer->deleteLater();
            });
            ftimer->start(fakeSec * 1000);
        }
    }

    // WP_OPENCLOSE=<次数>：泄漏体检钩子（R23）——循环执行 open→play→stop，
    // 用于对比循环前后进程私有字节/句柄数是否增长（FFmpeg/SDL 资源泄漏探测）。
    // 与 WP_QUIT_AFTER 联用：循环结束后优雅退出，外部脚本收首尾采样。
    const QString ocStr = qEnvironmentVariable("WP_OPENCLOSE");
    if (!ocStr.isEmpty() && !engine->rootObjects().isEmpty()) {
        bool okO = false;
        const int ocN = ocStr.toInt(&okO);
        if (okO && ocN > 0 && !playlistStr.isEmpty()) {
            QStringList files = playlistStr.split(',', Qt::SkipEmptyParts);
            for (QString& f : files)
                f = f.trimmed();
            if (!files.isEmpty()) {
                auto* timer = new QTimer(&controller);
                auto* done = new int(0);
                QObject::connect(timer, &QTimer::timeout, &controller, [&controller, files, timer, ocN, done]() {
                    if (*done >= ocN) {
                        fprintf(stderr, "[openclose] 完成 %d 次开/关循环\n", *done);
                        timer->stop();
                        timer->deleteLater();
                        delete done;
                        return;
                    }
                    const QString& f = files[*done % files.size()];
                    // open 内部会先 stop/close 上一个文件，连续 open 即反复
                    // 走"关闭→重开"全路径，正是泄漏体检要压的路径
                    controller.open(f);
                    ++*done;
                });
                timer->start(3500); // 1.5s 播放 + 2s 余量，覆盖 reopen 全路径
                fprintf(stderr, "[openclose] 开/关循环体检开始：%d 次\n", ocN);
            }
        }
    }

    // WP_QUIT_AFTER=<秒>：N 秒后走窗口 close 流程优雅退出（持久化/soak 验证用，
    // 必须经 close() 触发 QML onClosing——直接 quit() 会绕过保存逻辑）
    const QString quitStr = qEnvironmentVariable("WP_QUIT_AFTER");
    if (!quitStr.isEmpty() && !engine->rootObjects().isEmpty()) {
        bool okQ = false;
        const int qsec = quitStr.toInt(&okQ);
        if (okQ && qsec > 0) {
            auto* win = qobject_cast<QQuickWindow*>(engine->rootObjects().first());
            QTimer::singleShot(qsec * 1000, win, [win] { win->close(); });
        }
    }

    // 事件循环结束后统一落盘（R2）：续播位置 + 设置。
    // 不依赖 QML 的 onClosing——Qt 6.8 下 QQuickWindow::close() 触发的
    // closing 信号在 ApplicationWindow handler 上不可靠（实测未回调）
    const int ret = app.exec();
    controller.saveAllState();
    // teardown 守卫：QML 树销毁期间，动态创建的弹幕 item 也会依次触发
    // Component.onDestruction 并回写父对象的 activeCount 计数。父对象此时可能
    // 已释放，无条件回写即 use-after-free。必须在销毁 engine **之前**置位
    // （比 QML 的 onClosing 可靠：后者只在窗口 close 路径触发）
    controller.setTearingDown(true);
    // 先停内核（join 音频/视频线程），再销毁 QML 树：
    //   1) 内核线程的帧回调会摸到 rhiItem_ / video_sink_，必须在这些对象死之前停
    //   2) 场景图/渲染线程的收尾依赖 QGuiApplication 的平台集成仍有效，
    //      所以引擎要在 main 返回（app 析构）之前显式销毁，不能靠逆序析构
    controller.shutdown();
    delete engine;
    engine = nullptr;
    return ret;
}
