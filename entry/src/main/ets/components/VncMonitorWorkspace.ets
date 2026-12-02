import { window, promptAction } from '@kit.ArkUI';
import { preferences } from '@kit.ArkData';
import rdpnapi from 'librdpnapi.so';
import { MonitorRect, MonitorFeed, bindMonitorWindow, unbindMonitorWindow, suggestedMonitorLayout, addMonitorCorners, monitorPoint, serializeMonitorRects, monitorRects } from '../services/VncMonitorWorkspacePolicy';
import { VncMonitorCanvas } from './VncMonitorCanvas';

@Component
export struct VncMonitorWorkspace {
  @Prop toolbarInset: number = 0;
  @Prop allowWindows: boolean = true;
  knownMac: boolean = false;
  onScreen: (r: MonitorRect) => void = (_r: MonitorRect): void => {};
  @State private primary: number = 0;
  private owner?: window.Window;
  private visible: boolean = true;
  private onVisibility = (event: window.WindowEventType): void => {
    if (event !== window.WindowEventType.WINDOW_SHOWN && event !== window.WindowEventType.WINDOW_HIDDEN) return;
    this.visible = event === window.WindowEventType.WINDOW_SHOWN;
    this.publishScreen(false);
  };
  hostKey: string = '';
  @State private editing: boolean = false;
  @State private manual: MonitorRect[] = [];
  @State private first: number[] = [];
  @State private editHint: string = '';
  @State private previewW: number = 0;
  @State private previewH: number = 0;
  session: number = 0;
  dw: number = 0;
  dh: number = 0;
  layout: string = '';
  readOnly: boolean = true;
  onMode: (active: boolean) => void = (_active: boolean): void => {};
  @State private screens: MonitorRect[] = [];
  @State private selected: number = -1;
  @State private children: number[] = [];
  @State private opening: boolean = false;
  private generation: number = 0;
  private childrenByIndex: Map<number, window.Window> = new Map();
  private alive: boolean = false;
  private epoch: number = 0;

  aboutToAppear(): void {
    this.alive = true;
    const owner = rdpnapi.getSessionOwnerIdentity(this.session);
    if (!owner) return;
    this.generation = owner.generation;
    this.screens = monitorRects(this.layout, this.dw, this.dh);
    if (this.screens.length === 0 && this.hostKey !== '') {
      try {
        const prefs = preferences.getPreferencesSync(getContext(this), {name:'VncScreenLayouts'});
        this.screens = monitorRects(prefs.getSync(this.savedKey(), '') as string, this.dw, this.dh);
      } catch (_) {}
    }
    if (this.screens.length === 0 && this.knownMac) {
      this.screens = monitorRects(suggestedMonitorLayout(this.dw, this.dh), this.dw, this.dh);
    }
    try {
      const prefs = preferences.getPreferencesSync(getContext(this), {name:'VncScreenLayouts'});
      const saved = prefs.getSync(this.savedKey()+'|primary', '') as string;
      const index = this.screens.findIndex((r: MonitorRect): boolean => serializeMonitorRects([r]) === saved);
      this.primary = index >= 0 ? index : 0;
      this.owner = window.findWindow(this.getUIContext().getWindowName());
      this.visible = this.owner.isWindowShowing();
      this.owner.on('windowEvent', this.onVisibility);
    } catch (_) {}
    this.select(this.screens.length > 1 ? this.primary : -1);
  }

  aboutToDisappear(): void {
    this.alive = false;
    if (this.owner) { try { this.owner.off('windowEvent', this.onVisibility); } catch (_) {} }
    this.closeChildren();
    this.onMode(false);
  }

  private savedKey(): string {
    return this.hostKey + '|' + this.dw + 'x' + this.dh;
  }

