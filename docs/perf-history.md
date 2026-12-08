# CLAUDE.md

## Bootstrap
Run `esp-harness manifest --json` to discover all project capabilities.
Do this at the start of every session.

## Development Cycle
- Fast iterate & flash on COM9: `pwsh tools/dev_flash.ps1 -Fast` (auto-reads `port` from `harness.json`, stops bridge, builds, flashes, drains boot log, probes `?stat` & `?hw`).
- Automated real-hardware v8 visual & perf verification: `pwsh tools/verify_v8.ps1` (runs under `with_port.ps1`, verifies no reboot, pushes live `TelemetryHub` `dash usage` + snapshots, tests `dash btn boot` / `dash tap` / `dash tap left`, checks idle `?perf`, and saves 1:1 480×480 captures to `.harness/v8_*.png`).
- Full golden cycle: `esp-harness cycle --port COM9`.

## v8.0 Architecture Additions
- **Hardware persistence (no Wi-Fi)**: `main/hw_rtc.c` (PCF85063 `I2C 0x51`) + `main/persist_store.c` (NVS namespace `dashpers`: timezone, 15-min epoch fallback, 5-day weather `wx_v1`, date-keyed per-agent daily tokens `tok_v1`) + AXP2101 (`0x34`) battery polling in `main/pwr_key.c`. Clock source priority at boot: PCF85063 → ESP32 SysRTC → NVS fallback → `TIME_SRC_NONE`. Host `dash time` calibrates all three.
- **Cross-cutting telemetry (`tools/telemetry/`)**: Pure-stdlib `(mtime, size)`-cached collectors reading native Claude Code, Codex, and Antigravity transcripts + `united-memory` pending queue. Pushed via `UsagePoller` (`dash usage`) and merged into `snapshot_v1()` slots (`model`, `ctx`, `sub`, `asset`).
- **3-Tab × Subpages + CST9217 touch (`main/touch_input.c`, `main/nav_dots.c`, `main/button_router.c`)**: Top 3 dots stay 1:1 aligned under `BOOT` (Agent) / `PWR` (Clock, default boot scene, `offline_clock_min = 1`) / `USER` (Weather). Pressing the same key cycles subpages inside that tab: `BOOT` cycles `dashboard → telemetry(用量) → telemetry(资产) → telemetry(系统) → dashboard` (left dot widens into a teal pill on `telemetry`). Touch: swipe left/right across the 3 tabs; swipe up/down for `dashboard ↔ telemetry`; tap bottom `tokens` footer on `dashboard`/`clock` to jump directly to `telemetry`; tap `用量/资产/系统` tabs directly.
- **Serial note on Windows**: When opening COM9 directly from Python (`pyserial`), always set `ser.dtr = False; ser.rts = False` BEFORE `ser.open()`, otherwise ESP32-S3 USB-Serial/JTAG hard-resets on open.

## Adding Features
- New scene: create `main/scenes/scene_<name>.c`, register in `esp32_agent_dashboard_main.c`
- New command: `console_protocol_register()` -- auto-surfaces in manifest
- New module: `esp-harness add <module>`

## Verification
- `esp-harness screenshot --size 480` -- full-panel capture, 1:1 since
  v7.3 (the panel IS 480x480 — see "Panel geometry" below; `--size 466`
  silently downscales the framebuffer and is what the repo used to
  believe was "full panel"). Safe since v6.4; do NOT settle for 320, it
  hides glyph/alignment bugs.
- `esp-harness verify` -- screenshot + REAL golden diff (v6.4). Creates
  `.harness/golden/<scene>.png` on first run, then fails with exit 50
  and writes a *-diff.png when mean abs channel diff exceeds
  --tolerance (default 1.5, absorbs clock-digit churn). Before v6.4
  it captured a 128px image and unconditionally printed "pass".
- `esp-harness console --cmd "?stat" --json` -- device health. `fps` here
  is REAL since v6.4 (LV_EVENT_RENDER_READY); before that it was a 33 ms
  timer counting itself and reported 30 no matter what.
- `esp-harness console --cmd "?perf" --json` -- render vs flush-wait vs
  dirty-pixel timing, windowed (read-and-reset). Read `frame_ms`, not
  `fps_win`: the window average gets diluted by any idle tail. Companion
  A/B switches: `?bake 0|1` (transition sprite baking), `?refr <ms>`
  (idle-tier refresh period).

## Key Files
- `harness.json` -- project config (board=esp32_s3_touch_amoled_2_16, port=COM9, modules)
- `main/esp32_agent_dashboard_main.c` -- entry point
- `main/scenes/` -- UI scenes (dashboard, weather, clock). Retired,
  sources moved to `attic/` in v6.4 (see attic/README.md) --
  overview + prompt (v5.2; `dash idle` aliases to
  dashboard, `dash prompt` is a no-op ACK; prompt_active must stay
  false forever -- see agent_snapshot_apply.c) and awaiting (v6.0 --
  see below). v6.6: three keys, three views, direct. The physical
  left-to-right order is BOOT, PWR, USER — NOT the naming order — so the
  mapping is BOOT=dashboard, PWR=clock, USER=weather (device-verified
  v7.0 via `dash btn` + scene_trans logs; an earlier revision of this
  file had PWR/USER swapped), and nav_dots at
  25/50/75% of the width mirror the physical keys. Pressing the key for the view you are
  already on flashes a border highlight (scene_flash) instead of
  switching. Replaces the v4 multi-modal scheme (BOOT cycling,
  PWR clock-lock toggle, USER focus cycling); USER's focus cycling
  has no physical key any more. v6.0: the dashboard
  gold pose IS the "your turn" view -- ring + TITLE greeting word
  (8-word rotation for CONTINUE, fixed word for approve/pick/type/
  clarify) + project chip ("cc esp32-agent-dashboard"); the word is
  TITLE(52) in ALL states so it never changes size; the cluster
  ink-centres in the chrome band and glides between its chip/no-chip
  poses (ambient_slide_to). A fresh awaiting RISING edge (gated on
  host alive) PULLS the display to the dashboard, one-shot: keying
  away is final for that round, reconnect re-push re-fires (v4.7
  contract), stale awaiting can't pull while host_lost. There is no
  dedicated takeover page and no dismissal machinery any more.
  Colour follows STATE device-wide, never the page: gold = your move,
  teal = thinking, dim = idle. v5.3: the pet mascot is retired (pet.c
  kept unbuilt) — the breathing pulse ring is the ONE status glyph
  device-wide, colour = state. The panel's single core job: tell the
  user an agent finished its turn — the hook→bridge→snapshot
  (awaiting_kind)→pull-to-dashboard chain is the critical path;
  everything else is ambience.
