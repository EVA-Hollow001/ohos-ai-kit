import { webview } from '@kit.ArkWeb';
import { pasteboard } from '@kit.BasicServicesKit';
import { preferences } from '@kit.ArkData';
import { common, ConfigurationConstant } from '@kit.AbilityKit';
import { window } from '@kit.ArkUI';
import { BridgeExecResult, BridgeInfo, OhosBridgeClient, OhosBridgeSession } from '../sdk/OhosBridgeClient';

const PREF_NAME: string = 'ohos_ai_kit_cfg';
const MAX_TERM_CHARS: number = 131072;

class ThemePalette {
  bg: string;
  sidebar: string;
  surface: string;
  surface2: string;
  inset: string;
  line: string;
  accent: string;
  accentInk: string;
  accentSoft: string;
  accentLine: string;
  text: string;
  text2: string;
  muted: string;
  warn: string;
  warnSoft: string;
  warnLine: string;
  danger: string;
  dangerSoft: string;
  termBg: string;
  termFg: string;
  chartGrid: string;

  constructor(
    bg: string, sidebar: string, surface: string, surface2: string, inset: string, line: string,
    accent: string, accentInk: string, accentSoft: string, accentLine: string,
    text: string, text2: string, muted: string,
    warn: string, warnSoft: string, warnLine: string,
    danger: string, dangerSoft: string,
    termBg: string, termFg: string, chartGrid: string
  ) {
    this.bg = bg;
    this.sidebar = sidebar;
    this.surface = surface;
    this.surface2 = surface2;
    this.inset = inset;
    this.line = line;
    this.accent = accent;
    this.accentInk = accentInk;
    this.accentSoft = accentSoft;
    this.accentLine = accentLine;
    this.text = text;
    this.text2 = text2;
    this.muted = muted;
    this.warn = warn;
    this.warnSoft = warnSoft;
    this.warnLine = warnLine;
    this.danger = danger;
    this.dangerSoft = dangerSoft;
    this.termBg = termBg;
    this.termFg = termFg;
    this.chartGrid = chartGrid;
  }
}

const DARK_PALETTE: ThemePalette = new ThemePalette(
  '#0F0F11', '#0F0F11', '#161619', '#1E1E22', '#111114', '#26262B',
  '#34B76B', '#111113', '#16261D', '#234F36',
  '#F2F2F4', '#9E9EA7', '#6C6C75',
  '#F59E0B', '#282012', '#523D17',
  '#F87171', '#2B1819',
  '#111114', '#F2F2F4', 'rgba(255,255,255,0.06)'
);

const LIGHT_PALETTE: ThemePalette = new ThemePalette(
  '#F1F1F3', '#F1F1F3', '#FFFFFF', '#F4F4F6', '#F8F8FA', '#E4E4E8',
  '#1F9453', '#FFFFFF', '#ECF7F0', '#BCE4CB',
  '#17171A', '#52525B', '#8A8A93',
  '#B45309', '#FFFBEB', '#FDE68A',
  '#DC2626', '#FEF2F2',
  '#F8F8FA', '#17171A', 'rgba(0,0,0,0.05)'
);

class NavDef {
  id: number;
  label: string;
  shortLabel: string;
  code: string;
  constructor(id: number, label: string, shortLabel: string, code: string) {
    this.id = id;
    this.label = label;
    this.shortLabel = shortLabel;
    this.code = code;
  }
}

class CmdHistItem {
  id: number;
  cmd: string;
  args: string[];
  cwd: string;
  exitCode: number;
  rttMs: number;
  label: string;
  constructor(id: number, cmd: string, args: string[], cwd: string, exitCode: number, rttMs: number) {
    this.id = id;
    this.cmd = cmd;
    this.args = args;
    this.cwd = cwd;
    this.exitCode = exitCode;
    this.rttMs = rttMs;
    this.label = args.length > 0 ? `${cmd} ${args.join(' ')}` : cmd;
  }
}

@Entry
@Component
struct Index {
  @StorageProp('systemIsDark') @Watch('onSystemDarkChange') systemIsDark: boolean = true;
  @StorageProp('topSafeVp') topSafeVp: number = 0;
  @StorageProp('bottomSafeVp') bottomSafeVp: number = 0;

  @State currentTab: number = 0;
  @State breakpoint: string = 'lg'; // 'sm' (<600), 'md' (600..839), 'lg' (>=840)
  @State themeMode: string = 'system'; // 'system' | 'dark' | 'light'
  @State showConfig: boolean = false;

  @State host: string = '127.0.0.1';
  @State portText: string = '19380';
  @State bridgeToken: string = '';
  @State webUrl: string = 'http://127.0.0.1:19381/';
  @State uiToken: string = '';
  @State loadedWebUrl: string = 'http://127.0.0.1:19381/';
  @State webProgress: number = 0;
  @State webLoading: boolean = false;
  @State webErrorMsg: string = '';

  @State statusOk: boolean = false;
  @State statusLabel: string = '待机';
  @State heroTitle: string = '等待探测本机桥接守护';
  @State isProbing: boolean = false;
  @State lastRtt: number = -1;
  @State avgRtt: number = -1;
  @State rttSamples: number[] = [];
  @State allowlistItems: string[] = ['__ping', '__info', 'agy', 'traecli'];
  @State sigsysEnabled: boolean = false;
  @State serverVer: string = '-';
  @State serverHome: string = '-';
  @State infoSummary: string = '点击「探测」执行 __ping + __info 握手。';

  @State cmdName: string = '__ping';
  @State cmdArgs: string = '';
  @State cmdCwd: string = '';
  @State cmdOut: string = '$ 准备就绪，点击快捷芯片或输入命令。';
  @State cmdExitOk: boolean = true;
  @State cmdExitLabel: string = '';
  @State isExecuting: boolean = false;
  @State cmdHistory: CmdHistItem[] = [];
  @State toastTip: string = '';

