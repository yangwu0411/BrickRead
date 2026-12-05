# 构建和验证状态

本目录是基于 Pixel Reader 公开源码的 Brick 开发版，仍在实机验证，不能直接当作完成的公开安装包。

源码在本机用 Zig 交叉编译为 AArch64 Linux、glibc 2.33；开发头文件来自 Debian 11 软件包，测试链接使用了本机掌机上已有的 SDL、SDL_ttf、SDL_image、libzip 和 libxml2。`Dockerfile` 是独立复现构建的草案，但尚未在 Docker 中验证。开发时请自行确认系统库的许可和目标设备兼容性。

字号上限为 40；正文支持五秒一行的连续滚动，手动按键会停止自动滚动；进度栏使用独立 18 号字体。在用户当前设备的任天堂式按键标识下，Y 开关自动阅读，X 打开阅读器内部菜单。以上功能已编译，源码测试版已由用户在当前 Brick 上确认正常打开和滚动，但尚需完整检查各选项以及其他设备和固件。

依赖头文件准备妥当后，使用 C++17 编译 `build/reader`。布局边界可单独检查：

```sh
c++ -std=c++17 -Wall -Wextra -Werror -Isrc brick-tests/layout_test.cpp -o /tmp/brick-layout-test
/tmp/brick-layout-test
```

`tools/make_spacing_fonts.py` 可从提供的 Unifont 15.0.01 TTF 生成四种宽行距选项，需要安装 fonttools。当前掌机上 `pix.ttf` 与官方 Unifont 15.0.01 文件的 SHA-256 一致。字体的来源、版权、双重许可及官方许可文本见 `licenses/unifont/`；脚本本身不包含或下载字体。

`third-party/gptokeyb/` 是按键映射工具的公开源码和 GPL v2 许可证，来源及提交号见该目录下的 `UPSTREAM_REVISION`。已从此源码交叉编译出测试程序，但其与发布版按键映射的实际兼容性还需要单独验证。

`sample-books/` 只包含为本项目原创的简体中文和英文测试样文。《白夜行》和《1984》仅可在用户自己的设备上测试，未经确认授权不要放入公开安装包。

此源码包不包含个人书籍、阅读历史、账号信息或掌机私有配置。请勿把构建缓存、临时测试日志或用户书库加入发布包。
