import { FoldMeshDialService } from './FoldMeshDialService';
import { http } from '@kit.NetworkKit';
import rdpnapi from 'librdpnapi.so';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { RustDeskProAccountState, RustDeskProAddressBook } from '../model/RustDeskProModels';
import { CURRENT_RELEASE_VERSION } from './ReleaseNotesRegistry';
import { rustDeskRelayIdFingerprint } from './RustDeskRelaySavePolicy';
import {
  buildRustDeskProLoginRequest,
  buildRustDeskProMinimalLoginRequest,
  normalizeRustDeskProServerUrl,
  parseRustDeskProAddressBookPage,
  parseRustDeskProAddressBookResponse,
  parseRustDeskProLoginResponse,
  parseRustDeskProPersonalAddressBookResponse,
  parseRustDeskProSharedAddressBookProfiles,
  rustDeskProApiRouteId,
  RustDeskProApiError,
  RustDeskProLoginResult
} from './RustDeskProApiPolicy';

const HTTP_TIMEOUT_MS: number = 15000;
const APP_VERSION: string = CURRENT_RELEASE_VERSION;
const LOG_DOMAIN: number = 0x0001;
const LOG_TAG: string = 'RustDeskProApi';

interface RustDeskProHttpResponse {
  status: number
  payload: Object
}

interface RustDeskProLogoutRequest {
  id: string
  uuid: string
}

interface RustDeskProErrorPayload {
  error: string
}

interface RustDeskProWireResponse {
  status: number;
  body: string;
}

export class RustDeskProApiService {
  private static instance: RustDeskProApiService;

  static getInstance(): RustDeskProApiService {
    if (!RustDeskProApiService.instance) {
      RustDeskProApiService.instance = new RustDeskProApiService();
    }
    return RustDeskProApiService.instance;
  }

  private async exchange(baseUrl: string, path: string, method: http.RequestMethod, token: string,
    body: string): Promise<RustDeskProWireResponse> {
    if (baseUrl.startsWith('http://')) {
      // Only the native worker can send these bytes, after fold_mesh_dial authenticates the peer stream.
      FoldMeshDialService.install();
      const response = await rdpnapi.rustDeskProMeshRequest(baseUrl, path, method.toString(), token, body);
      return { status: response.status, body: response.body };
    }
    const client: http.HttpRequest = http.createHttp();
    try {
      const headers: Record<string, string> = { 'Content-Type': 'application/json', 'Accept': 'application/json' };
      if (token !== '') { headers['Authorization'] = 'Bearer ' + token; }
      if (body === '' && method === http.RequestMethod.POST) { headers['Content-Length'] = '0'; }
      const options: http.HttpRequestOptions = {
        method, header: headers, expectDataType: http.HttpDataType.STRING, usingCache: false,
        maxRedirects: 0, maxLimit: 4 * 1024 * 1024, connectTimeout: HTTP_TIMEOUT_MS, readTimeout: HTTP_TIMEOUT_MS
      };
      if (body !== '') { options.extraData = body; }
      const result = await client.request(baseUrl + path, options);
      return { status: result.responseCode as number, body: result.result as string };
    } finally { client.destroy(); }
  }

  private async request(account: RustDeskProAccountState, path: string, method: http.RequestMethod,
    body: Object | null): Promise<RustDeskProHttpResponse> {
    const baseUrl: string = normalizeRustDeskProServerUrl(account.serverUrl);
    const routeId: string = rustDeskProApiRouteId(path);
    if (routeId === 'unknown' || /[^\x21-\x7e]/.test(account.accessToken)) {
      throw new RustDeskProApiError('invalid_request', 'Pro 请求参数无效');
    }
    const endpointId: string = rustDeskRelayIdFingerprint(baseUrl);
    let response: RustDeskProWireResponse;
    try {
      response = await this.exchange(baseUrl, path, method, account.accessToken, body === null ? '' : JSON.stringify(body));
    } catch (_error) {
      const message: string = baseUrl.startsWith('http://') ?
        '无法通过已验证的组网对端完成请求，请检查组网连接或使用 HTTPS 服务地址' : 'Pro HTTPS 网络请求失败';
      throw new RustDeskProApiError('network_error', message + '（请求 ' + routeId + '，端点编号 ' + endpointId + '）');
    }
    hilog.info(LOG_DOMAIN, LOG_TAG, 'response status=' + response.status.toString() +
      ' route=' + routeId + ' endpointId=' + endpointId);
    if (response.status < 200 || response.status >= 300) {
      // A remote error can echo credentials in arbitrary prose. Display the known route and status instead.
      const rejected: RustDeskProErrorPayload = { error: 'remote_rejected' };
      return { status: response.status, payload: rejected as Object };
    }
    try {
      return { status: response.status, payload: JSON.parse(response.body || '{}') as Object };
    } catch (_error) {
      throw new RustDeskProApiError('invalid_response',
        'Pro 服务器返回了无效 JSON（HTTP ' + response.status.toString() + '，请求 ' + routeId + '）', response.status);
    }
  }