- `main/ui_type.h` -- THE type scale. All text takes fonts from its five
  tiers (CAPTION 20 / LABEL 26 / BODY 36 / TITLE 52 / HERO 88) via
  ui_type()/ui_type_bold(); raw ui_font(px)/cjk_font(px) are internal to
  ui_type.c. Sized for 0.6-1 m viewing distance on the 2.16" 480x480
  panel -- do NOT introduce ad-hoc pixel sizes or anything
  below CAPTION.
- `tools/claude_buddy_bridge.py` -- host bridge daemon
- `tools/hook_dispatch.py` -- Claude Code hook forwarder

## Panel geometry (v7.3 — MEASURED, replaces a long-standing myth)
The visible area is the WHOLE LVGL space: **480x480, origin (0,0), corner
radius 76**. Edge-hugging elements use `UI_LV_W` directly — no origin
compensation, no safety inset.

ui_screen.h used to assert "LVGL is 480 wide, the panel lights only 466 of
it, origin `a` unknown (bracketed to [1,6])". Every part of that was
wrong; 466 is a spec number nobody had ever checked against LVGL
coordinates (BSP_LCD_H_RES has said 480 all along). It cost two visible
defects: edge elements anchored to a 466 box sat 3 px in on the left/top
but 17 px in on the right/bottom (the "gap on the right and bottom"), and
corner arcs drawn at radius 60 fell inside the bezel's much rounder 76.

Measured with `?vis` (ui_calib.c), which is kept for the next panel batch:
  ?vis 1/2/4/5  edge rulers — bars at 0/3/7/12 px inward on ALL four
                edges were ALL visible, including row/column 0 and 479.
  ?vis 3        corner arcs, one candidate radius per corner. A candidate
                SMALLER than the true radius falls in the region the bezel
                cuts away → invisible; larger → visible with a gap. So the
                smallest complete arc is the answer. Four halvings:
                (60,78] → (72,76] → 76.
Screenshots cannot answer any of this: `?dump` renders the whole 480x480
framebuffer SCALED to the requested size, not a visible-area crop (proven:
LVGL column 465 lands at column 451 of a 466-wide capture = 465*466/480).
Only a human looking at the panel can read these rulers.

Layout followed in v7.4. `SCREEN_W` in every scene and `UI_CONTENT_W`
(410 = 466-2*28) were derived from the same myth, so anything centred by
COMPUTATION sat ~7 px left. Note what was NOT affected: `LV_ALIGN_*_MID`
/`CENTER` elements centre on the parent, so the top clock, the ambient
cluster, nav_dots' middle dot and the status bar were always correct —
only containers placed with `set_pos(0,0)` at width 466 (weather's
wx_grp/strip_grp) and widths computed from it (`ROW_X`, `UI_CONTENT_W`)
were wrong. Measured on 1:1 480 captures, weather 5-day strip ink centre
233.0 → 240.0 (true 239.5); fleet card margins 28/42 → 28/28.
Vertical is DELIBERATELY left as is — a decision, not an oversight.
Content is top-anchored, so the extra 14 px all lands at the bottom
(footer caption ink ends 18 px above the edge where the 466-era design
intended 4). Reviewed on the device and it reads fine; the extra bottom
breathing room is arguably better than the original 4 px squeeze. Do not
"fix" it unasked: it is not a correctness defect, and changing it drags
the whole tuned vertical rhythm with it.

## 机能装饰层 ui_deco (v7.5 静态 → v7.6 编排引擎)
`main/ui_deco.c` — 一层纯装饰的几何标记（四角取景框、结构线、刻度组、
分段条），铺在场景内容【之下】，不承载功能、不吃触摸、不进演员表。
目前只挂在 clock；扩展到别的场景 = 再写一张谱，不动引擎。

- **比例是这套东西的核心约束，不是审美问题**。按 ui_type.h 的视距口径
  推：最小笔画 4 px（低于 1 arcmin 就消失），块状元素特征尺寸 ≥24 px
  （读作"形状"需约 8 arcmin）。参照系 Marathon 在 27"/0.5 m 上的 8 px
  细节 = 12.8 arcmin，在这块屏 @0.8 m 要 **33 px** 才等效 —— **缩放
  4x、密度只有它的 1/20**（480 宽只放得下 15 个元素，它能放 320 个）。
  照抄密度必然糊成灰雾。例外：**线可以细，块不能小**（长条形的检测
  阈值远低于点状，2 px hairline 在 1 m 处仍可见）。
- 机能感来自【分布方差】不是数量：沿结构线聚集 + 大片留白。v7.5 实机
  栽过一次 —— 底部 12 格等宽等距横跨 354 px，读作 progress bar 而非
  刻度尺，砍到 6 格 + 偏置 + 右端另起一组性质相反的静态块才对。
- **运动语法是机械的**，与内容层的 spring 构成复调（"人在用一台机器"）。
  原型分野只有一条：结构元素(BRACKET/LINE)连续【生长】，数据元素
  (BLOCKS/TICKS/GAUGE)离散【点亮】。进度量 p∈[0,1000] 统一表达完成度，
  **出场不需要单独实现** —— p 退回 0 时生长类自末端收回、点亮类自最后
  一格熄灭，后进先出自动成立。
