cmake_minimum_required(VERSION 3.24)
project(windows-player VERSION 1.7.2 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# FFmpeg 预编译包解压目录（include/ lib/ bin/）
set(FFMPEG_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg" CACHE PATH "FFmpeg dev 包路径")

find_package(PkgConfig QUIET)
find_library(AVFORMAT_LIB avformat PATHS "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)
find_library(AVCODEC_LIB  avcodec  PATHS "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)
find_library(AVUTIL_LIB   avutil   PATHS "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)
find_library(SWSCALE_LIB  swscale  PATHS "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)
find_library(SWSAMPLE_LIB swresample PATHS "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)
find_library(AVFILTER_LIB avfilter PATHS "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)

if(NOT AVFORMAT_LIB OR NOT AVCODEC_LIB OR NOT AVUTIL_LIB)
    set(HAVE_FFMPEG OFF)
    message(STATUS "FFmpeg 开发库未找到，跳过内核 targets（解压 shared 包到 third_party/ffmpeg 后重新配置）")
else()
    set(HAVE_FFMPEG ON)
endif()

if(HAVE_FFMPEG)
add_library(ffmpeg::ffmpeg INTERFACE IMPORTED)
set_target_properties(ffmpeg::ffmpeg PROPERTIES
    INTERFACE_INCLUDE_DIRECTORIES "${FFMPEG_ROOT}/include"
    INTERFACE_LINK_LIBRARIES "${AVFORMAT_LIB};${AVCODEC_LIB};${AVUTIL_LIB};${SWSCALE_LIB};${SWSAMPLE_LIB};${AVFILTER_LIB}"
)

# SDL2 开发包（M2 音频输出；include/ lib/x64/ SDL2.dll）
set(SDL2_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sdl2" CACHE PATH "SDL2 dev 包路径")
find_library(SDL2_LIB SDL2 PATHS "${SDL2_ROOT}/lib/x64" NO_DEFAULT_PATH)
if(SDL2_LIB)
    set(HAVE_SDL2 ON)
    add_library(SDL2::SDL2 INTERFACE IMPORTED)
    set_target_properties(SDL2::SDL2 PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${SDL2_ROOT}/include"
        INTERFACE_LINK_LIBRARIES "${SDL2_LIB}"
    )
else()
    set(HAVE_SDL2 OFF)
    message(STATUS "SDL2 未找到（解压 VC 包到 third_party/sdl2 后重新配置）")
endif()

# libass 开发包（R25 特效字幕；include/ lib/ass.lib bin/*.dll，MSYS2 包 + lib.exe 导入库）
set(LIBASS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libass" CACHE PATH "libass 包路径")
if(EXISTS "${LIBASS_ROOT}/lib/ass.lib")
    set(HAVE_LIBASS ON)
    add_library(libass::libass INTERFACE IMPORTED)
    set_target_properties(libass::libass PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${LIBASS_ROOT}/include"
        INTERFACE_LINK_LIBRARIES "${LIBASS_ROOT}/lib/ass.lib"
    )
else()
    set(HAVE_LIBASS OFF)
    message(STATUS "libass 未找到（R25 特效字幕不可用，纯文本字幕路径不受影响）")
endif()

# ---------- probe：流信息查看工具（M0 交付物） ----------
add_executable(probe src/tools/probe.cpp)
target_compile_options(probe PRIVATE /utf-8)  # 源码是 UTF-8，MSVC 默认按本地码页解析会乱码
target_link_libraries(probe PRIVATE ffmpeg::ffmpeg)

# ---------- swr-bench：重采样器行为探针 + CPU 基准（R27 交付物） ----------
# 用途：验证 resampler=soxr 在什么条件下才真正参与（同率直通时是否静默失效），
# 并给出各档采样率转换的耗时量级。用法见 docs/PITFALLS.md §8。
add_executable(swr-bench src/tools/swr_bench.cpp)
target_compile_options(swr-bench PRIVATE /utf-8)
target_link_libraries(swr-bench PRIVATE ffmpeg::ffmpeg)
endif()

# ---------- player-app：QML 空窗口（Qt 就绪后自动纳入构建） ----------
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/qt/6.8.3/msvc2022_64")
    list(APPEND CMAKE_PREFIX_PATH "${CMAKE_CURRENT_SOURCE_DIR}/third_party/qt/6.8.3/msvc2022_64")
endif()
find_package(Qt6 QUIET COMPONENTS Quick QuickControls2 ShaderTools Network Concurrent)
# 需同时具备 Qt 与 FFmpeg：ffmpeg::ffmpeg IMPORTED 目标只在 HAVE_FFMPEG 时定义，
# 若仅有 Qt 而无 FFmpeg 就进入本块，会在下方 target_link_libraries 引用不到 ffmpeg::ffmpeg → 配置期硬报错
if(Qt6_FOUND AND HAVE_FFMPEG)
    qt_standard_project_setup()
    # loadFromModule 按 /qt/qml 前缀查找模块资源，必须启用 QTP0001 新策略
    qt_policy(SET QTP0001 NEW)
    qt_add_executable(player-app
        app/main.cpp
        app/app.rc                        # R9：图标与版本信息资源
        src/bridge/DanmakuClient.cpp      # R19：弹弹play API（Q_OBJECT）
        src/bridge/AssRenderer.cpp        # R25：libass 字幕位图渲染（无 Q_OBJECT）
        src/bridge/MediaLibrary.cpp       # R15：媒体库（Q_OBJECT）
        src/bridge/PlayerController.cpp   # Q_OBJECT，AUTOMOC 自动处理
        src/bridge/Theme.cpp              # R39：主题真值源（QML 单例在本环境不可用）
        src/bridge/UpdateChecker.cpp      # R24：更新检查（Q_OBJECT）
        src/bridge/VideoRhiItem.cpp       # R5：GPU YUV 渲染（QML_ELEMENT 自动注册）
        src/core/AudioConfig.cpp         # R27：音频输出纯逻辑（采样率/重采样器/设备名匹配）
        src/core/AudioOutput.cpp
        src/core/AudioTempo.cpp
        src/core/AssCompose.cpp          # R25：ASS 时间码/位图合成（纯逻辑，无 libass 依赖）
        src/core/DanmakuFilter.cpp       # R26：弹幕屏蔽词与模式分类（纯逻辑）
        src/core/SrtParser.cpp
        src/core/ClipExporter.cpp        # R30：片段截取（流拷贝转封装）
        src/core/VideoPlayer.cpp
    )
    target_include_directories(player-app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    # R5：QRhi（rhi/qrhi.h）位于 QtGui 的版本化头目录。
    # 第八轮 review：原写法拼出的实际是 ".../msvc2022_64/QtGui/6.8.3/QtGui"——**少一层 include/**，
    # 该路径不存在（实测；Qt6::Gui 自己已带正确路径，所以这个错一直没暴露）。
    # 改成真实存在的那条，并加 EXISTS 守卫，避免"看起来在补依赖、实际什么都没加"。
    get_filename_component(QT_INSTALL_INCLUDE "${Qt6_DIR}/../../.." ABSOLUTE)
    set(_wp_rhi_inc "${QT_INSTALL_INCLUDE}/include/QtGui/${Qt6_VERSION}/QtGui")
    if(EXISTS "${_wp_rhi_inc}/rhi/qrhi.h")
        target_include_directories(player-app PRIVATE "${_wp_rhi_inc}")
    endif()
    # 生成的 qmltyperegistrations.cpp 无 #include 却引用 QQuickRhiItem/VideoRhiItem，
    # 用 /FI 强制注入声明。
    # 第八轮 review：原写法 "/FI\"...\"" 在 Ninja 生成器下被原样传给 cl → 带引号的文件名 →
    # C1083（实测 -G Ninja 全仓编不过，VS 生成器正常）。拆成两个参数即可两边都对。
    target_compile_options(player-app PRIVATE /FI
        "${CMAKE_CURRENT_SOURCE_DIR}/src/qmlreg_force_include.h")

    # R9 补充：把 FFmpeg/SDL2 的 dll 自动拷到 exe 旁——
    # 否则直接双击 build\Release\player-app.exe 会报缺 dll（Qt 的 windeployqt 已覆盖）
    file(GLOB FFMPEG_DLLS "${FFMPEG_ROOT}/bin/*.dll")
    foreach(dll ${FFMPEG_DLLS})
        add_custom_command(TARGET player-app POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${dll}"
                    "$<TARGET_FILE_DIR:player-app>")
    endforeach()
    if(SDL2_LIB)
        get_filename_component(SDL2_DIR_ "${SDL2_LIB}" DIRECTORY)
        file(GLOB SDL2_DLLS "${SDL2_DIR_}/*.dll")
        foreach(dll ${SDL2_DLLS})
            add_custom_command(TARGET player-app POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${dll}"
                        "$<TARGET_FILE_DIR:player-app>")
        endforeach()
    endif()
    # R25：libass 依赖整链拷贝。libass 是 MSYS2(mingw64) 构建，静态导入 fontconfig /
    # freetype / harfbuzz / fribidi / glib / iconv / unibreak 等 30+ 个 DLL；
    # Windows 在进程启动时就要解析完整个导入链，缺任何一个都会直接启动失败
    # （而且只报"找不到模块"，不会说是哪一个）。所以整目录拷，不做逐个挑选。
    # 运行时的获取/重建方式见 docs/PITFALLS.md 的 R25 条目。
    if(HAVE_LIBASS)
        file(GLOB LIBASS_DLLS "${LIBASS_ROOT}/bin/*.dll")
        foreach(dll ${LIBASS_DLLS})
            add_custom_command(TARGET player-app POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${dll}"
                        "$<TARGET_FILE_DIR:player-app>")
        endforeach()
    endif()
    # FFmpeg 头文件在 C++ 编译单元需要这两个宏（libavutil/common.h 显式 #error 检查）
    target_compile_definitions(player-app PRIVATE __STDC_CONSTANT_MACROS __STDC_LIMIT_MACROS)
    # R24：构建期注入版本号，供 UpdateChecker 比较（与 project() 版本联动）
    target_compile_definitions(player-app PRIVATE APP_VERSION="${PROJECT_VERSION}")
    # app/app.rc 的 VERSIONINFO 用这三个分量（FILEVERSION 要求逗号分隔的整数，
    # 不能直接塞字符串）。此前 .rc 里硬编码了 4 处版本号，改 project(VERSION)
    # 后 exe 属性面板仍显示旧版本 —— 而用户报 bug 时报的正是这个值。
    # 单一真值源 = project(VERSION)，RC 与 UpdateChecker 都从它派生。
    string(REPLACE "." ";" _wp_ver_parts "${PROJECT_VERSION}")
    list(LENGTH _wp_ver_parts _wp_ver_len)
    if(_wp_ver_len GREATER 0)
        list(GET _wp_ver_parts 0 APP_VER_MAJOR)
    endif()
    if(_wp_ver_len GREATER 1)
        list(GET _wp_ver_parts 1 APP_VER_MINOR)
    endif()
    if(_wp_ver_len GREATER 2)
        list(GET _wp_ver_parts 2 APP_VER_PATCH)
    endif()
    target_compile_definitions(player-app PRIVATE
        APP_VERSION_MAJOR=${APP_VER_MAJOR}
        APP_VERSION_MINOR=${APP_VER_MINOR}
        APP_VERSION_PATCH=${APP_VER_PATCH}
        APP_VERSION_STRING="${PROJECT_VERSION}")
    # 崩溃排查：Release 也产出 player-app.map，供 scripts/resolve_rva.py 把裸 RVA 反解成符号。
    # 注意 map 必须与"崩溃的那个 exe"同一次链接产出——重建一次即同步，别拿陈旧 map 当依据。
    if(MSVC)
        target_link_options(player-app PRIVATE /MAP)
    endif()
    # QML 文件与 CMakeLists 不同目录时必须重映射资源别名，否则 qmldir 注册的类型路径对不上
    set_source_files_properties(app/qml/Main.qml PROPERTIES QT_RESOURCE_ALIAS "Main.qml")
    # Theme/Lang 已下沉到 C++（src/bridge/Theme.h + PlayerController::langText）：
    # Qt 6.8.3 + 本机构建下 pragma Singleton 的属性读取返回 undefined、JS 函数不可用
    qt_add_qml_module(player-app
        URI player
        VERSION 1.0
        QML_FILES
            app/qml/Main.qml
    )
    if(HAVE_SDL2)
        target_compile_definitions(player-app PRIVATE HAVE_SDL2=1)
        target_link_libraries(player-app PRIVATE SDL2::SDL2)
    endif()
    # QuickControls2：main.cpp 用 QQuickStyle::setStyle("Fusion")——默认的 native
    # 风格（Win11）不支持 background 定制，控制栏/进度条的自定义底色会被丢弃
    target_link_libraries(player-app PRIVATE Qt6::Quick Qt6::QuickPrivate Qt6::QuickControls2 Qt6::Network Qt6::Concurrent ffmpeg::ffmpeg)
    if(HAVE_LIBASS)
        target_link_libraries(player-app PRIVATE libass::libass)
        target_compile_definitions(player-app PRIVATE HAVE_LIBASS=1)
    endif()

    # R5：YUV→RGB shader 预编译（Vulkan 风格 GLSL → 各后端 .qsb，资源前缀 /shaders）
    if(TARGET Qt6::ShaderTools)
        qt_add_shaders(player-app "wp_shaders"
            PREFIX /shaders
            FILES
                app/shaders/yuv.vert
                app/shaders/yuv.frag
                app/shaders/sub.frag      # R25：字幕叠加片元阶段（顶点复用 yuv.vert）
        )
    else()
        message(STATUS "Qt6::ShaderTools 未安装，GPU YUV 渲染不可用（回退 RGB 路径）")
    endif()

    # ---- Qt 运行时部署：让"构建完直接跑 build/Release/player-app.exe"成立 ----
    # 背景：上面的 POST_BUILD 只拷贝 FFmpeg/SDL2/libass 的 DLL，Qt 的 30+ 个运行时
    # DLL、platforms 插件与 QML 模块目录过去全靠人工跑 windeployqt。于是"删掉
    # build/ 重建"这种本该无害的操作会变成破坏性的——exe 还在，运行时全没了：
    #   · 0xC0000135 (STATUS_DLL_NOT_FOUND)        缺运行时 DLL
    #   · "module QtQuick.Controls plugin not found" 缺 QML 模块/样式插件
    # 两者都不是代码问题，但会让"我啥都没改怎么就坏了"变成常态。
    #
    # 挂在 POST_BUILD 上：编译链接完自动部署，构建与"能直接运行"始终一致。
    # 关键参数 --qmldir app/qml：windeployqt 靠扫描 import 决定带哪些 QML 模块，
    # 缺它就漏掉 QtQuick.Controls/Dialogs/Layouts 与 Fusion 样式插件
    #（我们用了 QQuickStyle::setStyle("Fusion")，样式插件是必需的）。
    # --no-translations：本项目不用 Qt Linguist（见 Lang 的字典方案），省下几百 KB
    # 第八轮 review：本工程没有 install() 规则（全文件 0 条），`cmake --install` 会 exit 0 但产出
    # 0 个文件（实测）——要分发请用 scripts\package.ps1，别照旧注释做"静默空部署"。
    get_target_property(_qmake_exe Qt6::qmake IMPORTED_LOCATION)
    get_filename_component(_qt_bin_dir "${_qmake_exe}" DIRECTORY)
    set(_windeployqt "${_qt_bin_dir}/windeployqt.exe")
    if(EXISTS "${_windeployqt}")
        add_custom_command(TARGET player-app POST_BUILD
            COMMAND ${_windeployqt}
                    # R95（O-04）：原先写死 --release，Debug 构建会部署 Release 版 Qt DLL
                    # （与 Debug CRT 不匹配）。按当前配置选 --debug / --release
                    $<IF:$<CONFIG:Debug>,--debug,--release>
                    --no-translations
                    --qmldir "${CMAKE_CURRENT_SOURCE_DIR}/app/qml"
                    --dir "$<TARGET_FILE_DIR:player-app>"
                    "$<TARGET_FILE:player-app>"
            COMMENT "部署 Qt 运行时（windeployqt）"
            VERBATIM)
    else()
        message(WARNING "windeployqt.exe 未找到（找的是 ${_windeployqt}）。"
                        "构建后需手动部署，否则直接运行 exe 会报缺 DLL / 缺 QML 插件")
    endif()
elseif(Qt6_FOUND)
    message(STATUS "FFmpeg 缺失，跳过 player-app（解压 shared 包到 third_party/ffmpeg 后重新配置）")
else()
    message(STATUS "Qt6 未安装，跳过 player-app（先跑 probe）")
endif()

# ---------- wp-core-tests：内核单元测试（M4 倍速时钟契约） ----------
# 只依赖 SDL2，用 dummy 音频驱动即可跑（无需声卡/Qt/FFmpeg）；默认不进 ALL：
#   cmake --build build --config Release --target wp-core-tests
#   build\Release\wp-core-tests.exe      （可先 set SDL_AUDIODRIVER=dummy）
if(TARGET SDL2::SDL2)
    add_executable(wp-core-tests EXCLUDE_FROM_ALL
        tests/test_audio_clock.cpp
        src/core/AudioConfig.cpp
        src/core/AudioOutput.cpp
    )
    target_include_directories(wp-core-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    # 源码是 UTF-8：非 Qt 目标不会从 Qt6::Core 继承 /utf-8，
    # 缺了它 MSVC 会按本地码页(936)解析中文注释并吃掉行尾换行 → 语法爆炸
    target_compile_options(wp-core-tests PRIVATE /utf-8)
    target_link_libraries(wp-core-tests PRIVATE SDL2::SDL2)
endif()

# ---------- wp-timeline-tests：容器起点归一化 + EOF drain（R92） ----------
# 用 third_party/testmedia/t_ts_offset.ts（start_time=1.44s）验证：
#   1) 对外 position/duration/seek 全部归零到文件内时间
#   2) 视频解码器 EOF send nullptr 后尾帧全部上屏（原先每个文件丢 thread_count 帧）
# 素材无音轨，不需要声卡；但 VideoPlayer 链了 AudioOutput，仍要 SDL2。
if(TARGET SDL2::SDL2 AND TARGET ffmpeg::ffmpeg)
    add_executable(wp-timeline-tests EXCLUDE_FROM_ALL
        tests/test_timeline.cpp
        src/core/VideoPlayer.cpp
        src/core/AudioOutput.cpp
        src/core/AudioConfig.cpp
        src/core/AudioTempo.cpp
    )
    target_include_directories(wp-timeline-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_options(wp-timeline-tests PRIVATE /utf-8)
    target_compile_definitions(wp-timeline-tests PRIVATE
        __STDC_CONSTANT_MACROS __STDC_LIMIT_MACROS
        WP_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(wp-timeline-tests PRIVATE SDL2::SDL2 ffmpeg::ffmpeg)
endif()

# ---------- wp-audio-tests：音频输出纯逻辑单测（R27）——零依赖 ----------
# 被测的是 AudioConfig 的纯逻辑（采样率解析/是否重采样/重采样器解析/设备名匹配）。
# 真实 SDL 设备枚举与切换由 wp-core-tests 与端到端冒烟负责
add_executable(wp-audio-tests EXCLUDE_FROM_ALL
    tests/test_audio_config.cpp
    src/core/AudioConfig.cpp
)
target_include_directories(wp-audio-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_options(wp-audio-tests PRIVATE /utf-8)

# ---------- wp-packet-tests：PacketQueue 单测（R41）——零 Qt 依赖，仅 FFmpeg 头 ----------
# 覆盖 R22 评审修复的世代计数语义（flush 唤醒阻塞生产者丢弃旧包）。
# R95（O-04）：必须包在 TARGET ffmpeg::ffmpeg 内——无 FFmpeg 环境该 imported target
# 不定义，直接 target_link_libraries 会让配置期硬失败
if(TARGET ffmpeg::ffmpeg)
    add_executable(wp-packet-tests EXCLUDE_FROM_ALL
        tests/test_packet_queue.cpp
    )
    target_include_directories(wp-packet-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_options(wp-packet-tests PRIVATE /utf-8)
    target_link_libraries(wp-packet-tests PRIVATE ffmpeg::ffmpeg)

    # ---------- wp-tempo-tests：AudioTempo 公开 API 输入域单测（第六轮 review / R95 O-11）—— 仅 FFmpeg 头/库 ----------
    # 被测：init() 对 tempo<=0 的防御（tempo=0 会让 tempo_chain 的 while(s<0.5) 死循环）；
    # R95 起加测 describeChannelLayout 对超长自定义声道布局不截断（旧 64 字节缓冲会截断）。
    # 运行时需 FFmpeg DLL 在 PATH（import 库链接期需要），与 wp-packet-tests 同口径
    add_executable(wp-tempo-tests EXCLUDE_FROM_ALL
        tests/test_audio_tempo.cpp
        src/core/AudioTempo.cpp
        src/core/AudioConfig.cpp # init() 内部调 clampPrecision/needsResample
    )
    target_include_directories(wp-tempo-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_options(wp-tempo-tests PRIVATE /utf-8)
    # FFmpeg 头在 MSVC C++ 下需要显式开 C 常量宏（与 player-app:146 同口径）；
    # wp-packet-tests 未触发是因为其头链未包含做此断言的 common.h 路径
    target_compile_definitions(wp-tempo-tests PRIVATE __STDC_CONSTANT_MACROS __STDC_LIMIT_MACROS)
    target_link_libraries(wp-tempo-tests PRIVATE ffmpeg::ffmpeg)

    # ---------- wp-clip-tests：ClipExporter 流拷贝导出单测（R95 / O-10）—— 仅 FFmpeg ----------
    # 覆盖：区间非法 / 输入不存在 / 真实 t3.mp4 导出（0→2s 与带 seek 的 1→2s）/ 入点越界
    # 报错且不留残缺输出文件（旧实现 seek 失败会从文件头拷并提示"已导出"）。
    add_executable(wp-clip-tests EXCLUDE_FROM_ALL
        tests/test_clip_export.cpp
        src/core/ClipExporter.cpp
    )
    target_include_directories(wp-clip-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_options(wp-clip-tests PRIVATE /utf-8)
    target_compile_definitions(wp-clip-tests PRIVATE
        __STDC_CONSTANT_MACROS __STDC_LIMIT_MACROS
        WP_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(wp-clip-tests PRIVATE ffmpeg::ffmpeg)
endif()

# ---------- wp-srt-tests：SRT 解析单测（R3）——零依赖，无需 SDL2/FFmpeg/Qt ----------
add_executable(wp-srt-tests EXCLUDE_FROM_ALL
    tests/test_srt.cpp
    src/core/SrtParser.cpp
)
target_include_directories(wp-srt-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_options(wp-srt-tests PRIVATE /utf-8)

# ---------- wp-ass-tests：ASS 时间码与位图合成单测（R25）——零依赖，无需 libass/Qt/FFmpeg ----------
# 被测的是 AssCompose 的纯逻辑。libass 本体是外部二进制，它的正确性由 docs 里的
# 实测探针（scripts/ass-probe.py）负责，不进本单测。
add_executable(wp-ass-tests EXCLUDE_FROM_ALL
    tests/test_ass.cpp
    src/core/AssCompose.cpp
)
target_include_directories(wp-ass-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_options(wp-ass-tests PRIVATE /utf-8)

# ---------- wp-danmaku-tests：弹幕屏蔽词与模式分类单测（R26）——零依赖 ----------
add_executable(wp-danmaku-tests EXCLUDE_FROM_ALL
    tests/test_danmaku.cpp
    src/core/DanmakuFilter.cpp
)
target_include_directories(wp-danmaku-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_options(wp-danmaku-tests PRIVATE /utf-8)

# ---------- wp-color-tests：HDR 传递函数与 yuv.frag 源码守卫（R91）——零依赖 ----------
# 由来：第八轮 review 的 2 个 P0（PQ 全白 / HLG 发灰）在仓库里活了二十轮——CI 无 GPU、无 HDR
# 素材，shader 数学没有任何自动化覆盖。本套件用 ST 2084 / ARIB STD-B67 的公开锚点
# 验证参考实现，并直读 app/shaders/yuv.frag（剥注释后）校验公式与常量：公式一旦被
# 改回 c3*(c1-p) 或一次函数分段，不需要 GPU 也会立刻变红。
add_executable(wp-color-tests EXCLUDE_FROM_ALL
    tests/test_color_transfer.cpp
)
target_compile_options(wp-color-tests PRIVATE /utf-8)
target_compile_definitions(wp-color-tests PRIVATE WP_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

# ---------- wp-process-tests：wp::watchProcess 看门狗单测（R94 / O-07）—— 依赖 Qt6::Core ----------
# 真起 QProcess 验证「回调恰好一次」：正常退出 / 程序不存在(FailedToStart) / 非零退出。
# FailedToStart 只发 errorOccurred 不发 finished 是 QProcess 的既有行为，只有真起子进程
# 才能验；运行时需 Qt6Core.dll 在 PATH（与 player-app 同在 build\Release，已随包部署）。
if(TARGET Qt6::Core)
    add_executable(wp-process-tests EXCLUDE_FROM_ALL
        tests/test_process_watch.cpp
    )
    target_include_directories(wp-process-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_options(wp-process-tests PRIVATE /utf-8)
    target_link_libraries(wp-process-tests PRIVATE Qt6::Core)
endif()

# ---------- wp-bridge-tests：桥接层纯逻辑单测（R95 / O-02 + O-03）—— 依赖 Qt6::Core ----------
# 覆盖：HotkeyRules 冲突检测（其他 action 默认键位 / 用户改键 / 固定快捷键 / 自身允许）+
# JsonFile 原子写 + R96 MediaLibrary 临时目录损坏恢复。纯 QtCore，不需窗口/设备。
if(TARGET Qt6::Core)
    add_executable(wp-bridge-tests EXCLUDE_FROM_ALL
        tests/test_bridge.cpp
        src/bridge/MediaLibrary.cpp
    )
    set_target_properties(wp-bridge-tests PROPERTIES AUTOMOC ON)
    target_include_directories(wp-bridge-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_options(wp-bridge-tests PRIVATE /utf-8)
    target_link_libraries(wp-bridge-tests PRIVATE Qt6::Core)
endif()