  private acceptLayout(rects: MonitorRect[]): void {
    if (!this.alive || rects.length < 2) return;
    if (this.hostKey !== '') {
      try {
        const prefs = preferences.getPreferencesSync(getContext(this), {name:'VncScreenLayouts'});
        prefs.putSync(this.savedKey(), serializeMonitorRects(rects));
        prefs.flushSync();
      } catch (_) { promptAction.showToast({message:'布局已用于本次连接'}); }
    }
    this.closeChildren();
    this.screens = rects;
    this.editing = false;
    this.primary = 0;
    this.select(0);
  }

  private startEditor(): void {
    this.closeChildren();
    this.select(-1);
    this.first = [];
    this.manual = [];
    this.editHint = '';
    this.editing = true;
    this.onMode(true);
  }

  private async calibrate(): Promise<void> {
    const proposal = monitorRects(suggestedMonitorLayout(this.dw, this.dh), this.dw, this.dh);
    if (proposal.length === 0) { this.startEditor(); return; }
    const sizes = proposal.map((r: MonitorRect): string => r.w + ' × ' + r.h).join('、');
    try {
      const result = await this.getUIContext().getPromptAction().showDialog({
        title:'确认三屏排列', message:'从左到右为 ' + sizes + '，右屏顶边下移 110 像素。确认后打开第一屏。',
        buttons:[{text:'取消', color:'#496078'}, {text:'手动框选', color:'#1265bf'}, {text:'使用此布局', color:'#1265bf'}]
      });
      if (!this.alive) return;
      if (result.index === 2) this.acceptLayout(proposal);
      if (result.index === 1) this.startEditor();
    } catch (_) {}
  }

  private previewFeed(): MonitorFeed {
    return {session:this.session, generation:this.generation, dw:this.dw, dh:this.dh, layout:this.layout,
      index:-1, rect:{x:0,y:0,w:this.dw,h:this.dh}, readOnly:true};
  }

  private markCorner(x: number, y: number): void {
    const pt = monitorPoint({x:0,y:0,w:this.dw,h:this.dh}, this.previewW, this.previewH, x, y, false);
    if (pt.length !== 2 || this.manual.length >= 8) return;
    this.editHint = '';
    if (this.first.length === 0) { this.first = pt; return; }
    const next = addMonitorCorners(this.manual, this.first, pt);
    if (next === this.manual) { this.editHint = '区域过小或重叠，请重选两个对角'; }
    this.first = [];
    this.manual = next;
  }

  private previewScale(): number {
    return Math.min(this.previewW/this.dw, this.previewH/this.dh);
  }

  @Builder private layoutEditor() {
    Column({space:5}) {
      Text(this.editHint || ('依次点选屏幕 ' + (this.manual.length+1) + ' 的' +
        (this.first.length === 0 ? '第一个角' : '对角'))).fontColor(Color.White)
      Row({space:6}) {
        Button('取消').onClick((): void => { this.editing = false; this.select(this.screens.length >= 2 ? this.primary : -1); })
        Button('撤回').enabled(this.first.length > 0 || this.manual.length > 0)
          .onClick((): void => { if (this.first.length > 0) this.first = []; else this.manual = this.manual.slice(0,-1); })
        Button('使用布局').enabled(this.manual.length >= 2 && this.first.length === 0)
          .onClick((): void => { this.acceptLayout(this.manual); })
      }
      Stack({alignContent:Alignment.TopStart}) {
        VncMonitorCanvas({feed:this.previewFeed()})
        ForEach(this.manual, (r: MonitorRect, i: number) => {
          Text('屏幕 ' + (i+1)).fontColor(Color.White).backgroundColor('#442081BC')
            .border({width:2,color:'#56caff'}).width(r.w*this.previewScale()).height(r.h*this.previewScale())
            .position({x:(this.previewW-this.dw*this.previewScale())/2+r.x*this.previewScale(),
              y:(this.previewH-this.dh*this.previewScale())/2+r.y*this.previewScale()})
        }, (r: MonitorRect): string => [r.x,r.y,r.w,r.h].join(','))
        if (this.first.length === 2) {
          Circle().width(10).height(10).fill('#52caff')
            .position({x:(this.previewW-this.dw*this.previewScale())/2+this.first[0]*this.previewScale()-5,
              y:(this.previewH-this.dh*this.previewScale())/2+this.first[1]*this.previewScale()-5})
        }
        Column().width('100%').height('100%').backgroundColor(Color.Transparent).hitTestBehavior(HitTestMode.Block)
          .onClick((e:ClickEvent): void => { this.markCorner(e.x,e.y); })
      }.width('100%').layoutWeight(1).onAreaChange((_old:Area, a:Area): void => {
        this.previewW = Number(a.width); this.previewH = Number(a.height);
      })
    }.width('100%').height('100%').backgroundColor('#172432').padding(5)
  }

