export interface MonitorRect {
  x: number;
  y: number;
  w: number;
  h: number;
}

export interface MonitorFeed {
  session: number;
  generation: number;
  dw: number;
  dh: number;
  rect: MonitorRect;
  index: number;
  readOnly: boolean;
  layout: string;
}

// Apple Screen Sharing may negotiate a different main display at the login window.
export function suggestedMonitorLayout(dw: number, dh: number): string {
  if (dh !== 2270 || (dw !== 8448 && dw !== 8960)) return '';
  const left = dw - 6400;
  return '0,0,' + left + ',' + (left * 9 / 16) + ';' + left + ',0,2560,1600;' +
    (left + 2560) + ',110,3840,2160';
}

export function serializeMonitorRects(rects: MonitorRect[]): string {
  return rects.map((r: MonitorRect): string => [r.x, r.y, r.w, r.h].join(',')).join(';');
}

export function addMonitorCorners(rects: MonitorRect[], first: number[], last: number[]): MonitorRect[] {
  if (rects.length >= 8 || first.length !== 2 || last.length !== 2) return rects;
  const r: MonitorRect = {x: Math.min(first[0], last[0]), y: Math.min(first[1], last[1]),
    w: Math.abs(last[0]-first[0])+1, h: Math.abs(last[1]-first[1])+1};
  if (r.w < 32 || r.h < 32 || rects.some((p: MonitorRect): boolean =>
    p.x < r.x+r.w && r.x < p.x+p.w && p.y < r.y+r.h && r.y < p.y+p.h)) return rects;
  return rects.concat([r]);
}

export function monitorRects(layout: string, dw: number, dh: number): MonitorRect[] {
  if (layout.length > 512) return [];
  const rows = layout.split(';');
  if (rows.length < 2 || rows.length > 8) return [];
  const result: MonitorRect[] = [];
  for (const row of rows) {
    if (!/^\d+,\d+,\d+,\d+$/.test(row)) return [];
    const parts = row.split(',').map((v: string): number => Number(v));
    const rect: MonitorRect = {x: parts[0], y: parts[1], w: parts[2], h: parts[3]};
    if (rect.w <= 0 || rect.h <= 0 || rect.x + rect.w > dw || rect.y + rect.h > dh) return [];
    result.push(rect);
  }
  return result;
}

export function monitorPoint(r: MonitorRect, width: number, height: number, x: number, y: number,
  clampEdge: boolean): number[] {
  const scale = Math.min(width/r.w, height/r.h);
  if (!(scale > 0)) return [];
  const px = Math.floor((x - (width - r.w*scale)/2)/scale);
  const py = Math.floor((y - (height - r.h*scale)/2)/scale);
  if (!clampEdge && (px < 0 || py < 0 || px >= r.w || py >= r.h)) return [];
  return [r.x + Math.min(r.w-1, Math.max(0, px)), r.y + Math.min(r.h-1, Math.max(0, py))];
}

// HarmonyOS creates these subwindows in the owner's Ark runtime. A named
// binding also covers runtimes that give @Entry a fresh LocalStorage.
const monitorWindowFeeds: Map<string, MonitorFeed> = new Map();
export function bindMonitorWindow(name: string, feed: MonitorFeed): void { monitorWindowFeeds.set(name, feed); }
export function unbindMonitorWindow(name: string): void { monitorWindowFeeds.delete(name); }
export function getMonitorWindowFeed(name: string): MonitorFeed | undefined { return monitorWindowFeeds.get(name); }
