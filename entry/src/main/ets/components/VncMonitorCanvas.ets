import { image } from '@kit.ImageKit';
import { window } from '@kit.ArkUI';
import rdpnapi from 'librdpnapi.so';
import { MonitorFeed, monitorPoint } from '../services/VncMonitorWorkspacePolicy';
import { normalizeVncPhysicalKeyEventCode } from '../services/VncPhysicalKeyboardPolicy';

@Component
export struct VncMonitorCanvas {
  @Prop feed: MonitorFeed = {session:0,generation:0,dw:0,dh:0,index:0,layout:'',readOnly:true,
    rect:{x:0,y:0,w:1,h:1}};
  private ctx: CanvasRenderingContext2D = new CanvasRenderingContext2D(new RenderingContextSettings(true));
  private pixels?: image.PixelMap;
  private timer: number = -1;
  private token: number = 0;
  private sequence: number = 0;
  private canvasWidth: number = 0;
  private canvasHeight: number = 0;
  private held: Set<number> = new Set();
  private keys: Map<number, number> = new Map();
  private last: number[] = [];
  private owner?: window.Window;
  private alive: boolean = false;
  @State private status: string = '正在读取屏幕…';
  private began: number = 0;
  private onWindow = (event: window.WindowEventType): void => {
    if (event === window.WindowEventType.WINDOW_INACTIVE) this.releaseInput();
    if (event === window.WindowEventType.WINDOW_HIDDEN) {
      this.releaseInput();
      this.pause();
    } else if (event === window.WindowEventType.WINDOW_SHOWN) this.resume();
  };

  aboutToAppear(): void {
    this.alive = true;
    this.began = Date.now();
    try {
      this.owner = window.findWindow(this.getUIContext().getWindowName());
      this.owner.on('windowEvent', this.onWindow);
    } catch (_) {}
    if (!this.owner || this.owner.isWindowShowing()) this.resume();
  }

  private resume(): void {
    if (!this.alive || this.timer >= 0) return;
    this.began = Date.now();
    this.pull();
    this.timer = setInterval((): void => this.pull(), 80);
  }

  private pause(): void {
    clearInterval(this.timer);
    this.timer = -1;
    if (this.token) rdpnapi.vncMonitorView(this.feed.session, this.feed.generation, 2, this.token);
    this.token = 0;
    this.sequence = 0;
  }

  aboutToDisappear(): void {
    this.alive = false;
    this.pause();
    this.releaseInput();
    if (this.owner) { try { this.owner.off('windowEvent', this.onWindow); } catch (_) {} }
    if (this.pixels) { this.pixels.release(); this.pixels = undefined; }
  }

  private current(): boolean {
    const owner = rdpnapi.getSessionOwnerIdentity(this.feed.session);
    return owner !== null && owner.generation === this.feed.generation && rdpnapi.getConnectionState(this.feed.session) === 2;
  }

  private draw(): void {
    if (!this.pixels || this.canvasWidth <= 0 || this.canvasHeight <= 0) return;
    const r = this.feed.rect;
    const scale = Math.min(this.canvasWidth/r.w, this.canvasHeight/r.h);
    this.ctx.fillStyle = '#141b24';
    this.ctx.fillRect(0, 0, this.canvasWidth, this.canvasHeight);
    this.ctx.drawImage(this.pixels, (this.canvasWidth-r.w*scale)/2, (this.canvasHeight-r.h*scale)/2, r.w*scale, r.h*scale);
  }

  private pull(): void {
    if (!this.alive || this.canvasWidth <= 0 || this.canvasHeight <= 0) return;
    try {
      const f = this.feed, r = f.rect;
      if (!this.current()) { this.status = '连接已结束'; this.ctx.clearRect(0, 0, this.canvasWidth, this.canvasHeight); clearInterval(this.timer); return; }
      if (!this.token) {
        const handle = rdpnapi.vncMonitorView(f.session, f.generation, 0, f.dw, f.dh, r.x, r.y, r.w, r.h);
        if (handle) this.token = handle.token;
      }
      const frame = this.token ? rdpnapi.vncMonitorView(f.session, f.generation, 1, this.token, this.sequence) : null;
      if (!frame) {
        if (this.sequence === 0 && Date.now() - this.began > 5000) this.status = '等待远端画面，可关闭并重新打开此窗口';
        return;
      }
      if (!this.pixels) {
        this.pixels = image.createPixelMapSync({size: {width: frame.width, height: frame.height},
          pixelFormat: image.PixelMapFormat.BGRA_8888, editable: true});
      }
      this.pixels.writeBufferToPixelsSync(frame.pixels);
      this.sequence = frame.sequence;
      this.draw();
      if (this.status.length > 0) this.status = '';
    } catch (_) { this.status = '屏幕画面暂不可用'; }
  }