  private nextHistId: number = 1;
  private activeSession: OhosBridgeSession | null = null;
  private tipTimerId: number = -1;
  private webCtrl: webview.WebviewController = new webview.WebviewController();
  private chartCtx: CanvasRenderingContext2D = new CanvasRenderingContext2D(new RenderingContextSettings(true));
  private navItems: NavDef[] = [
    new NavDef(0, '总览', '总览', '01'),
    new NavDef(1, '控制台', '终端', '02'),
    new NavDef(2, 'Web 工具台', 'Web', '03'),
    new NavDef(3, '速查合规', '速查', '04')
  ];
  private quickCommands: string[] = [
    'sh ./scripts/install-hishell.sh',
    'ohos-bridge-start --sigsys',
    'ohos-bridge-stop',
    'ohos-ui start',
    'ohos-ui stop',
    'ohos-check --sigsys-test',
    'ohos-check --report',
    'ohos-elf-audit --dir ~/.local/bin',
    'ohos-run --jitless node -v'
  ];

  private isDarkNow(): boolean {
    if (this.themeMode === 'dark') {
      return true;
    }
    if (this.themeMode === 'light') {
      return false;
    }
    return this.systemIsDark;
  }

  private pal(): ThemePalette {
    return this.isDarkNow() ? DARK_PALETTE : LIGHT_PALETTE;
  }

  private themeLabel(): string {
    if (this.themeMode === 'dark') {
      return '暗夜';
    }
    if (this.themeMode === 'light') {
      return '浅色';
    }
    return '跟随系统';
  }

