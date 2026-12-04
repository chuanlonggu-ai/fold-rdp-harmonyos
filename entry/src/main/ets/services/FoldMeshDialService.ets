import commonEventManager from '@ohos.commonEventManager';
import { BusinessError } from '@kit.BasicServicesKit';
import rdpnapi from 'librdpnapi.so';

const PROVIDER: string = 'local.linkmesh.client';
const REQUEST: string = 'local.foldrdp.client.MESH_DIAL_V1';
const RESPONSE: string = 'local.linkmesh.client.MESH_DIAL_RESULT_V1';

/** One subscription per process. Only created on the first protected dial. */
export class FoldMeshDialService {
  private static installed: boolean = false;
  private static receipts: Map<string, number> = new Map<string, number>();

  private static received(id: string): void {
    const timer = FoldMeshDialService.receipts.get(id);
    if (timer !== undefined) {
      clearTimeout(timer);
      FoldMeshDialService.receipts.delete(id);
    }
  }

  private static subscription: Promise<commonEventManager.CommonEventSubscriber> | undefined = undefined;

  static install(): void {
    if (FoldMeshDialService.installed) { return; }
    try {
      FoldMeshDialService.installed = rdpnapi.installMeshDialPublisher(
        (id: string, host: string, port: number, timeoutMs: number): void => {
          FoldMeshDialService.publish(id, host, port, timeoutMs);
        });
    } catch (_error) {}
  }

  static probeVnc(host: string, port: number, systemVpn: boolean = false): Promise<string> {
    if (!systemVpn) { FoldMeshDialService.install(); }
    return rdpnapi.probeMeshVnc(host, port, systemVpn);
  }

  private static onResponse(data: commonEventManager.CommonEventData): void {
    // The OS enforces the publisherBundleName filter. A targeted event can omit
    // the optional display field even when the sender filter matched.
    if (!data || data.event !== RESPONSE || !data.parameters ||
      (data.bundleName && data.bundleName !== PROVIDER)) { return; }
    const requestId = data.parameters['requestId'] as string;
    if (typeof requestId !== 'string' || !/^[0-9a-f]{64}$/.test(requestId)) { return; }
    FoldMeshDialService.received(requestId);
    // This receipt only keeps the request alive. Native code releases the stream
    // only after both one-time proofs have been exchanged on the issued socket.
    if (data.parameters['pending'] === true) { return; }
    const localPort = data.parameters['port'] as number;
    const client = data.parameters['clientProof'] as string;
    const server = data.parameters['serverProof'] as string;
    if (!Number.isInteger(localPort) || localPort < 1 || localPort > 65535 ||
      typeof client !== 'string' || typeof server !== 'string' ||
      !/^[0-9a-f]{64}$/.test(client) || !/^[0-9a-f]{64}$/.test(server) || client === server) {
      const reason = data.parameters['reason'] as string;
      if (localPort === 0 && ['service','device','grant','timeout','port'].includes(reason)) {
        rdpnapi.completeMeshDial(requestId, 0, '', '', reason);
      } else {
        rdpnapi.completeMeshDial(requestId, 0, '', '');
      }
      return;
    }
    rdpnapi.completeMeshDial(requestId, localPort, client, server);
  }

  private static ensureSubscribed(): Promise<commonEventManager.CommonEventSubscriber> {
    if (FoldMeshDialService.subscription === undefined) {
      const subscriber = commonEventManager.createSubscriberSync({
        events: [RESPONSE], publisherBundleName: PROVIDER
      });
      FoldMeshDialService.subscription = commonEventManager.subscribeToEvent(
        subscriber, FoldMeshDialService.onResponse).then(() => subscriber).catch((): never => {
          FoldMeshDialService.subscription = undefined;
          throw new Error('E-VNC-MESH-service');
        });
    }
    return FoldMeshDialService.subscription;
  }

  private static async publish(id: string, host: string, port: number, timeoutMs: number): Promise<void> {
    try {
      const timer = setTimeout((): void => {
        FoldMeshDialService.receipts.delete(id);
        rdpnapi.completeMeshDial(id, 0, '', '', 'service');
      }, Math.min(timeoutMs, 3000));
      FoldMeshDialService.receipts.set(id, timer);
      await FoldMeshDialService.ensureSubscribed();
      if (!FoldMeshDialService.receipts.has(id)) { return; }
      const parameters: Record<string, Object> = {};
      parameters['requestId'] = id;
      parameters['host'] = host;
      parameters['port'] = port;
      parameters['timeoutMs'] = timeoutMs;
      const options: commonEventManager.CommonEventPublishData = {
        bundleName: PROVIDER, isSticky: false, isOrdered: false, parameters: parameters
      };
      commonEventManager.publish(REQUEST, options, (err: BusinessError): void => {
        if (err && err.code !== 0) {
          FoldMeshDialService.received(id);
          rdpnapi.completeMeshDial(id, 0, '', '', 'service');
        }
      });
    } catch (_error) {
      FoldMeshDialService.received(id);
      rdpnapi.completeMeshDial(id, 0, '', '', 'service');
    }
  }
}