  private releaseInput(): void {
    if (this.current()) {
      this.keys.forEach((code: number): void => rdpnapi.sendKey(this.feed.session, code, false));
      if (this.last.length === 2) this.held.forEach((button: number): void =>
        rdpnapi.sendMouse(this.feed.session, this.last[0], this.last[1], button, false));
    }
    this.keys.clear(); this.held.clear();
  }

  private inputReady(): boolean {
    if (!this.alive || this.status.length > 0 || this.feed.readOnly || !this.current()) return false;
    const f = this.feed;
    if (!rdpnapi.vncMonitorView(f.session, f.generation, 3, f.dw, f.dh)) return false;
    return f.layout.length === 0 || rdpnapi.getVncDisplayCapabilities(f.session).screenLayout === f.layout;
  }

  private pointer(x: number, y: number, button: number, down: boolean): void {
    if (!this.inputReady()) return;
    const p = monitorPoint(this.feed.rect, this.canvasWidth, this.canvasHeight, x, y, this.held.size > 0);
    if (p.length === 0) return;
    if (button >= 0) {
      if (down) {
        this.held.add(button);
        this.getUIContext().runScopedTask((): void => {
          focusControl.requestFocus('vnc-keyboard-'+this.feed.index.toString());
        });
      }
      else if (!this.held.delete(button)) return;
    }
    this.last = p; rdpnapi.sendMouse(this.feed.session, p[0], p[1], button, down);
  }

  private forwardKey(e: KeyEvent): boolean {
    if (!this.inputReady()) return false;
    const down = e.type === KeyType.Down;
    if (!down && !this.keys.has(e.keyCode)) return false;
    const code = this.keys.get(e.keyCode) ?? normalizeVncPhysicalKeyEventCode(e.keyCode, e.keyText);
    if (code < 0) return false;
    if (down) this.keys.set(e.keyCode, code); else this.keys.delete(e.keyCode);
    rdpnapi.sendKey(this.feed.session, code, down); return true;
  }

  build() {
    Stack() {
      Canvas(this.ctx)
        .width('100%').height('100%').id('vnc-screen-'+this.feed.index.toString())
        .onReady((): void => { this.draw(); })
        .onAreaChange((_old: Area, now: Area): void => { this.canvasWidth = Number(now.width); this.canvasHeight = Number(now.height); this.draw(); })
        .hitTestBehavior(HitTestMode.None)
      Button({type: ButtonType.Normal, stateEffect:false}) { Row() {} }
        .width('100%').height('100%').backgroundColor(Color.Transparent)
        .id('vnc-input-'+this.feed.index.toString()).focusable(false).focusOnTouch(false)
        .accessibilityText('操作屏幕 '+(this.feed.index+1).toString())
        .onMouse((e: MouseEvent): void => {
          if (e.action !== MouseAction.Press && e.action !== MouseAction.Release && e.action !== MouseAction.Move) return;
          const b = e.action === MouseAction.Move ? -1 : e.button === MouseButton.Left ? 0 :
            e.button === MouseButton.Right ? 2 : e.button === MouseButton.Middle ? 1 : -1;
          this.pointer(e.x, e.y, b, e.action === MouseAction.Press);
        })
        .onAxisEvent((e: AxisEvent): void => {
          if (!this.inputReady()) return;
          const p = monitorPoint(this.feed.rect, this.canvasWidth, this.canvasHeight, e.x, e.y, false);
          const delta = e.getVerticalAxisValue();
          if (p.length === 2 && delta !== 0) rdpnapi.sendMouseWheel(this.feed.session, p[0], p[1], delta > 0 ? 120 : -120);
        })
        .onTouch((e: TouchEvent): void => {
          if (e.source === SourceType.Mouse) return;
          if (e.type === TouchType.Cancel) { this.releaseInput(); return; }
          const t = e.changedTouches[0];
          if (t && (e.type === TouchType.Down || this.held.has(0)))
            this.pointer(t.x, t.y, e.type === TouchType.Move ? -1 : 0, e.type === TouchType.Down);
        })
      TextInput({text:''})
        .id('vnc-keyboard-'+this.feed.index.toString()).width(2).height(2).opacity(0.01)
        .focusable(true).focusOnTouch(false).defaultFocus(true).enableKeyboardOnFocus(false).enablePreviewText(false)
        .align(Alignment.BottomEnd).hitTestBehavior(HitTestMode.None)
        .onKeyPreIme((e: KeyEvent): boolean => this.forwardKey(e))
        .onKeyEvent((e: KeyEvent): boolean => this.forwardKey(e))
        .onBlur((): void => this.releaseInput())
      if (this.status.length > 0) { Text(this.status).fontColor('#ffffff').fontSize(16).hitTestBehavior(HitTestMode.None) }
    }.width('100%').height('100%').backgroundColor('#141b24')
  }
}
