# VNC 可见输入验收

使用独立的鸿蒙 PC 模拟器和本机生成的测试桌面。模拟器连接签名 APP 内的 HAP 所在版本，测试色块只在模拟服务器实际收到按下事件后变色。记录每次有效 RFB 按下、窗口可见颜色与时间，近处、远处和斜对角分别检查。

- `window_observer.swift` 用 ScreenCaptureKit 观察单一模拟器窗口。它输出测试色块颜色及 8 位远端帧号变化。窗口采样上限为 60 Hz。编译可用 `swiftc -parse-as-library -O window_observer.swift -o window-observer`。
- `guest_mouse.c` 用鸿蒙 SDK 交叉编译成 aarch64 测试工具。参数为虚拟网关校时端口、模拟器内鼠标 X 和 Y。网关仅对单字节请求返回宿主墙钟纳秒的大端 64 位值。每次使用 16 次往返中最短的一次求出时钟偏移区间，拒绝宽于 5 ms 的样本。
- 默认测量利用系统输入工具输出的顺序。MOVE 标签恰好填满管道，工具在构造 DOWN 前必须先写出并刷新 DOWN 标签。测试端在开始排空管道前打点，核对完整标签顺序，再与真实远端变色对应。由此计入实际派发的等待和显示端开销。可选 `legacy` 参数保留原输入序列，并给出开始移动前的独立保守边界。[输入工具实现](https://github.com/openharmony/multimodalinput_input/blob/master/tools/inject_event/src/input_manager_command.cpp)
- `../vnc_visible_stall.py` 继续提供 HDC 命令派发到 JPEG 回读的原有指标；用 `--timed-injector` 和 `--calibration-port` 可为同一次点击附上模拟器端界限，`--press-gate` 使用上述阻塞点。
- 用 `python3 ../vnc_click_receipts.py observations.json --count 36 --limit-ms 200` 核对真实变色、服务端回执、数量和最长延迟。传入完整的逐次数据；未观察到的点击和超限分别计入验收结果。

Mac 组件的等条件限速可用 `../vnc_packaged_host_shaper.py`，它在回环内验证到打包程序的 TLS，保持 VNC 密码验证。在每个完整 RFB 更新上附加 32 ms 并按 18 Mbit/s 限速。双路径试验复用 BackToPC 的 `scripts/mesh-dial/routebench`。

### 普通 VNC 直连

普通连接直接使用 RFB 测试桌面。用同一模拟器、同一签名包安装入口及相同色深，分别在以下两个位置加入等待。记录每组等待的位置和完整逐次结果，尤其是按下后远端发生在指针以外的变化。

- 复现 1.2.30 的 235.2 ms 场景时，给 `vnc_scroll_fixture.py` 指定 `--delay-ms 0 --mbps 0 --frame-counter`。在前面运行 `python3 direct_link.py --listen-port 18970 --target-port 18971`。夹具监听 18971。32 ms 传播时间和 18 Mbit/s 限速只作用于下行字节，鼠标上行与下行独立。测试桌面和限速器均只监听回环。
- 串行服务端压力测试直接给夹具指定 `--delay-ms 32 --mbps 18 --frame-counter`。服务端发送上一个响应期间无法读取鼠标，在此模式下不用下行限速器。对照结果须保留两个场景各自的超限及缺失回显。
- 同时保留服务端收到按下的时间与窗口观察器的颜色、远端帧号和 `CAPTURE_CALLBACK`。遇到缺失回显，记录模拟器自身截图里的颜色和帧号，再停止会话。补拍截图可定位是哪个观察点停住，无法补作该次 200 ms 的回执。
- 分段呈现的客户端同时校验 `COLOR` 和 `WHOLE_COLOR`。前者沿用原采样位置，后者要求标记内三行三列共九个位置全部呈现同一远端颜色。连续测试中，宿主鼠标与模拟器内经时钟校准的按下各自计算最慢值、超限次数和缺失数。
