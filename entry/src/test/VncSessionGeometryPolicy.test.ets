import { describe, it, expect } from '@ohos/hypium';
import {
  observedVncFrameGeometry,
  shouldAdoptVncFrameGeometry
} from '../main/ets/services/VncSessionGeometryPolicy';

import { parseScreenSettings, monitorRects, serializeMonitorRects, suggestedMonitorLayout }
  from '../main/ets/services/VncMonitorWorkspacePolicy';

export default function vncSessionGeometryPolicyTest(): void {
  describe('VncSessionGeometryPolicy', (): void => {
    it('matches both observed Mac layouts and the right screen origin', 0, (): void => {
      for (const width of [8448,8960]) {
        const screens = monitorRects(suggestedMonitorLayout(width,2270),width,2270);
        expect(screens.length).assertEqual(3);
        expect(screens[0].w).assertEqual(width-6400);
        expect(screens[0].h).assertEqual((width-6400)*9/16);
        expect(screens[2].y).assertEqual(110);
        expect(screens[2].x).assertEqual(width-3840);
        expect(monitorRects('0,0,' + width + ',2270',width,2270).length).assertEqual(0);
      }
      expect(suggestedMonitorLayout(8000,2160)).assertEqual('');
    });

    it('calibrates unknown geometries without overlapping regions', 0, (): void => {
      const layout = '0,0,1920,1080;1920,100,1920,1080';
      const screens = monitorRects(layout,3840,1180);
      expect(screens.length).assertEqual(2);
      expect(serializeMonitorRects(screens)).assertEqual(layout);
      expect(monitorRects(layout,3840,1080).length).assertEqual(0);
      expect(monitorRects('0,0,1920,1080;1800,0,1920,1080',3840,1080).length).assertEqual(0);
      expect(parseScreenSettings('1280','720','125')?.scale).assertEqual(125);
      expect(parseScreenSettings('1280','','125')).assertNull();
      expect(parseScreenSettings('8192','8192','')).assertNull();
      expect(parseScreenSettings('','','')?.width).assertEqual(0);
    });

    it('adopts the first accepted mac framebuffer geometry', 0, (): void => {
      expect(shouldAdoptVncFrameGeometry(
        1920, 1080, true, 1, 2940, 1912)).assertTrue();
      const geometry = observedVncFrameGeometry(true, 1, 2940, 1912);
      expect(geometry === null).assertFalse();
      if (geometry !== null) {
        expect(geometry.width).assertEqual(2940);
        expect(geometry.height).assertEqual(1912);
      }
    });

    it('rejects placeholders before an accepted frame', 0, (): void => {
      expect(shouldAdoptVncFrameGeometry(
        1920, 1080, true, 0, 2940, 1912)).assertFalse();
      expect(shouldAdoptVncFrameGeometry(
        1920, 1080, false, 8, 2940, 1912)).assertFalse();
    });

    it('does not reset input when the geometry is unchanged or invalid', 0, (): void => {
      expect(shouldAdoptVncFrameGeometry(
        2940, 1912, true, 8, 2940, 1912)).assertFalse();
      expect(observedVncFrameGeometry(true, 8, 0, 1912) === null).assertTrue();
    });
  });
}
