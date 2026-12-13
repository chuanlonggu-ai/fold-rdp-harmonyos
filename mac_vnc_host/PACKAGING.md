# 打包和核对

交付包中的启动器运行同目录的独立程序。程序使用 Python 的 asyncio、ssl、zlib 和 ctypes，编码器只依赖 macOS C++ 运行时。用 PyInstaller 的 onedir 模式打包可避免用户另装 Python。

1. 使用发布架构的 Python 与 PyInstaller，按 README 构建 `libfoldtiles.dylib`。本次构建架构为 arm64。
2. 运行 `pyinstaller --onedir --name FoldVNCHost --add-binary "libfoldtiles.dylib:." start.py`。如果 Python 发行版的 ssl 模块依赖随运行时提供的证书策略文件，应把原文件打包到 ssl 模块可读的位置。
3. 在本机新端口运行 `scripts/tests/verify_mac_vnc_package.py --host <打包后的可执行文件> --cert <测试证书> --key <测试私钥>`。测试使用临时认证桌面，比较 16 位、32 位、纯 ZRLE 和 CopyRect 四种情况下整屏像素的哈希。
4. 核对二进制架构和签名，保留程序源码及运行时许可。正式向公众分发的 macOS 软件应使用对应发布身份办理签名、公证，再测试从下载入口打开。
