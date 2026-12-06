# 构建和验证状态

本目录是基于 Pixel Reader 公开源码的 Brick 开发版，仍在实机验证，不能直接当作完成的公开安装包。

源码在本机用 Zig 交叉编译为 AArch64 Linux、glibc 2.33；开发头文件来自 Debian 11 软件包，测试链接使用了本机掌机上已有的 SDL、SDL_ttf、SDL_image、libzip 和 libxml2。`Dockerfile` 是独立复现构建的草案，但尚未在 Docker 中验证。开发时请自行确认系统库的许可和目标设备兼容性。

V1 的 Brick / Brick Pro 安装配置和启动脚本位于 `packaging/brick/`。安装目录名为 `BrickRead`，书库和阅读数据分别位于 `Books/` 和 `ReadingData/`。启动脚本将画面设置为 1024 × 768，并启动 `gptokeyb` 映射按键。 Brick / Brick Pro 安装包使用固件提供的 SDL 兼容库（`/usr/trimui/lib/libSDL-1.2.so.0`），并附带 Debian 的 `libzip.so.4` 及其版权声明。正文按 START 切换自动阅读，MENU 打开阅读设置。

Smart Pro S（TG5050）的配置位于 `packaging/smart-pro-s/`，启动分辨率为 1280 × 720。Smart Pro S 安装包附带实机验证过的 SDL 1.2 兼容库，运行时配合固件上的 SDL2。固件自带的 SDL 1.2 在本机试装时出现花屏。

V1 候选使用 Zig 0.17.1 的 C++ 编译器构建。准备面向 AArch64 的 SDL、SDL_ttf、SDL_image、libzip 和 libxml2 的头文件与链接库后，可从仓库根目录运行以下命令。示例使用本地依赖目录，尚未验证能在全新环境中重新生成逐字节相同的发行二进制。

```sh
make build/reader \
  CXX='zig c++ -target aarch64-linux-gnu.2.33' \
  CXXFLAGS='-std=c++17 -O0' \
  INCLUDE="-Isrc -I${BRICK_SYSROOT}/usr/include -I${BRICK_SYSROOT}/usr/include/libxml2 -I${BRICK_SYSROOT}/usr/lib/aarch64-linux-gnu" \
  LDFLAGS="-Wl,-s -L${BRICK_LINK_LIBS} -lSDL -lSDL_ttf -lSDL_image -lzip -lxml2"
```

依赖头文件准备妥当后，使用 C++17 编译 `build/reader`。布局边界可单独检查：

```sh
c++ -std=c++17 -Wall -Wextra -Werror -Isrc brick-tests/layout_test.cpp -o /tmp/brick-layout-test
/tmp/brick-layout-test
```

`tools/make_spacing_fonts.py` 可从提供的 Unifont 15.0.01 TTF 生成四种宽行距选项，需要安装 fonttools。当前掌机上 `pix.ttf` 与官方 Unifont 15.0.01 文件的 SHA-256 一致。字体的来源、版权、双重许可及官方许可文本见 `licenses/unifont/`；脚本本身不包含或下载字体。

`third-party/gptokeyb/` 是按键映射工具的公开源码和 GPL v2 许可证，来源及提交号见该目录下的 `UPSTREAM_REVISION`。已从此源码交叉编译出测试程序，但其与发布版按键映射的实际兼容性还需要单独验证。

`sample-books/` 只包含为本项目原创的简体中文和英文测试样文。《白夜行》和《1984》仅可在用户自己的设备上测试，未经确认授权不要放入公开安装包。

此源码包不包含个人书籍、阅读历史、账号信息或掌机私有配置。请勿把构建缓存、临时测试日志或用户书库加入发布包。
