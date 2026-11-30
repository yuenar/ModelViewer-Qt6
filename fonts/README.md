# Fonts 目录

预留给自定义字体文件的目录。当前目录内只有 macOS Finder 生成的 `.DS_Store`，没有 `.ttf` / `.otf` 文件，源码中也没有 `QFontDatabase` 加载逻辑；界面文字使用系统字体。

如需加入自定义字体，请同时：

1. 把字体文件放入本目录；
2. 在 `../src/CMakeLists.txt` 中通过 `qt_add_resources` 打包（桌面与 Android 视需要分别处理）；
3. 在 UI 初始化时用 `QFontDatabase::addApplicationFont()` 加载并设置家族名。