- **持续动效必须跑在 idle 刷新档（66 ms）上**，否则等于把设备永久钉在
  高刷。所以停留期全部是 200 ms 一拍的离散事件，且相位在【暂停期钳住】
  （ph 不变 = 签名不变 = 不失效），只有入场/出场才 hold 高刷。实测静置
  busy_pct 5.1%→5.7%，period_ms 保持 66（没有泄漏高刷档）。
- 失效【按元素】而非整层：每个元素一个 bbox，只有 (p, ph) 变了的才失效。
- 颜色：**无彩色**。设备级契约是"颜色跟随 STATE 不跟随页面"，装饰引入
  第三种彩色就是拿状态契约换视觉。只用主题 text 色 + 明度分层。
- **装饰用【时间维度】表达状态**（v7.8）。不能碰颜色，但节奏是空的：
  `ui_deco_set_pace()` 接 `agent_state_attention()`（2=有人等你 / 1=在跑 /
  0=空闲），改的只是 opa 乘数（180/255/320）与两个周期常数（重锁定
  45/30/12 拍、扫描静默 20/12/4 拍）。零新增形状、零新增 draw call，
  而两档的实机观感差异非常明显。颜色归内容层、节奏归装饰层，两层各说
  各的同一件事。
  · 代价记在这：alert 档静置 render 9.9→15.4 ms（**+55%**），busy_pct
    10.6%→16.2%；但 drawn/overrun/period_ms 全部不变（0 掉帧、仍在 66 ms
    档）。alert 通常只持续到用户抬头看一眼，值这个钱。
  · 测这个要小心：推快照【那一瞬】的 inval 会冲到 23 万 px/帧（姿态切换
    + ambient 簇滑动 + chip 出现），那是一次性事件不是稳态——等 3 s 再
    `?perf` 清窗口，否则会把内容层的账算到装饰头上。
- **`int_free` 随运行时长下降与装饰层无关**（v7.8 定责，此前一直悬着）：
  同一台设备跑 16 次转场，`?deco 0` 时 int_free 33903→32047（约 116 B
  /转场），`?deco 1` 时 32047→32047 一点没降。是转场路径的既有消耗。
  重启即恢复，所以不是硬泄漏；但跌到 ~31 KB 时 `?perf` 会回不全字段
  （trans_bench 报 `KeyError: frame_ms`），长会话里留意一下。
- 调试：`?deco 0|1` A/B、`?deco g <0-255>` 全局 opa 增益（实机扫存在感）、
  `?deco f <ms>` 定格入场包络（入场 0.7 s 而一张 480 截图要 5 s，动态
  过程只能这样验证，同 `?glow`）、`?deco in|out` 手动播一次。
- 转场接入靠 `trans_profile_t.on_intro / on_outro`（v7.6 新增）。自绘图层
  没有可动的对象能当演员——一个对象里装着几十个形状，位移它等于位移
  全屏——所以框架只给"该演了"这个时机，怎么演由图层自己决定。
- **入场必须给演员让路**（v7.6.1，最贵的一课）。三张谱上齐后一次同固件
  背靠背 A/B 测出 render **+10%~+58%**、四行破门，而 `drawn` 反而下降
  ——每帧变贵不是帧数变多。根因不是装饰那 3.7k px 墨迹，是**它被演员的
  大失效区连累**：演员从屏外飞入时失效区可达 400x200，装饰在最底层，
  落在里面的十几个矩形每帧都得重画，每个都是一次 draw-task 创建+调度。
  静置时 AABB 预判挡得住，转场时挡不住。把入场整体推后到演员落座之后
  （`ui_deco_intro` 的 lead = IN_MS），两个昂贵窗口不再重叠 → +23% 封顶。
  **推论：本文件别处那条"稀疏几何 fill 比 blit 便宜"只在失效区小时成立。**
- 拍频要和刷新档【同拍】：入场 66 ms = ui_motion 静止档周期，于是本层
  完全不持有高刷档。之前 hold 高刷（16 ms）却只有 50 ms 一拍，2/3 的
  刷新周期找不到脏区域纯空转——这是 v7.0 那条教训的镜像（当年是动画慢
  于刷新而丢帧）。改完 +23% → **+7%，六行全进门**，还省电。
- 失效粒度按原型分：生长类签名用连续的 p，点亮类用 `p*rn/1000`（只在
  跨格时变）。用 p 当签名会让 6 格元素在 270 ms 入场里失效 8 次而非 6 次。
- **屏幕最外圈约 46 px 属于 ui_glow**（5 层 x step8+width7 + 运动外溢），
  装饰不能进。weather 谱第一版把基线摆在 y=447，实机上整条消失；改到
  插画底(278)与五日条带顶(306)之间那条缝，顺带成了两区的分隔线。
- A/B 要用【同固件背靠背】(`?deco 0` 跑一轮 → `?deco 1` 再跑一轮
  `--compare`)，不要和几天前的 baseline 比：那里面混着别的优化和不同的
  实时天气，曾让我把 +58% 的真回归读成 +0%。两轮之间要留 10 s 以上，
  否则 `?perf` 会来不及回全字段，trans_bench 报 `KeyError: frame_ms`。

### 三张谱的差异化与姿态适配 (v7.7)
- **角标形态是三张谱的身份**，不能共用：它们原本是同一份 8 矩形拷贝，
  三个页面因此像同一张模板。现在按语义分化——clock 是 `L + 分度延伸`
  （精密读数，12 矩形）、dashboard 是 `方括号 [ ]`（数据通道，12 矩形）、
  weather 是 `单臂交替`（最轻、不闭合成框，4 矩形）。矩形数本身就是
  密度声明。
