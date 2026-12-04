import { window, promptAction } from '@kit.ArkUI';
import { preferences } from '@kit.ArkData';
import rdpnapi from 'librdpnapi.so';
import { MonitorRect, ScreenSettings, suggestedMonitorLayout, serializeMonitorRects, monitorRects, parseScreenSettings } from '../services/VncMonitorWorkspacePolicy';
import { VncScreenSettings } from './VncScreenSettings';

@Component
export struct VncMonitorWorkspace {
  @Prop toolbarInset: number = 0;
  @Prop @Watch('openDisplaySettings') settingsRequest: number = 0;

  private openDisplaySettings(): void {
    if (this.selected >= 0) this.edit('display');
  }
  hostKey: string = '';
  knownMac: boolean = false;
  session: number = 0;
  serverMonitor: number = -1;
  dw: number = 0;
  dh: number = 0;
  layout: string = '';
  onScreen: (r: MonitorRect | null, scale: number) => void = (): void => {};
  onMode: (editing: boolean) => void = (): void => {};
  beforeSwitch: () => void = (): void => {};
  @State private screens: MonitorRect[] = [];
  @State private selected: number = -1;
  @State private form: string = '';
  @State private draft: MonitorRect = {x:0,y:0,w:1,h:1};
  @State private draftIndex: number = 0;
  @State private settings: ScreenSettings = {width:0,height:0,scale:0};
  @State private message: string = '';
  private generation: number = 0;
  private owner?: window.Window;
  private visible: boolean = true;
  private accepted: boolean = false;
  private live: boolean = false;
  private onVisibility = (event: window.WindowEventType): void => {
    if (!this.live || (event !== window.WindowEventType.WINDOW_SHOWN && event !== window.WindowEventType.WINDOW_HIDDEN)) return;
    if (event === window.WindowEventType.WINDOW_HIDDEN) this.beforeSwitch();
    this.visible = event === window.WindowEventType.WINDOW_SHOWN;
    this.publish();
  };

  private screenHostKey(): string {
    return this.serverMonitor < 0 ? this.hostKey : this.hostKey + '|monitor|' + this.serverMonitor;
  }
  private layoutKey(): string { return this.screenHostKey() + '|' + this.dw + 'x' + this.dh; }
  private read(key: string): string {
    if (!this.hostKey) return '';
    try { return preferences.getPreferencesSync(getContext(this), {name:'VncScreenLayouts'}).getSync(key,'') as string; }
    catch (_) { return ''; }
  }
  private save(key: string, value: string): void {
    if (!this.hostKey) return;
    try {
      const prefs = preferences.getPreferencesSync(getContext(this), {name:'VncScreenLayouts'});
      prefs.putSync(key,value); prefs.flushSync();
    } catch (_) { promptAction.showToast({message:'设置已用于本次连接，保存失败'}); }
  }
  aboutToAppear(): void {
    this.live = true;
    const owner = rdpnapi.getSessionOwnerIdentity(this.session);
    if (!owner) return;
    this.generation = owner.generation;
    this.screens = monitorRects(this.layout,this.dw,this.dh);
    if (!this.screens.length) this.screens = monitorRects(this.read(this.layoutKey()),this.dw,this.dh);
    if (!this.screens.length && this.knownMac) this.screens = monitorRects(suggestedMonitorLayout(this.dw,this.dh),this.dw,this.dh);
    try {
      this.owner = window.findWindow(this.getUIContext().getWindowName());
      this.visible = this.owner.isWindowShowing(); this.owner.on('windowEvent',this.onVisibility);
    } catch (_) {}
    if (this.screens.length) {
      const saved = this.read(this.layoutKey()+'|primary');
      const index = this.screens.findIndex((r:MonitorRect):boolean => serializeMonitorRects([r])===saved);
      const previous = Number(this.read(this.screenHostKey() + '|last-screen'));
      const fallback = Number.isInteger(previous) && previous >= 0 && previous < this.screens.length ? previous : 0;
      this.select(index >= 0 ? index : fallback, false);
    } else { this.publish(); }
  }
  aboutToDisappear(): void {
    this.live=false;
    if (this.owner) { try { this.owner.off('windowEvent',this.onVisibility); } catch (_) {} }
  }
  private settingsKey(): string { return this.screenHostKey() + '|screen-display|' + this.selected; }
  private select(index: number, persist: boolean): void {
    this.beforeSwitch();
    this.selected=index;
    const fields=this.read(this.settingsKey()).split(',');
    const stored=fields.length === 3 ? parseScreenSettings(fields[0],fields[1],fields[2]) : null;
    this.settings=stored ?? {width:0,height:0,scale:-1};
    if (persist) {
      this.save(this.layoutKey() + '|primary', serializeMonitorRects([this.screens[index]]));
      this.save(this.screenHostKey() + '|last-screen', index.toString());
    }
    this.publish();
  }
  private publish(): void {
    const r: MonitorRect = this.selected >= 0 ? this.screens[this.selected] : {x:0,y:0,w:1,h:1};
    const show = this.visible && this.selected >= 0;
    const ok = rdpnapi.setVncScreen(this.session,this.generation,this.dw,this.dh,r.x,r.y,r.w,r.h,
      this.settings.width,this.settings.height,show ? 1 : (this.visible ? 2 : 0));
    this.accepted = ok && show;
    this.onScreen(this.accepted ? r : null, this.settings.scale);
    this.onMode(this.form !== '' || !this.accepted);
    this.message = ok ? '' : '屏幕尺寸已变化，请重新选择';
  }
  private useLayout(rects: MonitorRect[]): void {
    this.screens=rects;
    this.save(this.layoutKey(),serializeMonitorRects(rects));
    this.select(0,true);
  }
  private edit(kind: string): void {
    this.beforeSwitch();
    this.draftIndex=kind === 'add' ? this.screens.length : Math.max(0,this.selected);
    if (this.draftIndex < this.screens.length) this.draft=this.screens[this.draftIndex];
    else {
      const x = this.screens.length ? Math.min(this.dw-1,this.screens[this.screens.length-1].x+this.screens[this.screens.length-1].w) : 0;
      this.draft={x:x,y:0,w:Math.min(1920,this.dw-x),h:Math.min(1080,this.dh)};
    }
    this.form=kind; this.onMode(true);
  }
  private apply(r: MonitorRect, settings: ScreenSettings): string {
    if (this.form === 'display') {
      this.settings=settings;
      this.save(this.settingsKey(),[settings.width || '',settings.height || '',settings.scale || ''].join(','));
      this.publish(); return '';
    }
    const next=this.screens.slice();
    next[this.draftIndex]=r;
    const raw=serializeMonitorRects(next);
    if (!monitorRects(raw,this.dw,this.dh).length) return '区域超出桌面或与另一块屏幕重叠';
    if (r.w===this.dw && r.h===this.dh && suggestedMonitorLayout(this.dw,this.dh)!=='') return '请填写一块物理屏幕的范围';
    this.screens=next; this.save(this.layoutKey(),raw); this.select(this.draftIndex,true); return '';
  }
  private closeForm(): void { this.form=''; this.onMode(!this.accepted); }

