import { describe, expect, it } from '@ohos/hypium';
import {
  cloudSelectionAfterLocalCryptoTransition,
  cloudTableRowsAreDownloadCompatible,
  cloudTableRowsAreUploadSafe,
  vncSelectionAfterLocalCryptoTransition
} from '../main/ets/services/CloudSensitiveTransferPolicy';

function encrypted(value: string): boolean {
  return value.indexOf('enc-v3:') === 0;
}

export default function cloudSensitiveTransferPolicyTest(): void {
  describe('CloudSensitiveTransferPolicy', (): void => {
    it('blocks_sensitive_uploads_without_changing_legacy_downloads', 0,
      (): void => {
        expect(cloudTableRowsAreUploadSafe('rdpcredentials', [{
          'password': 'old-secret'
        }], false, encrypted)).assertFalse();
        expect(cloudTableRowsAreUploadSafe(
          'remotehosts', [], false, encrypted)).assertFalse();
        expect(cloudTableRowsAreUploadSafe(
          'cryptoparams', [], false, encrypted)).assertFalse();
        expect(cloudTableRowsAreUploadSafe(
          'usersettings', [], false, encrypted)).assertTrue();
      });

    it('requires_every_scalar_and_nested_secret_to_be_ciphertext', 0,
      (): void => {
        expect(cloudTableRowsAreUploadSafe('remotehosts', [{
          'id': 'host-1', 'passward': 'enc-v3:password'
        }], true, encrypted)).assertTrue();
        expect(cloudTableRowsAreUploadSafe('remotehosts', [{
          'id': 'host-1', 'passward': 'plaintext'
        }], true, encrypted)).assertFalse();
        expect(cloudTableRowsAreUploadSafe('rustdeskrelays', [{
          'id': 'relay-1', 'apipassword': 'enc-v3:api',
          'key': 'enc-v3:key',
          'accountsjson': '[{"id":"a","password":"enc-v3:account"}]'
        }], true, encrypted)).assertTrue();
        expect(cloudTableRowsAreUploadSafe('rustdeskrelays', [{
          'id': 'relay-1',
          'accountsjson': '[{"id":"a","password":"plaintext"}]'
        }], true, encrypted)).assertFalse();
      });

    it('accepts_legacy_plaintext_download_only_without_an_active_crypto_contract',
      0, (): void => {
        const rows: Array<Record<string, string>> = [{
          'id': 'credential-1', 'password': 'legacy-plaintext'
        }];
        expect(cloudTableRowsAreDownloadCompatible(
          'rdpcredentials', rows, false, encrypted)).assertTrue();
        expect(cloudTableRowsAreDownloadCompatible(
          'rdpcredentials', rows, true, encrypted)).assertFalse();
      });

    it('blocks_device_private_ssh_endpoints_but_keeps_global_ipv6_portable', 0,
      (): void => {
        const global: Array<Record<string, string>> = [{
          'id': 'ssh-global', 'protocol': 'ssh', 'host': '2001:db8::20'
        }];
        expect(cloudTableRowsAreUploadSafe(
          'remotehosts', global, true, encrypted)).assertTrue();
        expect(cloudTableRowsAreDownloadCompatible(
          'remotehosts', global, false, encrypted)).assertTrue();

        const scopedProxy: Array<Record<string, string>> = [{
          'id': 'ssh-scoped-proxy', 'protocol': 'ssh', 'host': '2001:db8::20',
          'proxyhost': 'fe80::30%wlan0'
        }];
        expect(cloudTableRowsAreUploadSafe(
          'remotehosts', scopedProxy, true, encrypted)).assertFalse();
        expect(cloudTableRowsAreDownloadCompatible(
          'remotehosts', scopedProxy, false, encrypted)).assertFalse();

        const scoped: Array<Record<string, string>> = [{
          'id': 'ssh-scoped', 'protocol': 'ssh', 'host': 'fe80::20%wlan0'
        }];
        expect(cloudTableRowsAreUploadSafe(
          'remotehosts', scoped, true, encrypted)).assertFalse();
        expect(cloudTableRowsAreDownloadCompatible(
          'remotehosts', scoped, false, encrypted)).assertFalse();

        const malformedScope: Array<Record<string, string>> = [{
          'id': 'ssh-numeric', 'protocol': 'ssh', 'host': 'fe80::20%12'
        }];
        expect(cloudTableRowsAreDownloadCompatible(
          'remotehosts', malformedScope, false, encrypted)).assertFalse();
        expect(cloudTableRowsAreUploadSafe('remotehosts', [{
          'id': 'rdp-legacy', 'protocol': 'rdp', 'host': 'fe80::20%wlan0'
        }], false, encrypted)).assertFalse();
      });

    it('pauses_remote_secret_paths_for_disable_and_all_vnc_for_reset',
      0, (): void => {
        const selected: string[] = [
          'usersettings', 'remotehosts', 'sshkeys', 'vncrecordv2',
          'moonlightrecordv1'
        ];
        expect(cloudSelectionAfterLocalCryptoTransition(
          selected, false).join(','))
          .assertEqual(
            'usersettings,vncrecordv2,moonlightrecordv1');
        expect(cloudSelectionAfterLocalCryptoTransition(
          selected, true).join(','))
          .assertEqual('usersettings,moonlightrecordv1');
        expect(vncSelectionAfterLocalCryptoTransition(
          ['hosts', 'secrets', 'trust'], false).join(','))
          .assertEqual('hosts,trust');
        expect(vncSelectionAfterLocalCryptoTransition(
          ['hosts', 'secrets'], true).length).assertEqual(0);
      });
  });
}