- **姿态掩码** `deco_elem_t.mask`：dashboard 的 ambient/fleet、clock 的
  大钟/推送卡。进退场复用同一套 p 语法，所以换姿态是长出来/收回去。
  · fleet 姿态下中央夹持括号 + 两条侧轴退场——几何上放得下（卡片占
    x28..452，两侧还有 28 px），但四行卡片已填满画面，这是**负空间**
    的决定，不是性能的。
  · clock 推送卡弹出时顶部带（60..71）必须让位：大钟退到顶槽位后 48px
    墨迹落在 61..109，完全重叠。第一版没做区分，实机截图里"00:29"正压
    在分段块中间，当时误读成巧合的好看。
- **`DECO_DEFER`：姿态专属元素不参与转场入场**，等落定后补上。转场演的
  是通用骨架；补充元素跟着涌入既加重最贵的窗口（实测 +23%~+43%、四行
  破门），叙事上也含糊。落定后屏幕静止，它们的失效区只剩自己那一小块，
  AABB 预判重新生效 → **-6%~+12%，六行全进门**。

### 姿态适配、动态几何与验收门 (v7.8)
- **dashboard 有三个姿态不是两个**：PLAIN（无 chip，簇 y160、环墨顶 172）
  / CHIP（awaiting，整簇上移到 y133、环墨顶 145、chip 墨底 ~345）/ FLEET。
  ambient 的两个子姿态布局差 27 px，同一个让位量适配不了两者。
- `deco_elem_t.dy_a / dy_b` = 姿态 A/B 下整组的 y 偏移；`span_slot` = 按
  槽值（千分比）缩放元素进度，就是本层的【动态几何】。后者直接乘进 p，
  于是生长类（弧扫多少角）与点亮类（点到第几格）同时受益。首个用例：
  clock 右下角那条同心弧随分钟生长，一小时扫完——四角看似对称只有一角在动。
- **bbox 存基准位置，失效时按当前姿态平移**。曾按"两姿态并集"存，两条带
  的盒子凭空高 18-26 px，常态每次失效都在为用不到的位置买单（实测
  dashboard->clock render **+30%**）。姿态切换时失效新旧两处即可，那是
  稀疏事件。
- `ui_deco_alert()`：一道强调按入场顺序快速扫过全层。给 attention 升到
  ALERT 那一下用——agent 交还回合是这台面板的唯一职责，装饰不该只是事后
  换个节奏。三个场景都在 tick 里检测上升沿。

### `tools/perf/deco_audit.py` —— 负空间验收门
`& ./tools/with_port.ps1 { python tools/perf/deco_audit.py }`
逐姿态（5 个）截图并量出装饰墨带与内容墨带之间的每一段间距，超限 exit 1。
- **怎么把同色的两层分开**：`?deco 0/1` 各截一张，**相减**即得装饰层的
  纯图像。`?deco` 当初是为 A/B 加的，这里让视觉本身变得可测量。
- 三处校准是踩出来的，改判据前先读懂它们：
  · `CONTENT_TH` 必须低到吃下 fleet 卡片底色（0x1C1814，灰度 ~26），否则
    卡片被滤掉，"上方最近的内容"越过它多算 250 px；
  · `CONTENT_MIN_INK` 必须低到留住呼吸环——它是【描边】，每行只切到两段
    各 ~3 px，而它正是上带下方要让位的对象；
  · 墨带**必须带 x 跨度**：行投影丢掉水平信息，而 dashboard 的上带是与
    顶部时间【同行分列】的，没有 x 重叠检查会把"并排"误报成"距内容 3 px"。
- 外圈 `EDGE_SKIP=46` 掐掉，那是 ui_glow 的地盘，它一直在呼吸。
- 豁免写在 CASES 表里并注明理由（clock 顶带刻意贴顶缘），不要放宽全局阈值。
- 它抓到过我目测漏掉的缺陷：以为时间墨底在 90，实际 107，上带距它只有
  1 px。**目测量不准，让机器量。**
- **任何改设备状态的脚本都必须 `finally` 还原**。本脚本每个姿态要
  `?deco 0` -> 截图 -> `?deco 1` -> 截图，一旦在中间被打断（超时、
  Ctrl+C、主机死机），设备就停在"装饰关闭"——而设备是 USB 供电的，
  主机重启它也不断电，那个状态一直留着，看起来像"装饰丢了"。踩过一次。
- 装饰元素**没有语义就该删**，哪怕它占的是空地：dashboard 曾有左右两条
  侧轴，不夹持任何东西（呼吸环已由中央那对括号夹住），形态又和 clock 的
  侧轴几乎一样——正是三张谱差异化要消除的重复。删掉后 elems 21->17。

### 形状系统 (v7.7)
v7.7 之前整层只有轴对齐矩形，画面里因此只有横竖两个方向。现在
`deco_shape_t.kind` 支持 RECT / LINE（任意角度，`b`>0 走 LVGL 原生虚线）
/ ARC / TRI / DOT / CHEV（人字）/ CROSS（十字或斜叉）/ DIAMOND，参数
复用同一组字段（见 ui_deco.h 的对照表）。
- **能用 rect 表达的形状不要交给 draw_line**：AA 线是这块板上最贵的绘制
  之一（weather 那 30 条线的教训）。`CROSS` 的正十字分支因此走两个轴
  对齐矩形，只有斜叉才真画线；作为对位标记 + 与 × 语义等价，所以谱里
  默认用正十字。
- 虚线的语义是"推断/参考"，weather 的中缝右半段（五日预报侧）用它，
  与左半实线（今日实测）刚好对上——这是本层少见的形状与内容同构处。
- 点缀类形状（人字、十字、菱形、圆环）一律标 `DECO_DEFER`：它们是补充
  不是骨架。
- **看 overrun 不要只看 render_avg**：形状扩到 8 种后 render_avg +11%
  （一行 +16% 踩门），但同次 A/B 的 overrun 总数 140→134、drawn 各行只
  掉 1-3 帧。转场窗口本来每次就有 20-29 次 overrun，此时 render_avg 对
  "每帧多画十几个小形状"异常敏感，却不等价于可感知的掉帧。