  build() {
    Column({space:4}) {
      if (this.form !== '') {
        VncScreenSettings({rect:this.draft, initial:this.settings, index:this.draftIndex, bounds:this.form!=='display',
          onClose:():void => this.closeForm(), onApply:(r:MonitorRect,v:ScreenSettings):string => this.apply(r,v)})
      } else {
        Scroll() {
          Row({space:4}) {
            ForEach(this.screens,(r:MonitorRect,i:number) => {
              Button('屏幕 '+(i+1)).height(36).fontSize(14).backgroundColor(i===this.selected ? '#1968ae' : '#35495e')
                .onClick(():void => this.select(i,true))
            },(r:MonitorRect):string => serializeMonitorRects([r]))
            if (this.selected >= 0) {
              Button('显示设置').height(36).onClick(():void => this.edit('display'))
            } else if (suggestedMonitorLayout(this.dw,this.dh)!=='') {
              Button('使用三屏布局，打开屏幕 1').onClick(():void =>
                this.useLayout(monitorRects(suggestedMonitorLayout(this.dw,this.dh),this.dw,this.dh)))
            } else {
              Button('确认主机只有一块屏').onClick(():void => this.useLayout([{x:0,y:0,w:this.dw,h:this.dh}]))
            }
            if (!monitorRects(this.layout,this.dw,this.dh).length) {
              if (this.selected>=0) { Button('修改屏幕边界').height(36).onClick(():void => this.edit('bounds')) }
              if (this.screens.length<8) { Button('添加屏幕').height(36).onClick(():void => this.edit('add')) }
            }
          }.padding(4)
        }.constraintSize({maxHeight:48}).scrollable(ScrollDirection.Horizontal).scrollBar(BarState.Auto)
        if (this.selected<0) { Text('主机桌面 '+this.dw+' × '+this.dh+'。请选择屏幕或填写单屏边界。').fontSize(14).fontColor(Color.White) }
        if (this.message) { Text(this.message).fontColor('#ffd7a8') }
      }
    }.width(this.form ? '100%' : 'auto').constraintSize({maxWidth:'100%',maxHeight:'85%'})
      .backgroundColor('#202e40').borderRadius(8).position({x:0,y:this.toolbarInset})
  }
}
