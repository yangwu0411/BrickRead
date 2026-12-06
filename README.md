# BrickRead · 砖心阅读

给 TrimUI 掌机用的电子书阅读器。V1.0 提供 **TrimUI Brick / Brick Pro** 和 **Smart Pro S** 两份安装包，已分别在 Brick Pro 和 Smart Pro S 上实机试装。书架支持封面、自建分类、收藏、最近阅读和随机选书。

[下载 BrickRead V1](https://github.com/yangwu0411/BrickRead/releases) · [English](#english)

![BrickRead 在 Brick Pro 上的实机演示：书架、自动滚动、旋转和随机阅读](resources/brickread-demo.gif)

## 安装和加书

1. 在 Releases 选择对应机型的 ZIP。Brick / Brick Pro 下载 `BrickRead-V1.0-Brick-BrickPro.zip`，Smart Pro S 下载 `BrickRead-V1.0-SmartProS.zip`。
2. 解压后，把整个 `BrickRead` 文件夹复制到存储卡的 `Apps` 目录，确保启动脚本位于 `Apps/BrickRead/launch.sh`。
3. 安全弹出存储卡，在掌机应用列表打开 **BrickRead V1**。进入「全部书籍」即可看到随包附带的中英文 EPUB 使用指南。
4. 将自己的书放进 `Apps/BrickRead/Books`。可以在这里新建子文件夹，作为书架分类。

支持 **EPUB、TXT、MD 和 MARKDOWN**。EPUB 可以带图片、封面和章节目录。Markdown 以纯文本打开。中文 TXT 如果乱码，可以另存为 UTF-8 再导入。

## 常用操作

| 按键 | 书架 | 阅读正文 |
| --- | --- | --- |
| 方向键 | 选书 | 上下逐行滚动，左右翻页 |
| A / B | 打开 / 返回 | 显隐状态栏 / 合上书 |
| L1 / R1 | 切换分类 | 上一页 / 下一页 |
| L2 / R2 |  | 向左 / 向右旋转屏幕 |
| MENU | 阅读设置 | 阅读设置 |
| SELECT | 所选项目的操作菜单 | 打开目录 |
| X | 随机打开一本书 |  |
| START |  | 开关自动滚动 |

换卡或重装前，可以备份 `Books` 和 `ReadingData`。阅读进度、最近阅读、收藏与设置保存在 `ReadingData`。

## English

BrickRead is an ebook reader for TrimUI handhelds. V1.0 has separate packages for **TrimUI Brick / Brick Pro** and **Smart Pro S**, tested on a Brick Pro and a Smart Pro S respectively. It supports EPUB, TXT, MD, and MARKDOWN. The bookshelf offers covers, custom categories, Favorites, Recent Reading, and random selection.

1. Download the ZIP for your model from [Releases](https://github.com/yangwu0411/BrickRead/releases). Choose `BrickRead-V1.0-Brick-BrickPro.zip` for Brick / Brick Pro or `BrickRead-V1.0-SmartProS.zip` for Smart Pro S.
2. Extract it and copy the entire `BrickRead` folder into `Apps` on your SD card. The launcher script should be at `Apps/BrickRead/launch.sh`.
3. Safely eject the card and launch **BrickRead V1**. Chinese and English EPUB guides are included in All Books.
4. Put your books in `Apps/BrickRead/Books`. Subfolders become bookshelf categories.

On the bookshelf, use the D-pad to select a book, **A** to open it, **B** to go back, and **L1 / R1** to switch categories. **SELECT** opens book actions, and **X** picks a random book.

While reading, press **MENU** for settings, **START** to toggle auto-scroll, **SELECT** for the chapter list, **A** to toggle the status bar, and **L2 / R2** to rotate. Left and right or **L1 / R1** turn pages. **B** closes the book. Back up `Books` and `ReadingData` before changing cards.

## 源码与许可 / Source and License

原项目 [Pixel Reader](https://github.com/ealang/pixel-reader) 由 Eric Lang（ealang）开发，Brick 版本由 **Yang WU（yangwu0411）**改进。详见 [署名](CREDITS.md)、[GPL 许可证](LICENSE) 和 [构建说明](BUILDING.md)。

Based on [Pixel Reader](https://github.com/ealang/pixel-reader) by Eric Lang (ealang), adapted for Brick by **Yang WU (yangwu0411)**. See [credits](CREDITS.md), the [GPL license](LICENSE), and the [build notes](BUILDING.md).