各谱的新形状都要有语义理由：
clock 是四角【与面板圆角同心】的弧 + 分钟条的游标三角；dashboard 是上带
的 45° 剖面斜线束 + 基准线左端的端子圆环；weather 是左右【观测弧】+ 中缝
右端的观测圆环。实测成本 +3%~+9%，六行进门。
- **弧的生长扫【角度】不扫半径**。半径是 LVGL 圆角 mask 缓存的键（同
  ui_glow 那条），半径每帧变就是每帧重算 mask。扫角既是视觉需要（像
  雷达）也是性能需要，两者刚好同向。
- 弧的失效盒【必须】走 `lv_draw_arc_get_area()`。按整圆估会得到 2r 见方
  的盒子——一条 r=228 的弧一失效就是大半个屏。
- **大半径 + 小跨度的弧＝视觉上的直线**。r=228 跨 20° 的矢高只有
  `r(1-cosθ/2)=3.5 px`，0.8 m 处完全不可辨，等于付了弧的绘制成本却没换
  到曲率。要读作弧，矢高/弧长得有量级（clock 那条 r=62 跨 50° 是 11%，
  weather 改成圆心推到屏外的 r=70 跨 80° 是 20%）。屏幕边缘摆不下大跨度
  的弧，就把圆心推到屏外、用小半径大角度让它凸进画面。

## Rendering performance (hard-won, do not regress)
- (v7.3) Three reusable facts, found while building the dispersion glow:
  · LVGL's rounded-corner AA coverage cache is keyed on RADIUS ALONE and
    defaults to 4 entries (`lv_draw_sw_mask.c`). Keep animated geometry
    OFF the radius — translation and box-size changes do not change the
    key, so they stay cached; animating the radius itself recomputes
    every corner mask every frame (glow: 37.7 → 31.6 ms just from making
    the radius a per-ring constant). Raising the cache to 16 to "fix"
    the same problem is a MEASURED DEAD END (no effect on transitions or
    on the glow — ledger in sdkconfig.defaults). Stabilise the key, don't
    enlarge the table.
  · `lv_obj_clear_flag(LV_OBJ_FLAG_HIDDEN)` invalidates the WHOLE object.
    For a full-screen overlay that is a full-screen repaint on every
    show (measured `inval_max_px` 230400, render_max ≈48 ms). Keep such
    overlays always-visible and converge them to opa 0 instead.
  · The `lv_obj_enable_style_refresh(false)` batching trick works ONLY
    for properties with no LAYOUT flag (opa is fine). Position/size are
    skipped entirely — refresh_style returns early and the layout is
    never marked dirty, so the geometry change silently does nothing.
    Animated geometry on a screen-sized element therefore needs a custom
    `LV_EVENT_DRAW_MAIN` painter (one object, N shapes, hand-invalidated
    bands), which is what ui_glow.c became.
- (v7.1/v7.2) Weather PRE-COMPOSITING, default on (`?wxcomp 0|1` A/B):
  vector content lives on off-screen stages (parked outside the parent
  clip) and is baked AT REST via lv_snapshot into lv_images
  (wx_compose) — transition frames blit bitmaps instead of
  re-rasterising ~90 vector objects. v7.2 form: OPAQUE RGB565 with the
  scene background baked in (2 B/px, no-alpha copy path), and the
  whole 5-day strip (15 labels + 5 icons) moves house to a strip stage
  (strip_set_home) and bakes as ONE 466×160 bitmap. Paired A/B vs live
  vectors: c→w render 40.0→29.3 ms (−27%), d→w −30%, w→c −19%; idle
  breath repaint 8.6→4.1 ms (−53%); drawn +3~5/transition. Key facts:
  the effective background under scenes is the scene root's OPAQUE
  BLACK (scene_framework.c paints it for the black-frame switch) — NOT
  theme->bg, which never shows through; wx_effective_bg walks up to
  the first covering ancestor instead of hardcoding either. An opaque
  bake with stage ext_draw != 0 would show a black ring (buffer
  cleared, not bg) — wx_compose guards and reverts loudly. ARGB8565 is
  snapshot-only on LVGL 9.4 and esp_lvgl_port's S3 SIMD asm covers
  only plain fill + no-alpha RGB565 copy (~3% fill share here) — both
  surveyed, do not retry. Content-identity caches (big_code,
  strip_sig) skip recomposition when content is unchanged — on_show
  force-redraws would otherwise pay synchronous off-screen renders for
  nothing; theme switches invalidate identities (bg is baked in).
  Compose failure reverts to live vectors loudly (WARN). Bench
  methodology (glow settle 15 s, pre-warm after arm switch, arm-order
  counterbalancing, row-1 flash pollution, duplicate-bridge / USB-reset
  environment artifacts): docs/PERF_TRANSITIONS.md.
- (v7.0) LVGL's anim timer runs at compile-time LV_DEF_REFR_PERIOD
  (33 ms) and does NOT follow the display refr timer — raising the
  refresh tier alone leaves motion sampled at 30 Hz with half the
  refresh cycles finding nothing dirty. ui_motion's apply_period now
  sets `lv_anim_get_timer()` to the same period as the display. Side
  effect measured: at 16 ms steps the per-frame displacement halves, so
  dirty unions shrink — weather-transition render_avg fell 34→24-26 ms
  from this change alone, and drawn frames per transition rose 15-35%.
- (v7.0) The v6.5 bake panic is root-caused and fixed: ghost_begin's
  lv_snapshot_take (a full SW render) ran on the CALLER's task —
  physical keys = 3072-3584 B stacks, stack depth varies with weather
  icon content. Slow presses crash round 1; rapid presses never crash
  because mid-transition retargets run outro/intro in step_cb on the
  LVGL task. button_router now defers the switch via lv_async_call
  (queue under bsp_display_lock; the callback must NOT re-lock), so
  every trigger path shares the LVGL-task stack. `dash btn` and real
  keys are now the same class again. Bake itself STAYS DEFAULT OFF: at
  16 ms sampling its A/B is ±2 ms (the old 17% figure was measured
  under 33 ms sampling); see the ledger in scene_trans.c.