  private select(index: number): void {
    const child = this.childrenByIndex.get(index);
    if (child) { child.raiseToAppTop().catch((): void => {}); return; }
    if (this.children.length > 0 && this.selected >= 0 && index !== this.selected) {
      if (this.opening) return;
      this.opening = true;
      this.openOne(index, this.epoch).catch((): void => promptAction.showToast({message:'窗口创建失败，可点全部分窗重试'}))
        .finally((): void => { this.opening = false; });
      return;
    }
    this.selected = index;
    this.onMode(this.editing);
    this.publishScreen(true);
  }

  private publishScreen(notify: boolean): void {
    if (!this.alive) return;
    const r: MonitorRect = this.selected >= 0 ? this.screens[this.selected] : {x:0,y:0,w:this.dw,h:this.dh};
    if (rdpnapi.vncMonitorView(this.session, this.generation, this.visible ? 4 : 5,
      this.dw, this.dh, r.x, r.y, r.w, r.h) && notify) this.onScreen(r);
  }

  private preferSelected(): void {
    if (this.selected < 0 || this.hostKey === '') return;
    try {
      const prefs = preferences.getPreferencesSync(getContext(this), {name:'VncScreenLayouts'});
      prefs.putSync(this.savedKey()+'|primary', serializeMonitorRects([this.screens[this.selected]]));
      prefs.flushSync();
      this.primary = this.selected;
    } catch (_) { promptAction.showToast({message:'主屏设置未保存，请重试'}); }
  }

  private feed(index: number): MonitorFeed {
    return {session:this.session, generation:this.generation, dw:this.dw, dh:this.dh,
      index:index, rect:this.screens[index], readOnly:this.readOnly, layout:this.layout};
  }

  private closeChildren(): void {
    ++this.epoch;
    this.childrenByIndex.forEach((w: window.Window): void => { w.destroyWindow().catch((): void => {}); });
    this.childrenByIndex.clear();
    this.children = [];
  }

  private async openOne(index: number, epoch: number): Promise<void> {
    if (this.childrenByIndex.has(index) || !this.alive || epoch !== this.epoch) return;
    const parent = window.findWindow(this.getUIContext().getWindowName());
    const name = 'VncScreen-'+this.session.toString()+'-'+this.generation.toString()+'-'+index.toString();
    const title = '屏幕 '+(index+1).toString()+' · 折屏远程桌面';
    const child = await parent.createSubWindowWithOptions(
      name, {title:'屏幕 '+(index+1).toString()+' · 折屏远程桌面',
        decorEnabled:true, isModal:false});
    try {
      if (!this.alive || epoch !== this.epoch) { unbindMonitorWindow(name); await child.destroyWindow(); return; }
      const props = parent.getWindowProperties();
      if (props.isPrivacyMode) await child.setWindowPrivacyMode(true);
      const size = props.windowRect;
      await child.resize(Math.max(320, Math.round(size.width*0.72)), Math.max(240, Math.round(size.height*0.72)));
      await child.moveWindowTo(Math.max(0, size.left+24*(index+1)), Math.max(0,size.top+24*(index+1)));
      const storage = new LocalStorage();
      storage.setOrCreate('monitorFeed', this.feed(index));
      bindMonitorWindow(name, this.feed(index));
      await child.loadContent('pages/VncMonitorWindow', storage);
      await child.setWindowTitle(title);

      if (!this.alive || epoch !== this.epoch) { unbindMonitorWindow(name); await child.destroyWindow(); return; }
      child.on('windowEvent', (event: window.WindowEventType): void => {
        if (event === window.WindowEventType.WINDOW_DESTROYED) unbindMonitorWindow(name);
        if (event === window.WindowEventType.WINDOW_DESTROYED && this.childrenByIndex.get(index) === child) {
          this.childrenByIndex.delete(index);
          this.children = Array.from(this.childrenByIndex.keys());
        }
      });
      this.childrenByIndex.set(index, child);
      await child.showWindow();
      this.children = Array.from(this.childrenByIndex.keys());
    } catch (err) {
      unbindMonitorWindow(name);
      if (this.childrenByIndex.get(index) === child) this.childrenByIndex.delete(index);
      this.children = Array.from(this.childrenByIndex.keys());
      await child.destroyWindow().catch((): void => {});
      throw err as Error;
    }
  }

