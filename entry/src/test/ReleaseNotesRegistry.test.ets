import { describe, it, expect } from '@ohos/hypium';
import {
  CURRENT_RELEASE_VERSION,
  currentReleasePageCount,
  pagesForReleasedVersion,
  ReleaseNotePage
} from '../main/ets/services/ReleaseNotesRegistry';

function containsPage(pages: ReleaseNotePage[], id: string): boolean {
  return pages.some((page: ReleaseNotePage): boolean => page.id === id);
}

export default function releaseNotesRegistryTest(): void {
  describe('ReleaseNotesRegistry', (): void => {
    it('lists_the_current_fold_release_notes', 0, (): void => {
      expect(CURRENT_RELEASE_VERSION).assertEqual('1.2.31');
      const pages: ReleaseNotePage[] = pagesForReleasedVersion(CURRENT_RELEASE_VERSION);
      expect(pages.length).assertEqual(1);
      expect(currentReleasePageCount()).assertEqual(1);
      expect(pages[0].id).assertEqual('vnc-direct-input');
      expect(pagesForReleasedVersion('1.2.30')[0].id).assertEqual('vnc-lossless-relay');
      expect(pagesForReleasedVersion('1.2.29')[0].id).assertEqual('vnc-pointer-refresh');
      expect(pagesForReleasedVersion('1.2.28')[0].id).assertEqual('system-mesh-routing');
      expect(pagesForReleasedVersion('1.2.27')[0].id).assertEqual('desktop-stall-recovery');
      expect(pagesForReleasedVersion('1.2.26')[0].id).assertEqual('remote-session-continuity');
      expect(pagesForReleasedVersion('1.2.25')[0].id).assertEqual('vault-save');
      expect(pagesForReleasedVersion('1.2.24')[0].id).assertEqual('vnc-pointer-scroll');
      expect(pagesForReleasedVersion('1.2.23')[0].id).assertEqual('vnc-scroll-content');
      expect(pagesForReleasedVersion('1.2.22')[0].id).assertEqual('vnc-decode-display');
      expect(pagesForReleasedVersion('1.2.21')[0].id).assertEqual('vnc-region-updates');
      expect(pagesForReleasedVersion('1.2.20')[0].id).assertEqual('vnc-clear-motion');
      expect(pagesForReleasedVersion('1.2.19')[0].id).assertEqual('vnc-scroll-copy');
      expect(pagesForReleasedVersion('1.2.18')[0].id).assertEqual('vnc-native-scroll');
      expect(pagesForReleasedVersion('1.2.17')[0].id).assertEqual('vnc-system-vpn');
      expect(pagesForReleasedVersion('1.2.16')[0].id).assertEqual('vnc-mesh-dial-receipt');
      expect(pagesForReleasedVersion('1.2.15')[0].id).assertEqual('vnc-single-display');
      expect(pagesForReleasedVersion('1.2.14')[0].id).assertEqual('vnc-unlock-monitor');
      expect(pagesForReleasedVersion('1.2.10')[0].id).assertEqual('rdp-connect-confirmation');
      expect(pagesForReleasedVersion('1.2.9')[0].id).assertEqual('verified-remote-transport');
      expect(pagesForReleasedVersion('1.2.8')[0].id).assertEqual('session-diagnostics-quality');
      expect(pagesForReleasedVersion('1.2.7')[0].id).assertEqual('vnc-primary-monitor');
      expect(pagesForReleasedVersion('1.2.6')[0].id).assertEqual('vnc-monitor-layout');
      expect(pagesForReleasedVersion('1.2.5')[0].id).assertEqual('vnc-monitor-windows');
      expect(pagesForReleasedVersion('1.2.4')[0].id).assertEqual('fold-connect-time');
      expect(pagesForReleasedVersion('1.2.1')[0].id).assertEqual('release-open-source');
      pages.forEach((page: ReleaseNotePage): void => { expect((page.tag ?? '').length > 0).assertTrue(); });
    });

    it('keeps_the_shipped_1_2_0_notes_as_history', 0, (): void => {
      const pages: ReleaseNotePage[] = pagesForReleasedVersion('1.2.0');
      expect(pages.length).assertEqual(6);
      expect(pages[0].id).assertEqual('release-new-look');
      expect(pages[pages.length - 1].id).assertEqual('release-1-1-6-summary');
      pages.forEach((page: ReleaseNotePage): void => { expect((page.tag ?? '').length > 0).assertTrue(); });
    });

    it('keeps_the_1_1_6_changes', 0, (): void => {
      const pages: ReleaseNotePage[] = pagesForReleasedVersion('1.1.6');
      expect(pages.length).assertEqual(13);
      expect(containsPage(pages, 'release-portrait-sidebar')).assertTrue();
      expect(containsPage(pages, 'release-tap-keyboard')).assertTrue();
      expect(containsPage(pages, 'release-rdp-cert-preflight')).assertTrue();
      expect(containsPage(pages, 'release-rdp-file-transfer')).assertTrue();
      expect(containsPage(pages, 'release-vnc-monitors')).assertTrue();
      pages.forEach((page: ReleaseNotePage): void => { expect((page.tag ?? '').length > 0).assertTrue(); });
    });

    it('keeps_the_1_1_5_1_release_in_exactly_thirteen_pages', 0, (): void => {
      const pages: ReleaseNotePage[] = pagesForReleasedVersion('1.1.5.1');
      expect(pages.length).assertEqual(13);
      expect(pages.length <= 14).assertTrue();
      expect(pages[0].id).assertEqual('release-flip-fallback-diagnostics');
      expect(containsPage(pages, 'release-flip-fallback-diagnostics')).assertTrue();
      expect(containsPage(pages, 'release-rdp-ephemeral-auth')).assertTrue();
      expect(containsPage(pages, 'release-rdp-pointer-mapping')).assertTrue();
      expect(containsPage(pages, 'release-rustdesk-toolbar')).assertTrue();
      expect(containsPage(pages, 'release-rustdesk-codec-telemetry')).assertTrue();
      expect(containsPage(pages, 'release-rdp-resolution-scaling')).assertTrue();
      expect(containsPage(pages, 'release-dock-input-fence')).assertTrue();
      expect(containsPage(pages, 'release-ssh-common-commands')).assertTrue();
      expect(containsPage(pages, 'release-protected-exit')).assertTrue();
      expect(containsPage(pages, 'release-rustdesk-clipboard')).assertTrue();
      expect(containsPage(pages, 'release-host-list-safe-area')).assertTrue();
      expect(containsPage(pages, 'release-harmony-shortcut-capture')).assertTrue();
      expect(containsPage(pages, 'release-1-1-5')).assertFalse();
      expect(containsPage(pages, 'release-1-1-4')).assertFalse();
      expect(containsPage(pages, 'welcome-1-1-4')).assertFalse();
      expect(containsPage(pages, 'release-1-1-3')).assertFalse();
      expect(containsPage(pages, 'welcome-1-1-3')).assertFalse();
      expect(pages[pages.length - 1].id).assertEqual('welcome-1-1-5-1');
      expect(pages[pages.length - 1].title).assertEqual('更新完成，等待实机验收');
      let currentVersionPages: number = 0;
      pages.forEach((page: ReleaseNotePage): void => {
        const content: string = page.title + page.desc;
        if (content.indexOf('1.1.5.1') >= 0) { currentVersionPages += 1; }
      });
      expect(currentVersionPages).assertEqual(0);
    });

    it('keeps_the_1_1_5_pages_available_only_for_their_version', 0, (): void => {
      const pages: ReleaseNotePage[] = pagesForReleasedVersion('1.1.5');
      expect(pages.length).assertEqual(14);
      expect(pages[0].id).assertEqual('release-1-1-5');
      expect(containsPage(pages, 'release-secret-visibility')).assertTrue();
      expect(containsPage(pages, 'release-rustdesk-desktop-flip')).assertTrue();
      expect(containsPage(pages, 'release-rdp-adaptive-display')).assertTrue();
      expect(containsPage(pages, 'release-1-1-5-1')).assertFalse();
      expect(pages[pages.length - 1].id).assertEqual('welcome-1-1-5');
    });

    it('keeps_the_1_1_4_pages_available_only_for_their_version', 0, (): void => {
      const pages: ReleaseNotePage[] = pagesForReleasedVersion('1.1.4');
      expect(pages.length).assertEqual(10);
      expect(pages[0].id).assertEqual('release-1-1-4');
      expect(containsPage(pages, 'release-secret-visibility')).assertTrue();
      expect(containsPage(pages, 'release-rustdesk-desktop-flip')).assertTrue();
      expect(containsPage(pages, 'release-network-diagnostics')).assertFalse();
      expect(pages[pages.length - 1].id).assertEqual('welcome-1-1-4');
    });

    it('keeps_the_1_1_3_pages_available_only_for_their_version', 0, (): void => {
      const pages: ReleaseNotePage[] = pagesForReleasedVersion('1.1.3');
      expect(pages.length).assertEqual(12);
      expect(pages[0].id).assertEqual('release-1-1-3');
      expect(containsPage(pages, 'release-moonlight-workflow')).assertTrue();
      expect(containsPage(pages, 'release-ssh-workspace')).assertTrue();
      expect(containsPage(pages, 'release-guidance')).assertTrue();
      expect(pages[pages.length - 1].id).assertEqual('welcome-1-1-3');
    });

    it('does_not_advertise_unverified_or_removed_features', 0, (): void => {
      const pages: ReleaseNotePage[] = pagesForReleasedVersion('1.1.5.1');
      pages.forEach((page: ReleaseNotePage): void => {
        const content = page.title + page.desc;
        expect(content.indexOf('收藏')).assertEqual(-1);
        expect(content.indexOf('最近使用')).assertEqual(-1);
        expect(content.indexOf('排序')).assertEqual(-1);
        expect(content.indexOf('AUTO/P2P 已可用')).assertEqual(-1);
      });
    });

    it('returns_no_pages_for_unreleased_versions', 0, (): void => {
      expect(pagesForReleasedVersion('1.0.8').length).assertEqual(0);
      expect(pagesForReleasedVersion('1.1.1').length).assertEqual(0);
    });
  });
}