- (v7.0) status_bar_update no longer calls lv_label_set_text
  unconditionally per tick (LVGL never compares text — same-text sets
  still realloc + invalidate); it compares first. Scene ticks are
  500 ms so this is idle hygiene, not a transition lever.
- (v7.0) Transition baseline + regression gate:
  `& ./tools/with_port.ps1 { python tools/perf/trans_bench.py --compare baseline }`
  — exit 1 on >15% frame_ms/render regression, exit 2 on invariant
  break (mid-run reboot / `?ghost` mismatch / held-count drift /
  drawn=0). Numbers + methodology + next-lever ranking:
  docs/PERF_TRANSITIONS.md. Caveat: weather-pair rows vary ±20% with
  the LIVE weather's icon complexity — A/B two arms back-to-back,
  don't compare across weather changes.
- MEASURE FIRST, with `?perf`. Three optimisations that were "obviously"
  right made things WORSE on this board and are recorded as dead ends in
  place (sdkconfig.defaults, scene_trans.c): a second SW draw unit
  (render 21.7->30.8 ms and a reboot), transition-window full-screen
  coalescing (14.7->29.7 ms), and sprite-baking the dashboard's ambient
  cluster (21.8->26.6 ms). The recurring lesson:
  **render cost tracks the CONTENT that must be regenerated, not the
  dirty area.** Batching the weather breath's 12 invalidations into one
  cut dirty pixels 4.3x (115k -> 27k) and moved render time by 6%.
- `trans_actor_t.bake` (transition sprite baking) pays ONLY when an
  actor's content is expensive relative to its area. Measured: weather's
  actors (30 antialiased lines + 15 labels) 38.5 -> 32.0 ms/frame, so
  they bake; the dashboard's ambient cluster is a 466x224 container
  holding one 96 px ring and two short text lines -- mostly empty pixels
  -- and baking it cost 23%, so it deliberately does not.
- Sprite ghosts must cover EXACTLY obj-expanded-by-ext_draw. The snapshot
  buffer is `obj + 2*ext` and its content origin is `obj.coords.x1 - ext`
  (lv_snapshot.c), but a ghost placed by copying align + style x/y follows
  a different rule: under TOP_MID the extra 2*ext width splits evenly so x
  lands right by luck, while TOP_* never compensates height, so y is off by
  a whole ext. Symptom: elements JUMP the instant a transition hands back
  to the real object, and only aligned labels do it (set_pos containers are
  immune) — measured ext=10, 16 of 28 ghosts misplaced. Fixed by measuring
  the delta after placement and folding it into style x/y, with the offset
  kept as the ghost<->object coordinate conversion used by the animation
  and the handback. `?ghost` reports baked/mismatched counts; it must stay
  0. Derive ext from the buffer (`buf->header.w - obj_w) / 2`), not
  lv_obj_get_ext_draw_size — that one lives in a private header.
- The golden diff CANNOT catch this class of bug: it only ever sees
  resting frames, and the defect exists only during the handoff frame.
  Transient invariants need runtime self-checks (`?ghost`), not
  screenshots. And log-only diagnostics are not enough — every console
  invocation opens a fresh serial session, so anything logged from a
  timer callback (i.e. all of intro/outro) is gone before the next
  command reads. Make it queryable.
- Capturing goldens with the bridge stopped: set `offline_clock_min` to 0
  first and restore it after. Otherwise the device retreats to the clock
  scene mid-capture (host silent >5 min) and you baseline the wrong scene
  under the right name.
- A snapshot colour format must be in BOTH whitelists: the switch in
  `lv_snapshot.c` AND `CONFIG_LV_DRAW_SW_SUPPORT_*`. RGB565A8 is only in
  the second, so `lv_snapshot_take` returns NULL for it -- which made
  sprite baking silently do NOTHING for a whole release while an A/B
  "measured" a 5-15% win that was pure drift. ARGB8888 is in both. If a
  feature has a silent fallback, log it at WARN.
- NEVER per-frame animate size/transform_scale/widget-opa on big tiny_ttf
  labels or containers overlapping them (marquee freeze, clock plan A,
  overview ring breath, prompt pulse -- all bisected to this). Use
  low-frequency stepped styles from the scene tick instead.
- (FIXED in v6.4 — was: full-size `--size 466` rides the TWDT edge and
  reboots on extra render load, so verify at `--size 320`.) The `?dump`
  emit loop now yields every 200 ms, so full-panel capture is safe on
  every scene: 5 consecutive 466 dumps across dashboard/weather/clock
  with no reboot, ~4.7 s each. **Verify at 466** — 320 downsampling hides
  exactly the class of bug you are looking for (it hid the clipped-glyph
  font bug, and it renders 今天/明天 as illegible mush).

### Keys and the border highlight (v6.6)
- Decide against `scene_trans_target()`, NEVER `scene_fw_current_index()`.
  Transitions are async: the current index still reports the OLD scene
  until the black frame ~370 ms in, so a second press inside that window
  reasons about a stale present. The retired PWR toggle died exactly
  there — it re-entered its "I'm on the clock" branch, found the
  remembered previous scene already consumed to -1, and fell back to
  index 0, which is what "PWR should return me to weather but sometimes
  jumps to the dashboard" actually was.
- scene_flash's ring lives on lv_layer_top() and its bounding box is the
  WHOLE screen, so a plain border_opa change repaints every scene object
  underneath: measured 53.4 ms/frame (19 fps), 7 overruns per flash. Fix
  is the same batching trick the weather breath uses — suppress the
  automatic invalidate and hand-invalidate the four edge bands instead.
  18.5 ms/frame (53 fps) after.
