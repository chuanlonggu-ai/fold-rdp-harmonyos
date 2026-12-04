import { MonitorRect, ScreenSettings, parseScreenSettings } from '../services/VncMonitorWorkspacePolicy';

@Component
export struct VncScreenSettings {
  rect: MonitorRect = {x:0,y:0,w:1,h:1};
  initial: ScreenSettings = {width:0,height:0,scale:0};
  bounds: boolean = false;
  index: number = 0;
  onApply: (r: MonitorRect, value: ScreenSettings) => string = (): string => '';
  onClose: () => void = (): void => {};
  @State private x: string = '';
  @State private y: string = '';
  @State private w: string = '';
  @State private h: string = '';
  @State private zoomText: string = '';
  @State private error: string = '';

  aboutToAppear(): void {
    this.x = this.rect.x.toString();
    this.y = this.rect.y.toString();
    this.w = this.bounds ? this.rect.w.toString() : (this.initial.width > 0 ? this.initial.width.toString() : '');
    this.h = this.bounds ? this.rect.h.toString() : (this.initial.height > 0 ? this.initial.height.toString() : '');
    this.zoomText = this.initial.scale > 0 ? this.initial.scale.toString() : '';
  }

  private save(): void {
    let rect: MonitorRect = this.rect;
    let settings: ScreenSettings = this.initial;
    if (this.bounds) {
      if (![this.x,this.y,this.w,this.h].every((v: string): boolean => /^\d{1,5}$/.test(v))) {
        this.error = '请输入有效的屏幕坐标和尺寸'; return;
      }
      rect = {x:Number(this.x), y:Number(this.y), w:Number(this.w), h:Number(this.h)};
    } else {
      const parsed = parseScreenSettings(this.w, this.h, this.zoomText);
      if (!parsed) { this.error = '宽高请同时填写或留空。每边限 16–8192 像素，总计最多 25,165,824 像素。缩放范围为 50–300%。'; return; }
      settings = parsed;
    }
    this.error = this.onApply(rect, settings);
    if (!this.error) this.onClose();
  }

  @Builder private field(label: string, value: string, hint: string, change: (v: string) => void) {
    Column({space:3}) {
      Text(label).fontSize(13).fontColor('#e3ecf5')
      TextInput({text:value, placeholder:hint}).type(InputType.Number).maxLength(5).height(40).onChange(change)
    }.alignItems(HorizontalAlign.Start).layoutWeight(1)
  }

  build() {
    Scroll() {
      Column({space:10}) {
        Text('屏幕 ' + (this.index+1) + (this.bounds ? ' · 取图区域' : ' · 显示设置')).fontSize(18).fontColor(Color.White)
        if (this.bounds) {
          Row({space:8}) {
            this.field('左边坐标 X',this.x,'0',(v:string):void => { this.x=v; })
            this.field('上边坐标 Y',this.y,'0',(v:string):void => { this.y=v; })
          }
        }
        Row({space:8}) {
          this.field(this.bounds ? '屏幕宽度（px）' : '本地分辨率宽（px）',this.w,'自动',(v:string):void => { this.w=v; })
          this.field(this.bounds ? '屏幕高度（px）' : '本地分辨率高（px）',this.h,'自动',(v:string):void => { this.h=v; })
        }
        if (!this.bounds) {
          Row() { this.field('显示大小（%）',this.zoomText,'适合窗口',(v:string):void => { this.zoomText=v; }) }
          Button('恢复自动分辨率和适合窗口').onClick(():void => { this.w=''; this.h=''; this.zoomText=''; })
        }
        if (this.error) { Text(this.error).fontColor('#ffc59c').fontSize(13) }
        Row({space:8}) {
          Button('取消').onClick(this.onClose)
          Button('应用').onClick(():void => this.save())
        }
      }.width('100%').padding(12).backgroundColor('#243447').borderRadius(12)
    }.width('100%').constraintSize({maxWidth:420,maxHeight:'80%'})
  }
}