  private syncAppColorMode(): void {
    const isDark: boolean = this.isDarkNow();
    AppStorage.setOrCreate('themeModeOverride', this.themeMode);
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const mode: ConfigurationConstant.ColorMode = this.themeMode === 'dark'
        ? ConfigurationConstant.ColorMode.COLOR_MODE_DARK
        : (this.themeMode === 'light'
          ? ConfigurationConstant.ColorMode.COLOR_MODE_LIGHT
          : ConfigurationConstant.ColorMode.COLOR_MODE_NOT_SET);
      ctx.getApplicationContext().setColorMode(mode);
      window.getLastWindow(ctx).then((win: window.Window) => {
        try {
          win.setWindowBackgroundColor(isDark ? '#0F0F11' : '#F1F1F3');
        } catch (_e) {
          // ignore
        }
      }).catch(() => {
        // ignore
      });
    } catch (_e) {
      // ignore
    }
  }

  private onSystemDarkChange(): void {
    if (this.themeMode === 'system') {
      this.drawRttChart();
    }
  }

  private parseValidPort(): number {
    const raw: string = this.portText.trim();
    if (!/^[0-9]+$/.test(raw)) {
      return -1;
    }
    const p: number = parseInt(raw, 10);
    if (isNaN(p) || p < 1 || p > 65535) {
      return -1;
    }
    return p;
  }

  aboutToAppear(): void {
    this.loadPrefs();
  }

  aboutToDisappear(): void {
    if (this.tipTimerId >= 0) {
      clearTimeout(this.tipTimerId);
      this.tipTimerId = -1;
    }
    if (this.activeSession !== null) {
      this.activeSession.sendSignal(15).catch(() => {
        // ignore interrupt error during teardown
      });
      this.activeSession = null;
    }
  }

  private async loadPrefs(): Promise<void> {
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const store = await preferences.getPreferences(ctx, PREF_NAME);
      this.host = (await store.get('host', '127.0.0.1')) as string;
      this.portText = (await store.get('portText', '19380')) as string;
      this.bridgeToken = (await store.get('bridgeToken', '')) as string;
      this.webUrl = (await store.get('webUrl', 'http://127.0.0.1:19381/')) as string;
      this.uiToken = (await store.get('uiToken', '')) as string;
      this.themeMode = (await store.get('themeMode', 'system')) as string;
      this.loadedWebUrl = this.computeEffectiveWebUrl();
      this.syncAppColorMode();
      this.drawRttChart();
    } catch (_e) {
      // ignore
    }
  }

  private async persistPrefs(silent: boolean): Promise<void> {
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const store = await preferences.getPreferences(ctx, PREF_NAME);
      await store.put('host', this.host);
      await store.put('portText', this.portText);
      await store.put('bridgeToken', this.bridgeToken);
      await store.put('webUrl', this.webUrl);
      await store.put('uiToken', this.uiToken);
      await store.put('themeMode', this.themeMode);
      await store.flush();
      if (!silent) {
        this.showTip('连接配置已保存');
        this.showConfig = false;
      }
    } catch (_e) {
      if (!silent) {
        this.showTip('保存失败');
      }
    }
  }

  private async savePrefs(): Promise<void> {
    if (this.parseValidPort() < 0) {
      this.showTip('端口必须是 1~65535 的整数');
      return;
    }
    await this.persistPrefs(false);
  }

  private async cycleTheme(): Promise<void> {
    if (this.themeMode === 'system') {
      this.themeMode = 'dark';
    } else if (this.themeMode === 'dark') {
      this.themeMode = 'light';
    } else {
      this.themeMode = 'system';
    }
    this.syncAppColorMode();
    this.drawRttChart();
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const store = await preferences.getPreferences(ctx, PREF_NAME);
      await store.put('themeMode', this.themeMode);
      await store.flush();
    } catch (_e) {
      // ignore
    }
    this.showTip(`主题：${this.themeLabel()}`);
  }

  private showTip(msg: string): void {
    try {
      this.getUIContext().getPromptAction().showToast({ message: msg, duration: 1800 });
      return;
    } catch (_e) {
      // fallback to inline tip
    }
    this.toastTip = msg;
    if (this.tipTimerId >= 0) {
      clearTimeout(this.tipTimerId);
    }
    this.tipTimerId = setTimeout(() => {
      if (this.toastTip === msg) {
        this.toastTip = '';
      }
      this.tipTimerId = -1;
    }, 2000);
  }

  private buildClient(port: number): OhosBridgeClient {
    return new OhosBridgeClient({
      host: this.host.trim() || '127.0.0.1',
      port: port,
      token: this.bridgeToken.trim()
    });
  }

  private async saveAndProbe(): Promise<void> {
    if (this.parseValidPort() < 0) {
      this.showTip('端口必须是 1~65535 的整数');
      return;
    }
    await this.persistPrefs(false);
    await this.handleProbe();
  }

  private clearRtt(): void {
    this.rttSamples = [];
    this.lastRtt = -1;
    this.avgRtt = -1;
    this.drawRttChart();
  }

  private pushRtt(ms: number): void {
    const next: number[] = this.rttSamples.slice();
    next.push(ms);
    if (next.length > 12) {
      next.shift();
    }
    this.rttSamples = next;
    this.lastRtt = ms;
    let sum: number = 0;
    for (let i = 0; i < next.length; i++) {
      sum += next[i];
    }
    this.avgRtt = Math.round((sum / next.length) * 10) / 10;
    this.drawRttChart();
  }

  private drawRttChart(): void {
    const isDark: boolean = this.isDarkNow();
    const p: ThemePalette = this.pal();
    const ctx = this.chartCtx;
    const w: number = ctx.width;
    const h: number = ctx.height;
    if (w <= 0 || h <= 0) {
      return;
    }
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = p.termBg;
    ctx.fillRect(0, 0, w, h);

    const barCount: number = 20;
    const padX: number = 14;
    const padTop: number = 22;
    const padBot: number = 22;
    const usableW: number = Math.max(w - padX * 2, 1);
    const usableH: number = Math.max(h - padTop - padBot, 1);
    const step: number = usableW / barCount;
    const barW: number = Math.min(Math.max(step * 0.42, 3), 5);

    const data: number[] = this.rttSamples;
    const barMuted: string = isDark ? 'rgba(255,255,255,0.16)' : 'rgba(0,0,0,0.14)';
    const barActive: string = isDark ? '#F2F2F4' : '#18181B';

    if (data.length === 0) {
      ctx.fillStyle = barMuted;
      for (let i = 0; i < barCount; i++) {
        const bx: number = padX + i * step + (step - barW) / 2;
        ctx.fillRect(bx, h - padBot - 4, barW, 4);
      }
      ctx.fillStyle = p.muted;
      ctx.font = '10px monospace';
      ctx.fillText('waiting for samples', padX, h - 6);
      return;
    }

    const tail: number[] = data.length > barCount ? data.slice(data.length - barCount) : data.slice();
    let maxVal: number = 1;
    let minVal: number = tail[0];
    let sumVal: number = 0;
    for (let i = 0; i < tail.length; i++) {
      if (tail[i] > maxVal) {
        maxVal = tail[i];
      }
      if (tail[i] < minVal) {
        minVal = tail[i];
      }
      sumVal += tail[i];
    }
    const padded: number[] = [];
    while (padded.length + tail.length < barCount) {
      padded.push(tail[0]);
    }
    for (let i = 0; i < tail.length; i++) {
      padded.push(tail[i]);
    }

    for (let i = 0; i < barCount; i++) {
      const ratio: number = padded[i] / (maxVal * 1.1);
      const bh: number = Math.max(Math.round(ratio * usableH), 4);
      const bx: number = padX + i * step + (step - barW) / 2;
      const by: number = h - padBot - bh;
      ctx.fillStyle = (i === barCount - 1) ? barActive : barMuted;
      ctx.fillRect(bx, by, barW, bh);
    }

    const avgVal: number = Math.round((sumVal / tail.length) * 100) / 100;
    ctx.fillStyle = p.muted;
    ctx.font = '10px monospace';
    ctx.fillText(`${Math.round(minVal * 10) / 10} - ${Math.round(maxVal * 10) / 10} ms · avg ${avgVal}`, padX, h - 6);
  }

  private async handleProbe(): Promise<void> {
    if (this.isProbing) {
      return;
    }
    const validPort: number = this.parseValidPort();
    if (validPort < 0) {
      this.showTip('端口必须是 1~65535 的整数');
      return;
    }
    this.isProbing = true;
    this.statusLabel = '探测中';
    this.heroTitle = '正在握手本机回环...';
    try {
      const client: OhosBridgeClient = this.buildClient(validPort);
      const pingRes: BridgeExecResult = await client.ping();
      if (pingRes.exitCode === 0) {
        this.statusOk = true;
        this.statusLabel = '在线';
        this.heroTitle = '跨沙箱桥接已连通';
        this.pushRtt(pingRes.rttMs);
        try {
          const inf: BridgeInfo = await client.info();
          this.serverVer = inf.version;
          this.sigsysEnabled = inf.sigsys_enabled;
          this.serverHome = inf.home;
          const items: string[] = ['__ping', '__info'];
          const raw: string[] = inf.allowlist.split(',');
          for (let i = 0; i < raw.length; i++) {
            const c: string = raw[i].trim();
            if (c.length > 0 && items.indexOf(c) < 0) {
              items.push(c);
            }
          }
          this.allowlistItems = items;
          this.infoSummary = `v${inf.version} · protocol v${inf.protocol} · ${inf.host}:${inf.port}`;
        } catch (_ie) {
          this.infoSummary = pingRes.stdout.trim();
        }
      } else {
        this.statusOk = false;
        this.statusLabel = '鉴权失败';
        this.heroTitle = 'Token 校验未通过';
        this.infoSummary = pingRes.stderr.trim() || `exit=${pingRes.exitCode}`;
      }
    } catch (e) {
      this.statusOk = false;
      this.statusLabel = '离线';
      this.heroTitle = '未检测到本机桥接守护';
      this.infoSummary = (e instanceof Error) ? e.message : String(e);
    } finally {
      this.isProbing = false;
    }
  }

  private async handleExec(): Promise<void> {
    if (this.isExecuting) {
      return;
    }
    const cmd: string = this.cmdName.trim();
    if (cmd.length === 0) {
      this.showTip('请输入命令');
      return;
    }
    const validPort: number = this.parseValidPort();
    if (validPort < 0) {
      this.showTip('端口必须是 1~65535 的整数');
      return;
    }
    this.isExecuting = true;
    this.cmdOut = `$ ${cmd}\n执行中...`;
    this.cmdExitLabel = '';
    const args: string[] = [];
    const lines: string[] = this.cmdArgs.split('\n');
    for (let i = 0; i < lines.length; i++) {
      const s: string = lines[i].trim();
      if (s.length > 0) {
        args.push(s);
      }
    }
    try {
      const client: OhosBridgeClient = this.buildClient(validPort);
      let live: string = '';
      let truncated: boolean = false;
      const appendLive = (chunk: string): void => {
        live += chunk;
        if (live.length > MAX_TERM_CHARS) {
          live = live.slice(live.length - MAX_TERM_CHARS);
          truncated = true;
        }
        this.cmdOut = truncated
          ? `$ ${cmd}\n[...早期输出已截断，仅展示最近 128 KB...]\n${live}`
          : `$ ${cmd}\n${live}`;
      };
      const res: BridgeExecResult = await client.exec(cmd, args, {
        cwd: this.cmdCwd.trim(),
        onSession: (sess: OhosBridgeSession) => {
          this.activeSession = sess;
        },
        onStdout: (chunk: string) => {
          appendLive(chunk);
        },
        onStderr: (chunk: string) => {
          appendLive(chunk);
        }
      });
      if (live.length === 0) {
        this.cmdOut = `$ ${cmd}\n${(res.stdout + (res.stderr ? '\n[stderr]\n' + res.stderr : '')).trim() || '(无输出)'}`;
      }
      this.cmdExitOk = res.exitCode === 0;
      this.cmdExitLabel = res.signal > 0 ? `sig=${res.signal} · ${res.rttMs}ms` : `exit=${res.exitCode} · ${res.rttMs}ms`;
      const hist: CmdHistItem[] = this.cmdHistory.slice();
      hist.unshift(new CmdHistItem(this.nextHistId++, cmd, args.slice(), this.cmdCwd.trim(), res.exitCode, res.rttMs));
      if (hist.length > 8) {
        hist.pop();
      }
      this.cmdHistory = hist;
    } catch (e) {
      this.cmdExitOk = false;
      this.cmdExitLabel = 'ERROR';
      this.cmdOut = `$ ${cmd}\nERROR: ${(e instanceof Error) ? e.message : String(e)}`;
    } finally {
      this.activeSession = null;
      this.isExecuting = false;
    }
  }

  private async handleInterrupt(): Promise<void> {
    if (this.activeSession === null) {
      return;
    }
    try {
      await this.activeSession.sendSignal(15);
      this.showTip('已发送 SIGTERM (15)');
    } catch (_e) {
      this.showTip('发送中断信号失败');
    }
  }

  private copyText(text: string): void {
    try {
      const data: pasteboard.PasteData = pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, text);
      pasteboard.getSystemPasteboard().setDataSync(data);
      this.showTip('已复制');
    } catch (_e) {
      this.showTip('复制失败');
    }
  }

  private computeEffectiveWebUrl(): string {
    const base: string = this.webUrl.trim() || 'http://127.0.0.1:19381/';
    const tok: string = this.uiToken.trim();
    if (tok.length === 0) {
      return base;
    }
    const sep: string = base.indexOf('?') >= 0 ? '&' : '?';
    return `${base}${sep}token=${encodeURIComponent(tok)}`;
  }

  private triggerWebLoad(): void {
    const rawUrl: string = this.webUrl.trim() || 'http://127.0.0.1:19381/';
    if (rawUrl.indexOf('http://') !== 0 && rawUrl.indexOf('https://') !== 0) {
      this.showTip('Web 地址必须以 http:// 或 https:// 开头');
      return;
    }
    this.webUrl = rawUrl;
    this.persistPrefs(true);
    const target: string = this.computeEffectiveWebUrl();
    this.webErrorMsg = '';
    this.loadedWebUrl = target;
    try {
      this.webCtrl.loadUrl(target);
    } catch (_e) {
      this.webErrorMsg = 'Web 引擎尚未就绪，请重试';
    }
  }

  @Builder
  OverviewView() {
    Scroll() {
      Column({ space: 14 }) {
        // Hero Card
        Flex({ wrap: FlexWrap.Wrap, justifyContent: FlexAlign.SpaceBetween, alignItems: ItemAlign.Center }) {
          Column({ space: 6 }) {
            Row({ space: 6 }) {
              Circle({ width: 6, height: 6 }).fill(this.statusOk ? this.pal().accent : this.pal().warn)
              Text(this.statusLabel).fontSize(12).fontColor(this.statusOk ? this.pal().accent : this.pal().warn)
              Text((this.host.trim() || '127.0.0.1') + ':' + this.portText).fontSize(12).fontFamily('monospace').fontColor(this.pal().muted)
            }
            Text(this.heroTitle).fontSize(this.breakpoint === 'sm' ? 18 : 20).fontWeight(FontWeight.Bold).fontColor(this.pal().text)
            Text(this.infoSummary).fontSize(12).fontFamily('monospace').fontColor(this.pal().muted).maxLines(2)
          }.alignItems(HorizontalAlign.Start).margin({ bottom: 8, right: 12 })

          Row({ space: 8 }) {
            Button(this.isProbing ? '探测中...' : '探测').fontSize(13).fontWeight(FontWeight.Medium)
              .backgroundColor(this.pal().text).fontColor(this.pal().surface)
              .enabled(!this.isProbing)
              .borderRadius(8).padding({ left: 16, right: 16, top: 9, bottom: 9 })
              .hoverEffect(HoverEffect.Highlight)
              .onClick(() => { this.handleProbe(); })
            Button(this.showConfig ? '收起配置' : '连接配置').fontSize(13)
              .backgroundColor(this.pal().surface2).fontColor(this.pal().text)
              .border({ width: 1, color: this.pal().line, radius: 8 })
              .padding({ left: 12, right: 12, top: 9, bottom: 9 })
              .hoverEffect(HoverEffect.Highlight)
              .onClick(() => { this.showConfig = !this.showConfig; })
          }
        }
        .width('100%')
        .padding(18)
        .backgroundColor(this.pal().surface)
        .border({ width: 1, color: this.pal().line, radius: 10 })

        // Collapsible connection config
        if (this.showConfig) {
          Column({ space: 10 }) {
            Text('连接参数（仅存于本应用私有沙箱偏好）').fontSize(13).fontWeight(FontWeight.Bold).fontColor(this.pal().text)
            Row({ space: 10 }) {
              TextInput({ text: this.host, placeholder: '127.0.0.1' }).layoutWeight(2)
                .backgroundColor(this.pal().inset).fontColor(this.pal().text).placeholderColor(this.pal().muted)
                .onChange((v: string) => { this.host = v; })
              TextInput({ text: this.portText, placeholder: '19380' }).layoutWeight(1)
                .backgroundColor(this.pal().inset).fontColor(this.pal().text).placeholderColor(this.pal().muted)
                .onChange((v: string) => { this.portText = v; })
            }.width('100%')
            TextInput({ text: this.bridgeToken, placeholder: '~/.local/share/ohos-cli-bridge.token' })
              .type(InputType.Password).width('100%')
              .backgroundColor(this.pal().inset).fontColor(this.pal().text).placeholderColor(this.pal().muted)
              .onChange((v: string) => { this.bridgeToken = v; })
            Row({ space: 10 }) {
              Button('保存并探测').backgroundColor(this.pal().text).fontColor(this.pal().surface)
                .borderRadius(8)
                .hoverEffect(HoverEffect.Highlight)
                .onClick(() => { this.saveAndProbe(); })
              Button('保存并收起').backgroundColor(this.pal().accentSoft).fontColor(this.pal().accent)
                .border({ width: 1, color: this.pal().accentLine, radius: 8 })
                .hoverEffect(HoverEffect.Highlight)
                .onClick(() => { this.savePrefs(); })
            }.width('100%')
          }
          .alignItems(HorizontalAlign.Start)
          .width('100%').padding(18)
          .backgroundColor(this.pal().surface).border({ width: 1, color: this.pal().line, radius: 12 })
        }

        // RTT Chart + Capabilities Row
        Flex({ wrap: FlexWrap.Wrap, justifyContent: FlexAlign.SpaceBetween }) {
          Column({ space: 10 }) {
            Row() {
              Column({ space: 2 }) {
                Text('回环 RTT 延迟曲线').fontSize(13).fontWeight(FontWeight.Bold).fontColor(this.pal().text)
                Text(this.lastRtt >= 0 ? `最新 ${this.lastRtt}ms · 均值 ${this.avgRtt}ms` : '多次点击探测绘制曲线')
                  .fontSize(11).fontFamily('monospace').fontColor(this.pal().muted)
              }.alignItems(HorizontalAlign.Start)
              Blank()
              Row({ space: 8 }) {
                if (this.rttSamples.length > 0) {
                  Button('清空').fontSize(10.5).backgroundColor(this.pal().surface2).fontColor(this.pal().muted)
                    .border({ width: 1, color: this.pal().line, radius: 6 })
                    .padding({ left: 8, right: 8, top: 3, bottom: 3 })
                    .hoverEffect(HoverEffect.Highlight)
                    .onClick(() => { this.clearRtt(); })
                }
                Text(this.lastRtt >= 0 ? `${this.lastRtt}ms` : '--')
                  .fontSize(18).fontWeight(FontWeight.Bold).fontFamily('monospace').fontColor(this.pal().accent)
              }
            }.width('100%')

            Canvas(this.chartCtx)
              .width('100%')
              .height(118)
              .backgroundColor(this.pal().termBg)
              .border({ width: 1, color: this.pal().line, radius: 8 })
              .onReady(() => { this.drawRttChart(); })
              .onAreaChange(() => { this.drawRttChart(); })
          }
          .alignItems(HorizontalAlign.Start)
          .width(this.breakpoint === 'lg' ? '56%' : '100%')
          .padding(18)
          .margin({ bottom: 12 })
          .backgroundColor(this.pal().surface)
          .border({ width: 1, color: this.pal().line, radius: 10 })

          Column({ space: 10 }) {
            Row() {
              Text('服务端能力与白名单').fontSize(13).fontWeight(FontWeight.Bold).fontColor(this.pal().text)
              Blank()
              Row({ space: 6 }) {
                Circle({ width: 6, height: 6 }).fill(this.sigsysEnabled ? this.pal().accent : this.pal().muted)
                Text(this.sigsysEnabled ? 'SIGSYS 已启用' : 'SIGSYS 未启用')
                  .fontSize(12).fontColor(this.sigsysEnabled ? this.pal().accent : this.pal().muted)
              }
            }.width('100%')

            Text(`版本: ${this.serverVer}  ·  目录: ${this.serverHome}`).fontSize(11).fontFamily('monospace').fontColor(this.pal().muted)

            Flex({ wrap: FlexWrap.Wrap }) {
              ForEach(this.allowlistItems, (cmd: string) => {
                Button(cmd).fontSize(12).fontFamily('monospace')
                  .backgroundColor(cmd.indexOf('__') === 0 ? this.pal().accentSoft : this.pal().inset)
                  .fontColor(cmd.indexOf('__') === 0 ? this.pal().accent : this.pal().text2)
                  .border({ width: 1, color: cmd.indexOf('__') === 0 ? this.pal().accentLine : this.pal().line, radius: 8 })
                  .margin({ right: 8, bottom: 8 })
                  .padding({ left: 10, right: 10, top: 5, bottom: 5 })
                  .hoverEffect(HoverEffect.Highlight)
                  .onClick(() => {
                    this.cmdName = cmd;
                    this.cmdArgs = '';
                    this.currentTab = 1;
                    this.handleExec();
                  })
              }, (item: string) => item)
            }.width('100%')
          }
          .alignItems(HorizontalAlign.Start)
          .width(this.breakpoint === 'lg' ? '42%' : '100%')
          .padding(18)
          .margin({ bottom: 12 })
          .backgroundColor(this.pal().surface)
          .border({ width: 1, color: this.pal().line, radius: 10 })
        }.width('100%')
      }.padding({ left: 16, right: 16, top: 16, bottom: 20 })
    }.height('100%').align(Alignment.Top)
  }

  @Builder
  ConsoleView() {
    Scroll() {
      Column({ space: 14 }) {
        Column({ space: 10 }) {
          Row() {
            Text('白名单控制台').fontSize(13.5).fontWeight(FontWeight.Bold).fontColor(this.pal().text)
            Blank()
            if (this.cmdExitLabel.length > 0) {
              Text(this.cmdExitLabel).fontSize(11).fontFamily('monospace')
                .fontColor(this.cmdExitOk ? this.pal().accent : this.pal().danger)
                .padding({ left: 8, right: 8, top: 2, bottom: 2 })
                .backgroundColor(this.cmdExitOk ? this.pal().accentSoft : this.pal().dangerSoft)
                .border({ width: 1, color: this.cmdExitOk ? this.pal().accentLine : this.pal().danger, radius: 6 })
            }
          }.width('100%')

          Flex({ wrap: FlexWrap.Wrap }) {
            ForEach(this.allowlistItems, (cmd: string) => {
              Button(cmd).fontSize(11.5).fontFamily('monospace')
                .backgroundColor(this.pal().inset).fontColor(this.pal().text2)
                .border({ width: 1, color: this.pal().line, radius: 6 })
                .margin({ right: 7, bottom: 7 })
                .padding({ left: 10, right: 10, top: 4, bottom: 4 })
                .hoverEffect(HoverEffect.Highlight)
                .onClick(() => { this.cmdName = cmd; })
            }, (item: string) => item)
          }.width('100%')

          Row({ space: 10 }) {
            TextInput({ text: this.cmdName, placeholder: '命令名' }).layoutWeight(1)
              .backgroundColor(this.pal().inset).fontColor(this.pal().text).placeholderColor(this.pal().muted)
              .onChange((v: string) => { this.cmdName = v; })
            TextInput({ text: this.cmdCwd, placeholder: '工作目录（可选）' }).layoutWeight(2)
              .backgroundColor(this.pal().inset).fontColor(this.pal().text).placeholderColor(this.pal().muted)
              .onChange((v: string) => { this.cmdCwd = v; })
            if (this.isExecuting) {
              Button('中断 SIGTERM').backgroundColor(this.pal().danger).fontColor('#FFFFFF').borderRadius(8)
                .padding({ left: 14, right: 14, top: 8, bottom: 8 })
                .hoverEffect(HoverEffect.Highlight)
                .onClick(() => { this.handleInterrupt(); })
            } else {
              Button('执行').backgroundColor(this.pal().text).fontColor(this.pal().surface).borderRadius(8)
                .padding({ left: 18, right: 18, top: 8, bottom: 8 })
                .hoverEffect(HoverEffect.Highlight)
                .onClick(() => { this.handleExec(); })
            }
          }.width('100%')

          TextArea({ text: this.cmdArgs, placeholder: '参数（每行一个，可选）' })
            .width('100%').height(72).backgroundColor(this.pal().inset).fontColor(this.pal().text).placeholderColor(this.pal().muted)
            .onChange((v: string) => { this.cmdArgs = v; })
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%').padding(18).backgroundColor(this.pal().surface).border({ width: 1, color: this.pal().line, radius: 12 })

        Column({ space: 8 }) {
          Row() {
            Text('实时终端输出').fontSize(12).fontColor(this.pal().muted)
            Blank()
            Row({ space: 8 }) {
              Button('复制输出').fontSize(11).backgroundColor(this.pal().surface2).fontColor(this.pal().text2)
                .border({ width: 1, color: this.pal().line, radius: 6 })
                .padding({ left: 9, right: 9, top: 3, bottom: 3 })
                .onClick(() => { this.copyText(this.cmdOut); })
              Button('清屏').fontSize(11).backgroundColor(this.pal().surface2).fontColor(this.pal().text2)
                .border({ width: 1, color: this.pal().line, radius: 6 })
                .padding({ left: 9, right: 9, top: 3, bottom: 3 })
                .onClick(() => {
                  this.cmdOut = '$ 终端已清屏。';
                  this.cmdExitLabel = '';
                })
            }
          }.width('100%')
          Text(this.cmdOut)
            .width('100%').constraintSize({ minHeight: 200 }).padding(14)
            .backgroundColor(this.pal().termBg).border({ width: 1, color: this.pal().line, radius: 8 })
            .fontFamily('monospace').fontSize(12).fontColor(this.pal().termFg)
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%').padding(18).backgroundColor(this.pal().surface).border({ width: 1, color: this.pal().line, radius: 12 })

        if (this.cmdHistory.length > 0) {
          Column({ space: 8 }) {
            Text('最近执行（点击回填原始参数）').fontSize(11.5).fontColor(this.pal().muted)
            Flex({ wrap: FlexWrap.Wrap }) {
              ForEach(this.cmdHistory, (h: CmdHistItem) => {
                Button(`${h.label} (${h.exitCode})`).fontSize(11).fontFamily('monospace')
                  .backgroundColor(this.pal().inset).fontColor(h.exitCode === 0 ? this.pal().text2 : this.pal().danger)
                  .border({ width: 1, color: this.pal().line, radius: 6 })
                  .margin({ right: 6, bottom: 6 })
                  .onClick(() => {
                    this.cmdName = h.cmd;
                    this.cmdArgs = h.args.join('\n');
                    this.cmdCwd = h.cwd;
                  })
              }, (item: CmdHistItem) => String(item.id))
            }.width('100%')
          }
          .alignItems(HorizontalAlign.Start)
          .width('100%').padding(16).backgroundColor(this.pal().surface).border({ width: 1, color: this.pal().line, radius: 12 })
        }
      }.padding({ left: 16, right: 16, top: 16, bottom: 20 })
    }.height('100%').align(Alignment.Top)
  }

  @Builder
  WebViewPanel() {
    Column({ space: 8 }) {
      Row({ space: 8 }) {
        TextInput({ text: this.webUrl, placeholder: 'http://127.0.0.1:19381/' }).layoutWeight(2)
          .backgroundColor(this.pal().inset).fontColor(this.pal().text).placeholderColor(this.pal().muted)
          .onChange((v: string) => { this.webUrl = v; })
        TextInput({ text: this.uiToken, placeholder: 'UI Token' }).type(InputType.Password).layoutWeight(1)
          .backgroundColor(this.pal().inset).fontColor(this.pal().text).placeholderColor(this.pal().muted)
          .onChange((v: string) => { this.uiToken = v; })
        Button('载入').backgroundColor(this.pal().text).fontColor(this.pal().surface).borderRadius(8)
          .hoverEffect(HoverEffect.Highlight)
          .onClick(() => { this.triggerWebLoad(); })
        Button('刷新').backgroundColor(this.pal().surface2).fontColor(this.pal().text)
          .border({ width: 1, color: this.pal().line, radius: 8 })
          .hoverEffect(HoverEffect.Highlight)
          .onClick(() => { this.triggerWebLoad(); })
      }.width('100%').padding({ left: 16, right: 16, top: 12 })

      if (this.webLoading) {
        Progress({ value: this.webProgress, total: 100, type: ProgressType.Linear })
          .width('100%').height(2).color(this.pal().accent)
      }

      Stack() {
        Web({ src: this.loadedWebUrl, controller: this.webCtrl })
          .javaScriptAccess(true)
          .domStorageAccess(true)
          .backgroundColor(this.pal().bg)
          .width('100%')
          .height('100%')
          .onPageBegin(() => {
            this.webLoading = true;
            this.webErrorMsg = '';
          })
          .onProgressChange((ev) => {
            if (ev) {
              this.webProgress = ev.newProgress;
            }
          })
          .onPageEnd(() => {
            this.webLoading = false;
            this.webProgress = 100;
          })
          .onErrorReceive((ev) => {
            try {
              if (ev && ev.request.isMainFrame()) {
                this.webLoading = false;
                this.webErrorMsg = ev.error.getErrorInfo() || '无法连接本机 Web GUI 服务';
              }
            } catch (_e) {
              this.webLoading = false;
              this.webErrorMsg = '无法连接本机 Web GUI 服务';
            }
          })

        if (this.webErrorMsg.length > 0) {
          Column({ space: 12 }) {
            Text('本机 Web GUI 未连接').fontSize(18).fontWeight(FontWeight.Bold).fontColor(this.pal().text)
            Text(this.webErrorMsg).fontSize(12).fontFamily('monospace').fontColor(this.pal().danger)
            Text('请先在 HiShell 中启动 Web 服务，再点击重试：')
              .fontSize(12.5).fontColor(this.pal().muted)
            Row({ space: 10 }) {
              Button('复制 ohos-ui start').backgroundColor(this.pal().accentSoft).fontColor(this.pal().accent)
                .border({ width: 1, color: this.pal().accentLine, radius: 8 })
                .onClick(() => { this.copyText('ohos-ui start'); })
              Button('重试连接').backgroundColor(this.pal().text).fontColor(this.pal().surface).borderRadius(8)
                .onClick(() => { this.triggerWebLoad(); })
            }
          }
          .justifyContent(FlexAlign.Center)
          .alignItems(HorizontalAlign.Center)
          .width('100%')
          .height('100%')
          .padding(24)
          .backgroundColor(this.pal().bg)
        }
      }.layoutWeight(1).width('100%')
    }.height('100%').width('100%')
  }

  @Builder
  GuideView() {
    Scroll() {
      Column({ space: 14 }) {
        Column({ space: 10 }) {
          Text('HiShell 快速部署与运维命令').fontSize(13.5).fontWeight(FontWeight.Bold).fontColor(this.pal().text)
          ForEach(this.quickCommands, (cmd: string) => {
            Row({ space: 10 }) {
              Text(cmd).fontFamily('monospace').fontSize(12).fontColor(this.pal().accent).layoutWeight(1)
              Button('复制').fontSize(12).backgroundColor(this.pal().surface2).fontColor(this.pal().text)
                .border({ width: 1, color: this.pal().line, radius: 6 })
                .hoverEffect(HoverEffect.Highlight)
                .onClick(() => { this.copyText(cmd); })
            }.width('100%').padding(12).backgroundColor(this.pal().inset).border({ width: 1, color: this.pal().line, radius: 8 })
          }, (item: string) => item)
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%').padding(18).backgroundColor(this.pal().surface).border({ width: 1, color: this.pal().line, radius: 12 })

        Column({ space: 8 }) {
          Text('开源与合规声明').fontSize(13.5).fontWeight(FontWeight.Bold).fontColor(this.pal().text)
          Text(
            'ohos-ai-kit v1.0.0 · MIT 协议开源\n' +
            '浅色 / 深色双模自适应 · 一多三断点布局 · 沉浸式避让区 · 2in1 悬停态。\n' +
            '仅声明 INTERNET 与 GET_NETWORK_INFO 两个普通开放权限（零受限 ACL 权限）。\n' +
            '不含任何第三方闭源安装包、账号凭证或额度。\n\n' +
            'GitHub: https://github.com/EVA-Hollow001/ohos-ai-kit'
          ).fontSize(12.5).lineHeight(21).fontColor(this.pal().muted)
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%').padding(18).backgroundColor(this.pal().surface).border({ width: 1, color: this.pal().line, radius: 12 })
      }.padding({ left: 16, right: 16, top: 16, bottom: 20 })
    }.height('100%').align(Alignment.Top)
  }

  @Builder
  ActiveContent() {
    if (this.currentTab === 0) {
      this.OverviewView()
    } else if (this.currentTab === 1) {
      this.ConsoleView()
    } else if (this.currentTab === 2) {
      this.WebViewPanel()
    } else {
      this.GuideView()
    }
  }

  build() {
    Row() {
      if (this.breakpoint === 'lg') {
        // Large (>=840vp): Full Tablet / 2in1 Sidebar
        Column({ space: 18 }) {
          Row({ space: 10 }) {
            Image($r('app.media.icon'))
              .width(34).height(34).borderRadius(8)
              .border({ width: 1, color: this.pal().line })
            Column({ space: 1 }) {
              Text('ohos-ai-kit').fontSize(14).fontWeight(FontWeight.Bold).fontColor(this.pal().text)
              Text('v1.0.0 · ArkTS').fontFamily('monospace').fontSize(10.5).fontColor(this.pal().muted)
            }.alignItems(HorizontalAlign.Start)
          }.width('100%').padding({ left: 6, right: 6 })

          Column({ space: 3 }) {
            ForEach(this.navItems, (item: NavDef) => {
              Row({ space: 10 }) {
                Text(item.label).fontSize(13)
                  .fontWeight(this.currentTab === item.id ? FontWeight.Bold : FontWeight.Normal)
                  .fontColor(this.currentTab === item.id ? this.pal().text : this.pal().text2)
                Blank()
              }
              .width('100%').padding({ left: 12, right: 12, top: 10, bottom: 10 })
              .backgroundColor(this.currentTab === item.id ? this.pal().surface2 : Color.Transparent)
              .border({ width: 1, color: this.currentTab === item.id ? this.pal().line : Color.Transparent, radius: 8 })
              .hoverEffect(HoverEffect.Highlight)
              .onClick(() => { this.currentTab = item.id; })
            }, (item: NavDef) => item.code)
          }.width('100%')

          Blank()
          Column({ space: 4 }) {
            Text('127.0.0.1 Loopback').fontFamily('monospace').fontSize(10.5).fontColor(this.pal().accent)
            Text('MIT · 2 Open Perms').fontFamily('monospace').fontSize(10).fontColor(this.pal().muted)
          }.alignItems(HorizontalAlign.Start).width('100%').padding(8)
        }
        .width(220).height('100%')
        .padding({ left: 12, right: 12, top: this.topSafeVp + 16, bottom: this.bottomSafeVp + 14 })
        .backgroundColor(this.pal().sidebar)
        .border({ width: { right: 1 }, color: this.pal().line })
      } else if (this.breakpoint === 'md') {
        // Medium (600..839vp): Compact foldable / portrait tablet rail
        Column({ space: 14 }) {
          Image($r('app.media.icon'))
            .width(34).height(34).borderRadius(8)
            .border({ width: 1, color: this.pal().line })

          ForEach(this.navItems, (item: NavDef) => {
            Column({ space: 3 }) {
              Text(item.shortLabel).fontSize(11)
                .fontWeight(this.currentTab === item.id ? FontWeight.Bold : FontWeight.Normal)
                .fontColor(this.currentTab === item.id ? this.pal().text : this.pal().text2)
            }
            .width(56).padding({ top: 10, bottom: 10 })
            .backgroundColor(this.currentTab === item.id ? this.pal().surface2 : Color.Transparent)
            .border({ width: 1, color: this.currentTab === item.id ? this.pal().line : Color.Transparent, radius: 8 })
            .hoverEffect(HoverEffect.Highlight)
            .onClick(() => { this.currentTab = item.id; })
          }, (item: NavDef) => item.code)
          Blank()
        }
        .width(76).height('100%')
        .padding({ top: this.topSafeVp + 14, bottom: this.bottomSafeVp + 12 })
        .backgroundColor(this.pal().sidebar)
        .border({ width: { right: 1 }, color: this.pal().line })
      }

      // Main pane
      Column() {
        Row({ space: 8 }) {
          Text(this.breakpoint === 'sm' ? 'ohos-ai-kit' : this.navItems[this.currentTab].label)
            .fontSize(18).fontWeight(FontWeight.Bold).fontColor(this.pal().text)
          Blank()
          if (this.toastTip.length > 0) {
            Text(this.toastTip).fontSize(11.5).fontColor(this.pal().accent)
          }
          Button(this.themeLabel()).fontSize(10.5).fontFamily('monospace')
            .backgroundColor(this.pal().surface2).fontColor(this.pal().text2)
            .border({ width: 1, color: this.pal().line, radius: 6 })
            .padding({ left: 10, right: 10, top: 4, bottom: 4 })
            .hoverEffect(HoverEffect.Highlight)
            .onClick(() => { this.cycleTheme(); })
          Row({ space: 6 }) {
            Circle({ width: 6, height: 6 }).fill(this.statusOk ? this.pal().accent : this.pal().warn)
            Text(this.statusLabel).fontSize(12).fontColor(this.statusOk ? this.pal().accent : this.pal().warn)
          }
        }
        .width('100%').height(58 + this.topSafeVp)
        .padding({ left: 16, right: 16, top: this.topSafeVp })
        .backgroundColor(this.pal().bg)
        .border({ width: { bottom: 1 }, color: this.pal().line })

        Column() {
          this.ActiveContent()
        }.layoutWeight(1).width('100%')

        if (this.breakpoint === 'sm') {
          Row() {
            ForEach(this.navItems, (item: NavDef) => {
              Column({ space: 2 }) {
                Text(item.code).fontFamily('monospace').fontSize(10)
                  .fontColor(this.currentTab === item.id ? this.pal().accent : this.pal().muted)
                Text(item.shortLabel).fontSize(11)
                  .fontColor(this.currentTab === item.id ? this.pal().accent : this.pal().muted)
              }.layoutWeight(1).padding({ top: 8, bottom: 8 })
              .onClick(() => { this.currentTab = item.id; })
            }, (item: NavDef) => item.code)
          }
          .width('100%').height(56 + this.bottomSafeVp)
          .padding({ bottom: this.bottomSafeVp })
          .backgroundColor(this.pal().sidebar)
          .border({ width: { top: 1 }, color: this.pal().line })
        }
      }.layoutWeight(1).height('100%').backgroundColor(this.pal().bg)
    }
    .width('100%').height('100%').backgroundColor(this.pal().bg)
    .onAreaChange((_oldVal: Area, newVal: Area) => {
      const w: number = Number(newVal.width);
      if (!isNaN(w) && w > 0) {
        if (w >= 840) {
          this.breakpoint = 'lg';
        } else if (w >= 600) {
          this.breakpoint = 'md';
        } else {
          this.breakpoint = 'sm';
        }
      }
    })
  }
}