- A short motion window needs the fast refresh tier just like a
  transition does: at the 66 ms idle period a 33 ms envelope step is
  faster than the display refreshes and frames are simply dropped. The
  flash raises the period for its duration and hands it back — but only
  if `!scene_trans_busy()`, so it never steals the tier from a running
  transition.

## Bridge (self-healing)
The bridge occupies COM9 while running. To use `esp-harness screenshot` or `esp-harness flash` directly, stop the bridge first.
Start: `python tools/claude_buddy_bridge.py serve --port-kind serial --port COM9`

You normally DON'T need to start it by hand: `hook_dispatch.py` AUTO-STARTS the
bridge whenever a hook can't reach one (set `CLAUDE_BUDDY_AUTOSTART=0` to opt
out). A single-instance guard makes duplicate starts exit cleanly, and the
bridge reconnects to the device indefinitely (serial open is watchdog-bounded,
so a wedged COM9 never freezes it). Port loss is detected in <1s (reader-thread
on_close callback, not next-push failure); every reconnect/reboot force-pushes
config + time + the full live snapshot immediately, plus a second idempotent
push 3s later — a reboot-triggered push can land mid-boot and be lost (config
and time have no keepalive to self-heal through, unlike snapshots), so the
device never waits for the next keepalive to resync. Firmware side, app_main
registers ALL console commands BEFORE console_protocol_init() starts listening
(register-then-listen), so a mid-boot push buffered in USB-CDC applies once the
console starts instead of bouncing "unknown command: dash" — that bounce was
the permanent-"--:--"-clock bug. When the snapshot stream goes stale the
device shows a small top-center dot within 12s (CONN_STALE_MS) — amber =
never connected, red = host lost — instead of freezing silently (v4.7:
the old "· 等待主机连接 ·"/"· 主机已断开 ·" text pill was demoted to this
dot). After `offline_clock_min` minutes of silence (config, default 5,
0 disables) the device retreats to the clock scene, suppressing any
stale awaiting takeover; reconnect re-fires it from the fresh snapshot.

### Hook cost & correctness (measured 2026-10-19)
Every tool call runs TWO hooks (pre + post), so per-hook overhead is paid
constantly. Median per hook on the X870E box: shell-form + full process walk
179 ms → exec-form + cached pid 82 ms (python startup ~95 ms is the floor;
the bridge round-trip itself is ~6 ms).
- Claude Code entries MUST be exec form (`"command": <python.exe>`,
  `"args": [hook_dispatch.py, <event>, <kind>]`). Shell form spawns Git Bash
  first (+~60 ms). `hooks_admin` writes exec form; `_is_ours` matches the
  script path in `command` OR `args`, so legacy entries get replaced.
- `agent_pid` is cached per session in the state file (the Toolhelp walk is
  ~30 ms). SessionStart / UserPromptSubmit always recompute: `--resume`
  keeps the session id but runs in a new host process.
- Stop tokens: CC writes one transcript line PER CONTENT BLOCK, each repeating
  the same `message.id` + `usage`. Count each id once — summing lines
  over-counted ~2.7x on a real transcript.
- Stop text: prefer the payload's `last_assistant_message`; transcript
  tail-read is only the fallback for old CC builds.
- Never send fake session ids to the LIVE bridge while benchmarking: they
  become phantom sessions pinned to your own (alive) agent pid. Clean up with
  a `session_end` per fake id.
- Next lever (not done): CC supports `"type": "http"` hooks (POST straight to
  a local server, zero process spawn). Needs an HTTP endpoint in the bridge;
  keep one command hook on SessionStart for autostart + agent pid.

### Flashing (COM9 contention with autostart)
USE THE WRAPPER: `pwsh tools/dev_flash.ps1` does the whole dance in one
shot -- hook cooldown, bridge kill, `esp-harness cycle` (with PYTHONUTF8=1),
cooldown removal, bridge restart (`-NoBridge` to skip the restart). Prefer
it over hand-rolling the steps below.

For ANYTHING ELSE that needs the port (screenshots, `?perf` sampling,
console sweeps), use `& ./tools/with_port.ps1 { ...block... }` -- same
dance, wraps an arbitrary script block, and restores the bridge even if
the block throws. Call it with `&` from an existing pwsh session, NOT as
`pwsh tools/with_port.ps1 {...}` (the CLI mangles the script block).
This matters more than it looks: a hook firing mid-run auto-starts a
bridge that grabs COM9 and kills the measurement -- it destroyed three
separate `?perf` sampling runs during the v6.3 work before this existed.

Background (what the wrapper automates): `idf.py flash` needs exclusive
COM9, but stopping the bridge makes the next tool-call hook auto-start a
new one that grabs the port mid-flash (esptool then fails to connect).
The wrapper writes a future `start_ts` into
`$TEMP/claude_buddy_hook_state.json` (every hook goes into cooldown so
none spawns), kills the bridge, flashes, then deletes the state file and
restarts the bridge. `export CLAUDE_BUDDY_AUTOSTART=0` also works for a
shell that owns the hooks.

Toolchain notes: `esp-harness` is an editable install from
`D:/Code/esp-harness/tools/esp-harness` (source edits take effect
immediately); its subprocess captures pass `encoding="utf-8"` so zh-CN
GBK never breaks cycle output again. PYTHONUTF8=1 is set in
`.claude/settings.json` for Claude sessions as belt-and-braces.

