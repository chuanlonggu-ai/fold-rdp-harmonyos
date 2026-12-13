# Mac VNC 转发

在目标 Mac 上前台运行的可选组件。它连接本机屏幕共享，让 Mac 校验原有 VNC 密码，无损重编码屏幕变化。客户端仍使用普通 VNC 主机卡片，同一张卡片可以走当前系统的组网路由。

1. 在 Mac「系统设置 → 通用 → 共享」中确认已启用屏幕共享。在其设置中为获准访问的 VNC 查看器配置密码。端口默认为 5900。
2. 在安装有 Python 3.9 或更新版本的 Mac 上解压整个文件夹，打开「启动 Mac VNC.command」，输入这台 Mac 在组网工具里显示的 IP。保持终端窗口打开。
3. 在折屏远程桌面中新建 VNC 主机，输入上一步的 IP，端口填 **5950**，开启 **TLS**。首次连接时逐位核对终端显示的 SHA-256 指纹，再输入原来的 VNC 密码。
4. 在 Mac 终端按 **Control-C** 可结束服务并断开会话。要撤销以后访问，可在 Mac 屏幕共享设置中收回权限或更换密码。

转发器一次接受一个会话。证书及私钥保存在当前用户的 `~/Library/Application Support/Fold VNC Host/`。更换证书后需重新在客户端核对指纹。所选端口须能经当前组网到达。Mac 只启用了 Apple 帐户认证时，需使用折屏客户端支持的 VNC 密码认证入口。屏幕内容、鼠标和键盘由 Mac 自带屏幕共享提供。

## 从源码构建

在本目录运行 `clang++ -std=c++17 -O3 -dynamiclib tiles.cpp -o libfoldtiles.dylib`，再执行 `python3 start.py`。要使用已有 TLS 证书，可运行 `python3 host.py --bind <本机组网IP> --cert <证书PEM> --key <私钥PEM>`。