  async login(account: RustDeskProAccountState, username: string, password: string): Promise<RustDeskProLoginResult> {
    const body = buildRustDeskProLoginRequest(username, password, account.deviceId, account.deviceUuid, APP_VERSION);
    const attempt = async (payload: Object): Promise<RustDeskProLoginResult> => {
      const response: RustDeskProHttpResponse =
        await this.request(account, '/api/login', http.RequestMethod.POST, payload);
      return parseRustDeskProLoginResponse(response.payload, response.status);
    };
    try {
      return await attempt(body as Object);
    } catch (err) {
      // Deterministic compatibility fallback: only when the server actively
      // rejects the extended device-registration payload with HTTP 400.
      // Retry once with the official minimal username/password login body.
      // Any other failure propagates unchanged.
      const apiError: RustDeskProApiError =
        err instanceof RustDeskProApiError ? err : new RustDeskProApiError('login_failed', 'Pro 登录失败');
      if (apiError.code !== 'http_error' || apiError.status !== 400) {
        throw apiError;
      }
      const minimalBody = buildRustDeskProMinimalLoginRequest(username, password);
      return await attempt(minimalBody);
    }
  }

  async getAddressBook(account: RustDeskProAccountState): Promise<RustDeskProAddressBook> {
    if (account.accessToken.length === 0) {
      throw new RustDeskProApiError('not_logged_in', 'Pro 账号尚未登录');
    }
    // Current RustDesk servers expose the personal address book and peers as
    // separate paginated endpoints. Older deployments use the legacy /api/ab/get
    // payload. Some hosted panels reject the modern endpoint shape with 400/405
    // instead of 404; treat those the same as "not supported" and fall back to
    // the legacy payload. 401/403 and transport failures stay authoritative.
    const personal: RustDeskProHttpResponse =
      await this.request(account, '/api/ab/personal', http.RequestMethod.POST, null);
    const personalGuid: string =
      personal.status === 400 || personal.status === 404 || personal.status === 405
        ? '' : parseRustDeskProPersonalAddressBookResponse(personal.payload, personal.status);
    if (personalGuid.length === 0) {
      const legacy = await this.request(account, '/api/ab/get', http.RequestMethod.POST,
        JSON.parse('{}') as Object);
      return parseRustDeskProAddressBookResponse(legacy.payload, legacy.status);
    }

    const result = new RustDeskProAddressBook();
    const addressBookGuids: string[] = [personalGuid];
    let sharedPage = 1;
    const sharedPageSize = 100;
    let sharedTotal = 0;
    do {
      const profilesPath = '/api/ab/shared/profiles?current=' + sharedPage.toString() +
        '&pageSize=' + sharedPageSize.toString();
      const profilesResponse = await this.request(account, profilesPath, http.RequestMethod.POST, null);
      const profiles = parseRustDeskProSharedAddressBookProfiles(profilesResponse.payload, profilesResponse.status);
      for (const guid of profiles) {
        if (addressBookGuids.indexOf(guid) < 0) { addressBookGuids.push(guid); }
      }
      const profilesRoot = profilesResponse.payload as Record<string, Object>;
      const rawTotal: Object | undefined = profilesRoot['total'];
      sharedTotal = typeof rawTotal === 'number' ? rawTotal as number : 0;
      sharedPage += 1;
    } while (sharedTotal > 0 && (sharedPage - 1) * sharedPageSize < sharedTotal);

    const pageSize = 100;
    for (const addressBookGuid of addressBookGuids) {
      let page = 1;
      let total = 0;
      do {
        const path = '/api/ab/peers?current=' + page.toString() + '&pageSize=' + pageSize.toString() +
          '&ab=' + encodeURIComponent(addressBookGuid);
        const response = await this.request(account, path, http.RequestMethod.POST, null);
        const parsed = parseRustDeskProAddressBookPage(response.payload, response.status);
        total = parsed.total;
        for (const peer of parsed.addressBook.peers) {
          if (result.peers.every((existing) => existing.id !== peer.id)) { result.peers.push(peer); }
        }
        for (const tag of parsed.addressBook.tags) {
          if (result.tags.indexOf(tag) < 0) { result.tags.push(tag); }
        }
        page += 1;
      } while (total > 0 && (page - 1) * pageSize < total);
    }
    // Some compatible servers expose an older cached address book alongside
    // the modern personal/shared APIs. Use it only when the modern result is
    // empty; this also covers migrations where desktop clients still show the
    // legacy list.
    if (result.peers.length === 0) {
      const legacyResponse = await this.request(account, '/api/ab', http.RequestMethod.GET, null);
      if (legacyResponse.status === 200) {
        const legacy = parseRustDeskProAddressBookResponse(legacyResponse.payload, legacyResponse.status);
        for (const peer of legacy.peers) {
          if (result.peers.every((existing) => existing.id !== peer.id)) { result.peers.push(peer); }
        }
        for (const tag of legacy.tags) {
          if (result.tags.indexOf(tag) < 0) { result.tags.push(tag); }
        }
      }
    }
    result.updatedAt = Date.now();
    return result;
  }

  async logout(account: RustDeskProAccountState): Promise<void> {
    if (account.accessToken.length === 0) { return; }
    try {
      const body: RustDeskProLogoutRequest = {
        id: account.deviceId,
        uuid: account.deviceUuid
      };
      await this.request(account, '/api/logout', http.RequestMethod.POST, body);
    } catch (_err) {
      // Logout is best effort; local token is cleared by the caller regardless.
    }
  }
}