### Weather (v4.9)
scene_weather = weather+clock combo, third BOOT-cycle stop (dashboard →
overview → weather; clock stays saver/lock-only). Data flows host→device:
the bridge's WeatherPoller fetches yesterday+today+3 days and pushes
`dash weather` (compact JSON, WMO codes) on fetch/reconnect — weather has
NO keepalive, so reconnect re-push matters. Providers: xiaomi (domestic
route, default-first; weathercn→WMO map in bridge) and open-meteo
(international egress is BLACKHOLED on this network — measured, don't
retry). Region hardcoded 深圳福田; override via `[weather]` in
`~/.claude-buddy/config.toml` (lat/lon/name/location_key/provider) or
--weather-* flags. On-device: quarter-hour minutes (:00/:15/:30/:45,
sec<30) swell the clock for 30 s via the plan-B zero-scale morph; fade
transitions use authoritative per-object base opacities encoded in
user_data (wx_mark) — NEVER snapshot current opacities as fade bases (0
is an absorbing state; it bricked labels once). Icon rebuilds must stay
outside transition windows (trans_until_ms gate) — the fade table holds
raw pointers. The big illustration animates via the accent system:
tick-stepped opa waveforms (16 steps/3 s) with per-line phase offsets —
BREATH (rays/rain/snow/fog/back-cloud) and FLASH (lightning burst).
Never add per-frame position/size anims to it. In weather-major the
small clock sits TOP-RIGHT (scene-local re-align of its own status_bar
time_lbl — other scenes keep TOP_MID). Test quarter-hour by pushing
`dash time` with a crafted epoch; verify with --size 320 screenshots.

### Scene transitions (v5.0 — main/scene_trans.c)
ALL scene switches go through scene_trans_switch() (never call
scene_fw_show directly): exit → black-frame instant switch → enter.
Actors (per-scene element lists) spring in from OFF-SCREEN
(anim/spring.c — real damped-harmonic-oscillator LUTs: spring_disp
ζ=0.68 overshoots ~5.5%, spring_opa ζ=0.92 never overshoots) and
reverse out (last-in-first-out, apple_ease_in). The instant switch on
an all-black frame is what killed the old "scanline" feel — the
framework's full-container widget-opa crossfade double-composited two
466px layers per frame (scene_fw_show_instant was added to
esp-harness-core for this). THE TIME IS A FIXED ANCHOR: it never
leaves the screen across transitions, and it must be a TRUE morph of
one entity (user contract — no small/big cross-fade sleight of hand).
Consensus pose = top-center 48px small clock. Size changes step
through FONT RUNGS (clock face 48/66/84/102/120/135, weather corner
clock 26/33/40/48 — each rung one native tiny_ttf rasterisation;
transform_scale stays banned) while position glides continuously on
spring_disp. CLOCK_CACHE_MAX in cjk_font.c must hold every rung (12).
Switching is async (~0.9 s); rapid re-targeting is coalesced. Scenes
without a bound profile degrade to instant black-frame cuts — migrate
by binding actors in init().

### Shared elements (v6.2 — the continuity layer)
The time anchor was the first "element that survives a transition", but
it needs morph callbacks because the two poses differ. The common case
is two scenes whose element is IDENTICAL — dashboard and clock share the
same status_bar footer, same coordinates. Such an element must NOT fly
out and fly back; it waits in place (user call).
Mechanism: `trans_actor_t.key` is a cross-scene identity. Before every
outro AND intro the framework intersects the (from, to) actor tables:
same key **and** fully equal pose (dir / opa channel / base_opa / align /
BOTH axes, neither HIDDEN) ⇒ both sides mark the actor `held` and just
pin it at rest. On the black frame the two objects coincide pixel for
pixel — same principle as the time anchor, no callback needed. Key
mismatch or pose drift degrades silently to a normal in/out, so
`scene_trans` logs `outro <scene>: N/M held` per switch — that count is
the only way to notice drift. Expected today: dashboard↔clock 4 held
(footer), anything↔weather 0 (weather cuts the footer layer entirely and
declares no footer actors).
The footer's actor definition lives in ONE place —
`status_bar_trans_actors()` — because pose equality is what the matcher
tests; a hand-copied second definition would drift and silently bring
the fly-out back.
Dynamic rest poses: `trans_profile_t.sync_rest` is called before outro
and before intro so a scene can write the CURRENT resting position into
`actor->rest_pos` (dashboard's ambient cluster slides between its
chip/no-chip poses; fleet card y depends on row count). Corollary:
`ambient_slide_to()` must no-op while `scene_trans_busy()` — otherwise
two animations fight over the same y.
Actor design rules learned here: group many small objects into ONE
container actor (weather's 5-day strip = 15 objects, the decorative
stars = 6 lines) — 15 parallel position anims dirty nearly the whole
screen, one container is a single union repaint. And on weather use
displacement only (TROPA_NONE): every content object there is already
driven by the wx_mark fade table, and a second writer on opa can lose a
race into the absorbing 0 state. Notes: a stray "clock locked" toast after
reflash is a leftover AXP2101 PWR IRQ polled on boot (pre-existing);
(the old "`?dump` on the clock scene with SYNCED time can reboot the
device if the minute rolls over" hazard is FIXED in v6.4 — the dump emit
loop yields; verified with repeated 466 captures on the clock.)

### Your-turn pull (v6.0, replaces the v4.9 dismissable takeover)
scene_awaiting is retired -- it and the dashboard gold pose were two
near-identical gold pages a key press flipped between (user call).
scene_auto_switch_cb now PULLS the display to the dashboard on the
rising edge of (any_awaiting && !host_lost), one-shot: BOOT/PWR
afterwards behave exactly like on any scene (no dismiss API, no
pre-takeover restore -- after a round clears the display stays where
it is). Edge-on-effective-awaiting preserves both old suppressions:
host_lost drops the signal, the reconnect force-push raises it again.

Device font is a GB2312 SimHei subset (`main/zh.ttf`). The bridge gates all
device-bound text through its actual cmap (`_device_safe`), mapping
unrenderable chars (fullwidth punct, ✓→v, emoji) to ASCII or dropping them, so
".notdef" boxes can't appear. To render a NEW glyph on-device you must add it to
the font subset (`tools/make_cjk_font.py`) AND reflash — host mapping only
downgrades.

### Build/flash toolchain (this machine)
ESP-IDF v6.0.1 via EIM. Activate in PowerShell before `idf.py`:
`. 'C:\Espressif\tools\Microsoft.v6.0.1.PowerShell_profile.ps1'`
