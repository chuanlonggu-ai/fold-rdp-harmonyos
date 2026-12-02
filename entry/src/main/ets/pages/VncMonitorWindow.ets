import { VncMonitorCanvas } from '../components/VncMonitorCanvas';
import { MonitorFeed, getMonitorWindowFeed } from '../services/VncMonitorWorkspacePolicy';

@Entry({useSharedStorage: true})
@Component
struct VncMonitorWindow {
  @LocalStorageProp('monitorFeed') feed: MonitorFeed = {
    session: 0, generation: 0, dw: 0, dh: 0, index: 0, layout: '', readOnly: true,
    rect: {x: 0, y: 0, w: 1, h: 1}
  };
  @State private resolved: MonitorFeed | null = null;
  aboutToAppear(): void {
    const feed = getMonitorWindowFeed(this.getUIContext().getWindowName() ?? '') ?? this.feed;
    if (feed.session > 0) this.resolved = feed;
  }
  build() {
    Stack() {
      if (this.resolved) { VncMonitorCanvas({ feed: this.resolved }) }
      else { Text('窗口未关联到远端会话') }
    }.width('100%').height('100%')
  }
}
