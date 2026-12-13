/**
 * Stable, user-facing diagnosis for the VNC native handshake failures.
 *
 * The native layer keeps the wire error precise but intentionally does not
 * know about macOS setup instructions.  This policy turns the supported
 * failure markers into actionable guidance without exposing credentials or
 * changing the error paths of RDP, RustDesk or SSH.
 */
export interface VncConnectionErrorDiagnosis {
  title: string;
  detail: string;
  code: string;
}

export function diagnoseVncConnectionError(nativeMessage: string): VncConnectionErrorDiagnosis {
  const message: string = nativeMessage.trim();
  if (message.includes('E-VNC-FRAME-INCOMPLETE')) {
    return { title: '画面传输中断', detail: '一组画面数据未收齐。请从原主机重新连接以同步画面。', code: 'E-VNC-FRAME-INCOMPLETE' };
  }
  if (message.includes('E-VNC-VPN-INVENTORY')) {
    return { title: '无法读取系统的网络列表', detail: '检查应用的网络信息权限。', code: 'E-VNC-VPN-INVENTORY' };
  }
  if (message.includes('E-VNC-VPN-NOT-VISIBLE')) {
    return { title: '当前应用看不到系统 VPN', detail: '检查 VPN 是否已连接并允许此应用使用。', code: 'E-VNC-VPN-NOT-VISIBLE' };
  }
  if (message.includes('E-VNC-VPN-BEARER')) {
    return { title: '无法确认 VPN 网络类型', detail: '请检查系统隧道状态后重试。', code: 'E-VNC-VPN-BEARER' };
  }
  if (message.includes('E-VNC-VPN-PROPERTIES')) {
    return { title: '无法取得系统 VPN 的接口或路由信息', detail: '请在组网工具中核对系统隧道是否已配置。', code: 'E-VNC-VPN-PROPERTIES' };
  }
  if (message.includes('E-VNC-VPN-INTERFACE')) {
    return { title: '目标路由与 VPN 接口不一致', detail: '请检查组网工具发布的目标路由和接口。', code: 'E-VNC-VPN-INTERFACE' };
  }
  if (message.includes('E-VNC-VPN-BIND')) {
    return { title: '系统拒绝将 VNC 连接绑定到 VPN', detail: '请检查此应用的组网访问权限。', code: 'E-VNC-VPN-BIND' };
  }
  if (message.includes('E-VNC-VPN-SOURCE')) {
    return { title: '连接的源地址不属于目标 VPN', detail: '请检查系统隧道地址和目标路由。', code: 'E-VNC-VPN-SOURCE' };
  }
  if (message.includes('E-VNC-VPN-RECHECK')) {
    return { title: '连接期间系统 VPN 路由发生变化', detail: '请等待隧道稳定后重新连接。', code: 'E-VNC-VPN-RECHECK' };
  }
  if (message.includes('E-VNC-VPN-ROUTE')) {
    return { title: '系统 VPN 没有到这台电脑的组网路由', detail: '请连接组网工具，确认它允许远程桌面访问目标电脑的组网地址。', code: 'E-VNC-VPN-ROUTE' };
  }
  if (message.includes('E-VNC-VPN-DNS')) {
    return { title: '系统 VPN 无法解析主机名', detail: '检查组网 DNS，或填写目标电脑的组网 IP。', code: 'E-VNC-VPN-DNS' };
  }
  if (message.includes('E-VNC-VPN-CONNECT')) {
    return { title: '通过系统 VPN 连接 VNC 失败', detail: '核对组网访问权限、主机屏幕共享和 VNC 端口。', code: 'E-VNC-VPN-CONNECT' };
  }
  if (message.includes('E-VNC-MESH-service')) {
    return { title: '远程桌面服务未就绪', detail: '打开 BackToPC，确认组网已连接，并等待远程桌面服务就绪后重试。', code: 'E-VNC-MESH-service' };
  }
  if (message.includes('E-VNC-MESH-device')) {
    return { title: '无法验证目标设备', detail: '在 BackToPC 检查当前账号、目标设备的在线状态和组网地址。', code: 'E-VNC-MESH-device' };
  }
  if (message.includes('E-VNC-MESH-grant')) {
    return { title: '共享设备还未授权远程桌面', detail: '在 BackToPC 打开该设备详情，确认设备身份后点按“允许此设备用于远程桌面”。', code: 'E-VNC-MESH-grant' };
  }
  if (message.includes('E-VNC-MESH-timeout')) {
    return { title: '组网连接超时', detail: '检查目标设备和网络状态，然后重试。', code: 'E-VNC-MESH-timeout' };
  }
  if (message.includes('E-VNC-MESH-port')) {
    return { title: '目标服务端口未能连接', detail: '核对主机卡片保存的端口，并检查目标电脑的屏幕共享或 VNC 服务。', code: 'E-VNC-MESH-port' };
  }
  if (message.includes('E-VNC-RFB-GREETING')) {
    return { title: '目标端口未返回有效的 VNC 响应', detail: '检查 VNC 端口和 TLS 配置，然后重试。', code: 'E-VNC-RFB-GREETING' };
  }
  if (message.indexOf('E-VNC-MESH-REQUIRED') >= 0) {
    return { title: '未能通过 BackToPC 连接 VNC', detail: '确认 BackToPC 显示“网络已连接”，并使用目标设备详情中的组网地址。若详情显示“允许此设备用于远程桌面”，请点按授权。仍无法连接时，请核对目标电脑的 VNC 服务和端口。',
      code: 'E-VNC-MESH-REQUIRED' };
  }
  if (message.indexOf('E-VNC-MESH-GATEWAY') >= 0) {
    return { title: 'VNC 网关无法验证目标桌面', detail: '请通过加密组网直连目标电脑，或直接连接提供 TLS 的 VNC 主机。',
      code: 'E-VNC-MESH-GATEWAY' };
  }
  if (message.indexOf('VNC desktop size is outside the safe limit') >= 0 ||
    message.indexOf('VNC DesktopSize exceeds the safe limit') >= 0) {
    const size = /[(]([0-9]{1,5}) x ([0-9]{1,5})[)]/.exec(message);
    const dimensions = size ? `（${size[1]} × ${size[2]}）` : '';
    return {
      title: 'VNC 桌面尺寸不受支持',
      detail: `远端报告的桌面尺寸${dimensions}无法显示。请确认 Mac 屏幕已唤醒。多屏共享时，可暂时只保留一块显示器再连接。`,
      code: 'E-VNC-DESKTOP-SIZE'
    };
  }
  if (message.indexOf('SSL routines::wrong version number') >= 0) {
    return {
      title: 'VNC TLS 配置不匹配',
      detail: '目标端口返回的是明文 RFB。Mac 屏幕共享测试可在主机设置选择系统 VPN 或 BackToPC，使用 Mac 的组网地址连接；只有目标端确实提供 TLS 时才开启 TLS。',
      code: 'E-VNC-TLS-VERSION'
    };
  }
  if (message.indexOf('VNC security authentication failed') >= 0) {
    return {
      title: 'VNC 密码认证失败',
      detail: '服务器已返回 RFB 密码 challenge，但拒绝了当前密码。macOS 请在“系统设置 > 通用 > 共享 > 屏幕共享 > 信息”启用“VNC viewers may control screen with password”，并使用那里设置的独立 VNC 密码，不要使用 Mac 登录密码；传统 VNC 密码通常只取前 8 个 ASCII 字符。',
      code: 'E-VNC-AUTH-PASSWORD'
    };
  }
  if (message.indexOf('VNC password is required') >= 0) {
    return {
      title: 'VNC 未提供可用密码',
      detail: '服务器要求 VNC password。请在主机编辑页输入密码；编辑已有主机时，留空表示保留已保存密码，输入内容才会替换它。',
      code: 'E-VNC-AUTH-MISSING'
    };
  }
  return {
    title: 'VNC 连接失败',
    detail: message === '' ? 'VNC 服务器未返回可用诊断。' : message,
    code: 'E-VNC-CONNECTION'
  };
}
