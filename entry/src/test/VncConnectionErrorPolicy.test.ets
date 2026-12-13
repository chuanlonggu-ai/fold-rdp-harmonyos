import { describe, it, expect } from '@ohos/hypium';
import { diagnoseVncConnectionError } from '../main/ets/services/VncConnectionErrorPolicy';

export default function vncConnectionErrorPolicyTest(): void {
  describe('VncConnectionErrorPolicy', (): void => {
    it('keeps_each_vpn_failure_stage_visible_in_native_messages', 0, (): void => {
      const stages: string[] = ['INVENTORY','NOT-VISIBLE','BEARER','PROPERTIES','ROUTE','INTERFACE',
        'BIND','DNS','CONNECT','SOURCE','RECHECK'];
      let titles: string[] = [];
      for (const stage of stages) {
        const code = 'E-VNC-VPN-' + stage;
        const diagnosis = diagnoseVncConnectionError('VNC 会话已结束 [' + code + ']');
        expect(diagnosis.code).assertEqual(code);
        expect(titles.indexOf(diagnosis.title)).assertEqual(-1);
        titles.push(diagnosis.title);
      }
      expect(diagnoseVncConnectionError('E-VNC-FRAME-INCOMPLETE').title).assertEqual('画面传输中断');
    });

    it('guides_mesh_failures_through_network_address_and_optional_device_consent', 0, (): void => {
      const diagnosis = diagnoseVncConnectionError('E-VNC-MESH-REQUIRED');
      expect(diagnosis.code).assertEqual('E-VNC-MESH-REQUIRED');
      expect(diagnosis.detail.indexOf('网络已连接') >= 0).assertTrue();
      expect(diagnosis.detail.indexOf('组网地址') >= 0).assertTrue();
      expect(diagnosis.detail.indexOf('若详情显示') >= 0).assertTrue();
    });

    it('diagnoses_mac_plain_vnc_password_rejection', 0, (): void => {
      const diagnosis = diagnoseVncConnectionError('VNC security authentication failed');
      expect(diagnosis.code).assertEqual('E-VNC-AUTH-PASSWORD');
      expect(diagnosis.detail.indexOf('VNC viewers may control screen with password') >= 0).assertTrue();
    });

    it('diagnoses_tls_plain_rfb_mismatch', 0, (): void => {
      const diagnosis = diagnoseVncConnectionError('error:0A00010B:SSL routines::wrong version number');
      expect(diagnosis.code).assertEqual('E-VNC-TLS-VERSION');
    });

    it('reports_the_server_dimensions_and_preserves_legacy_size_diagnosis', 0, (): void => {
      const diagnosis = diagnoseVncConnectionError('VNC desktop size is outside the safe limit (8960 x 2270)');
      expect(diagnosis.code).assertEqual('E-VNC-DESKTOP-SIZE');
      expect(diagnosis.detail.indexOf('8960 × 2270') >= 0).assertTrue();
      expect(diagnoseVncConnectionError('VNC DesktopSize exceeds the safe limit').code)
        .assertEqual('E-VNC-DESKTOP-SIZE');
    });

    it('keeps_unknown_native_detail_without_cross_protocol_mapping', 0, (): void => {
      const diagnosis = diagnoseVncConnectionError('socket operation timed out');
      expect(diagnosis.code).assertEqual('E-VNC-CONNECTION');
      expect(diagnosis.detail).assertEqual('socket operation timed out');
    });
  });
}
