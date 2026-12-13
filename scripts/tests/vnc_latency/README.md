# VNC 可见输入验收

使用独立的鸿蒙 PC 模拟器和本机生成的测试桌面。模拟器连接签名 APP 内的 HAP 所在版本，测试色块只在模拟服务器实际收到按下事件后变色。记录每次有效 RFB 按下、窗口可见颜色与时间，近处、远处和斜对角分别检查。

- `window_observer.swift` 用 ScreenCaptureKit 观察单一模拟器窗口。它输出测试色块颜色及 8 位远端帧号变化。窗口采样上限为 60 Hz。编译可用 `swiftc -parse-as-library -O window_observer.swift -o window-observer`。
- `guest_mouse.c` 用鸿蒙 SDK 交叉编译成 aarch64 测试工具。参数为虚拟网关校时端口、模拟器内鼠标 X 和 Y。网关仅对单字节请求返回宿主墙钟纳秒的大端 64 位值。每次使用 16 次往返中最短的一次求出时钟偏移区间，拒绝宽于 5 ms 的样本。
- 默认测量利用系统输入工具输出的顺序。MOVE 标签恰好填满管道，工具在构造 DOWN 前必须先写出并刷新 DOWN 标签。测试端在开始排空管道前打点，核对完整标签顺序，再与真实远端变色对应。由此计入实际派发的等待和显示端开销。可选 `legacy` 参数保留原输入序列，并给出开始移动前的独立保守边界。[输入工具实现](https://github.com/openharmony/multimodalinput_input/blob/master/tools/inject_event/src/input_manager_command.cpp)
- `../vnc_visible_stall.py` 继续提供 HDC 命令派发到 JPEG 回读的原有指标；用 `--timed-injector` 和 `--calibration-port` 可为同一次点击附上模拟器端界限，`--press-gate` 使用上述阻塞点。
- 用 `python3 ../vnc_click_receipts.py observations.json --count 36 --limit-ms 200` 核对真实变色、服务端回执、数量和最长延迟。传入完整的逐次数据；未观察到的点击和超限分别计入验收结果。

Mac 组件的等条件限速可用 `../vnc_packaged_host_shaper.py`，它在回环内验证到打包程序的 TLS，保持 VNC 密码验证。在每个完整 RFB 更新上附加 32 ms 并按 18 Mbit/s 限速。双路径试验复用 BackToPC 的 `scripts/mesh-dial/routebench`。
