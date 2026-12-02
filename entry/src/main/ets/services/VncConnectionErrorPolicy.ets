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
  if (message.indexOf('E-VNC-MESH-REQUIRED') >= 0) {
    return { title: 'VNC 需要已验证的BackToPC连接', detail: '请在BackToPC中连接并授权这台目标电脑后重试，也可使用目标主机提供的 TLS。',
      code: 'E-VNC-MESH-REQUIRED' };
  }
  if (message.indexOf('E-VNC-MESH-GATEWAY') >= 0) {
    return { title: 'VNC 网关无法验证目标桌面', detail: '请通过BackToPC直连目标电脑，或直接连接提供 TLS 的 VNC 主机。',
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
      detail: '目标端口返回的是明文 RFB。Mac 屏幕共享测试请关闭主机 TLS，通过BackToPC直连已授权的 Mac；只有目标端确实提供 TLS 时才开启 TLS。',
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