  private async split(): Promise<void> {
    if (!this.allowWindows || this.opening) return;
    this.opening = true;
    const epoch = this.epoch;
    if (this.selected < 0) this.select(this.primary);
    try {
      for (let i = 0; i < this.screens.length; ++i) {
        if (i !== this.selected) await this.openOne(i, epoch);
      }
    } catch (_) {
      if (this.alive) promptAction.showToast({message:'部分窗口未打开，可点全部分窗重试'});
    } finally { this.opening = false; }
  }

  build() {
    Column() {
      if (this.editing) {
        this.layoutEditor()
      } else if (this.screens.length === 0) {
        if (this.allowWindows || this.dw > 4096) {
          Button(suggestedMonitorLayout(this.dw,this.dh) === '' ? '选屏与布局' : '确认三屏布局').fontSize(13).onClick((): void => { void this.calibrate(); })
        }
      } else {
        Scroll() {
          Row({space:4}) {
            ForEach(this.screens, (r: MonitorRect, i: number) => {
              Button() {
                Row({space:4}) {
                  SymbolGlyph($r('sys.symbol.display')).fontSize(16).fontColor([Color.White])
                  Text((i+1).toString()).fontColor(Color.White).fontSize(14)
                  if (i === this.selected) {
                    Text((i === this.primary ? '主屏 · ' : '') + r.w + ' × ' + r.h)
                      .fontColor(Color.White).fontSize(12)
                  }
                }
              }.height(36).padding({left:10,right:10}).backgroundColor(i === this.selected ? '#1664b8' : '#34475c')
              .accessibilityText('屏幕 '+(i+1).toString()+(i === this.primary ? '，主屏' : ''))
              .enabled(!this.opening).onClick((): void => { this.select(i); })
            }, (r: MonitorRect,i: number): string => i.toString()+':'+r.x.toString())
            if (this.allowWindows) {
              Button('全部分窗').fontSize(13).height(36).enabled(!this.opening && this.children.length < this.screens.length-1)
              .onClick((): void => { void this.split(); })
            }
            if (this.children.length > 0) {
              Button('收回').fontSize(13).height(36).onClick((): void => { this.closeChildren(); })
            }
            if (this.selected >= 0 && this.selected !== this.primary) {
              Button('设为主屏').fontSize(13).height(36).onClick((): void => this.preferSelected())
            }
            if (monitorRects(this.layout,this.dw,this.dh).length === 0) {
              Button('校准').fontSize(13).height(36).onClick((): void => this.startEditor())
            }
          }.padding(4).backgroundColor('#202e40').borderRadius(8)
        }.scrollable(ScrollDirection.Horizontal).scrollBar(BarState.Auto).constraintSize({maxWidth:this.allowWindows ? '100%' : '82%'})
      }
    }.width(this.editing ? '100%' : 'auto').height(this.editing ? '100%' : 'auto')
      .constraintSize({maxWidth:'100%'}).padding({top:this.editing ? this.toolbarInset : 0})
      .position({x:0, y:this.editing ? 0 : this.toolbarInset})
  }
}
