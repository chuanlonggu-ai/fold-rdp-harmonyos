import { DataCrypto } from '../services/DataCrypto';
import { CloudStore } from '../services/CloudStore';
import { masterPasswordSetupError } from '../services/MasterPasswordPolicy';
import { buildDark, buildLight, Palette } from '../common/Theme';

@Component
export struct KeyVaultWriteGate {
  @BuilderParam content: () => void;
  onClose: () => void = (): void => {};
  unlockTitle: string = '解锁密钥库';
  purpose: string = 'SSH 私钥和 2FA 密钥均加密保存。完成后将继续添加。';
  @StorageProp('currentTheme') theme: string = 'light';
  @StorageProp('accentColor') accentColor: string = '#007DFF';
  @State configured: boolean = false;
  @State unlocked: boolean = false;
  @State password: string = '';
  @State confirmation: string = '';
  @State error: string = '';
  @State busy: boolean = false;
  private crypto: DataCrypto = DataCrypto.getInstance();
  private unsubscribe: (() => void) | null = null;

  private pal(): Palette {
    return this.theme === 'light' ? buildLight(this.accentColor) : buildDark(this.accentColor);
  }

  aboutToAppear(): void {
    this.configured = this.crypto.isSetupComplete();
    this.unlocked = this.configured && this.crypto.isReady();
    this.unsubscribe = this.crypto.onStateChange((ready: boolean, configured: boolean): void => {
      this.configured = configured;
      this.unlocked = ready && configured;
      this.password = '';
      this.confirmation = '';
    });
  }

  aboutToDisappear(): void {
    if (this.unsubscribe) { this.unsubscribe(); this.unsubscribe = null; }
    this.password = '';
    this.confirmation = '';
  }

  private async authorize(): Promise<void> {
    if (this.busy) { return; }
    this.error = this.configured ? '' : masterPasswordSetupError(this.password, this.confirmation);
    if (this.error !== '') { return; }
    this.busy = true;
    try {
      if (this.crypto.isSetupComplete()) {
        if (!await this.crypto.unlock(this.password)) {
          this.error = '未能解锁。请检查主密码，多次输错后请稍后重试。';
          return;
        }
      } else {
        await this.crypto.setMasterPassword(this.password);
      }
      // Setup atomically encrypts existing data. Refresh legacy envelopes after unlock.
      await this.crypto.autoMigrate(CloudStore.getInstance());
      this.unlocked = this.crypto.isSetupComplete() && this.crypto.isReady();
    } catch (_) {
      this.error = '密钥库未能完成准备，请稍后重试。';
    } finally {
      this.busy = false;
    }
  }

  build() {
    Column() {
      if (this.unlocked && !this.busy) {
        this.content()
      } else {
        Column({ space: 12 }) {
          Text(this.configured ? this.unlockTitle : '设置密钥库主密码')
            .fontSize(20).fontWeight(FontWeight.Bold).fontColor(this.pal().text)
          Text(this.purpose)
            .fontSize(14).fontColor(this.pal().text2)
          TextInput({ placeholder: '输入主密码', text: this.password })
            .type(InputType.Password).onChange((v: string): void => { this.password = v; })
          if (!this.configured) {
            TextInput({ placeholder: '确认主密码', text: this.confirmation })
              .type(InputType.Password).onChange((v: string): void => { this.confirmation = v; })
          }
          if (this.error !== '') { Text(this.error).fontColor(this.pal().danger).fontSize(13) }
          Row({ space: 12 }) {
            Button('取消').layoutWeight(1).enabled(!this.busy).onClick(() => { this.onClose(); })
            Button(this.busy ? '正在准备…' : (this.configured ? '解锁并继续' : '设置并继续'))
              .layoutWeight(1).enabled(!this.busy && this.password !== '')
              .onClick(() => { void this.authorize(); })
          }.width('100%')
        }.width('100%').padding(24).alignItems(HorizontalAlign.Start)
      }
    }.width('100%').backgroundColor(this.pal().sheetBg)
  }
}
