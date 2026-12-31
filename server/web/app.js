/* 查看数据的网页。分级规则与设备一致（firmware/components/am_core/src/am_level.c）。 */
'use strict';
(function () {
  const $ = (id) => document.getElementById(id);

  const METRICS = [
    { key: 'pm25', name: 'PM2.5', unit: 'µg/m³', dec: 1, th: [35, 75, 115], axis: [0, 20] },
    { key: 'co2', name: 'CO₂', unit: 'ppm', dec: 0, th: [800, 1200, 2000], axis: [400, 400] },
    { key: 't', name: '温度', unit: '°C', dec: 1, band: [18, 26, 16, 28], axis: [-40, 4] },
    { key: 'rh', name: '湿度', unit: '%', dec: 1, band: [40, 60, 30, 70], axis: [0, 10] },
    { key: 'voc', name: 'VOC', unit: '指数', dec: 0, th: [150, 250, 400], axis: [0, 100] },
    { key: 'nox', name: 'NOx', unit: '指数', dec: 0, th: [20, 150, 300], axis: [0, 10] },
    { key: 'pm10', name: 'PM10', unit: 'µg/m³', dec: 1, th: [50, 150, 250], axis: [0, 20] },
    { key: 'pm1', name: 'PM1.0', unit: 'µg/m³', dec: 1, th: [35, 75, 115], axis: [0, 20] },
    { key: 'pm4', name: 'PM4.0', unit: 'µg/m³', dec: 1, th: [35, 75, 115], axis: [0, 20] },
  ];
  const BY_KEY = Object.fromEntries(METRICS.map((m) => [m.key, m]));
  const OVERALL = ['pm25', 'pm10', 'co2', 'voc', 'nox'];
  const LEVELS = [
    { text: '--', color: '--dim', ink: '--muted' }, { text: '优', color: '--good', ink: '--good-t' },
    { text: '良', color: '--fair', ink: '--fair-t' }, { text: '较差', color: '--poor', ink: '--poor-t' },
    { text: '很差', color: '--bad', ink: '--bad-t' },
  ];
  const RANGES = [
    { text: '1 小时', span: 3600 }, { text: '24 小时', span: 86400 }, { text: '7 天', span: 7 * 86400 },
    { text: '30 天', span: 30 * 86400 }, { text: '自定义', span: 0 },
  ];
  const CUSTOM = 4;
  const MAX_SPAN = 400 * 86400; // 服务器一次最多给这么长
  const ONLINE_S = 180;   // 设备每 20 s 出一条记录并上传一次；3 分钟没消息就算离线
  const REFRESH_MS = 60000;

  // ── 分级 ──
  function levelOf(m, v) {
    if (v == null || Number.isNaN(v)) return 0;
    if (m.band) {
      const [gl, gh, fl, fh] = m.band;
      if (v >= gl && v <= gh) return 1;
      if (v >= fl && v <= fh) return 2;
      return 3;
    }
    const [b1, b2, b3] = m.th;
    return v < b1 ? 1 : v < b2 ? 2 : v < b3 ? 3 : 4;
  }
  function lerp(v, lo, hi, a, b) {
    if (hi <= lo) return b;
    const k = Math.min(1, Math.max(0, (v - lo) / (hi - lo)));
    return a + (b - a) * k;
  }
  function scoreOf(m, v) {
    if (m.band) {
      const [gl, gh, fl, fh] = m.band;
      const mid = (gl + gh) / 2, d = Math.abs(v - mid), dg = (gh - gl) / 2, df = (fh - fl) / 2;
      if (d <= dg) return lerp(d, 0, dg, 100, 75);
      if (d <= df) return lerp(d, dg, df, 75, 50);
      return lerp(d, df, df * 2, 50, 25);
    }
    const [b1, b2, b3] = m.th;
    if (v < b1) return lerp(v, 0, b1, 100, 75);
    if (v < b2) return lerp(v, b1, b2, 75, 50);
    if (v < b3) return lerp(v, b2, b3, 50, 25);
    return lerp(v, b3, b3 * 2, 25, 0);
  }
  function overall(rec) {
    let worst = null, ws = 101, lvl = 0;
    for (const k of OVERALL) {
      const v = rec && rec[k];
      if (v == null) continue;
      const s = Math.round(scoreOf(BY_KEY[k], v));
      if (s < ws) { ws = s; worst = k; lvl = levelOf(BY_KEY[k], v); }
    }
    return { lvl, worst, score: worst ? ws : -1 };
  }

  // ── 工具 ──
  const fmt = (v, dec) => (v == null || Number.isNaN(v) ? '--' : Number(v).toFixed(dec));
  const cssVar = (name) => getComputedStyle(document.documentElement).getPropertyValue(name).trim();
  function withAlpha(color, a) {
    const m = /^#([0-9a-f]{6})$/i.exec(color);
    if (!m) return color;
    const n = parseInt(m[1], 16);
    return 'rgba(' + (n >> 16) + ',' + ((n >> 8) & 255) + ',' + (n & 255) + ',' + a + ')';
  }
  const pad2 = (n) => String(n).padStart(2, '0');
  function hhmm(t) { const d = new Date(t * 1000); return pad2(d.getHours()) + ':' + pad2(d.getMinutes()); }
  function mdhm(t) { const d = new Date(t * 1000); return (d.getMonth() + 1) + '/' + d.getDate() + ' ' + hhmm(t); }
  function mdhmS(t) { return mdhm(t) + ':' + pad2(new Date(t * 1000).getSeconds()); }
  function toInput(t) {
    const d = new Date(t * 1000);
    return d.getFullYear() + '-' + pad2(d.getMonth() + 1) + '-' + pad2(d.getDate()) + 'T' + pad2(d.getHours()) + ':' + pad2(d.getMinutes());
  }
  function ago(sec) {
    if (sec < 90) return '刚刚更新';
    if (sec < 3600) return Math.round(sec / 60) + ' 分钟前';
    if (sec < 86400) return Math.round(sec / 3600) + ' 小时前';
    return Math.round(sec / 86400) + ' 天前';
  }
  async function api(path, opts) {
    const r = await fetch(path, Object.assign({ cache: 'no-store' }, opts));
    if (!r.ok) throw new Error('HTTP ' + r.status);
    return r.json();
  }

  // ── 状态 ──
  const st = {
    devices: [], skew: 0, dev: null, metric: 'pm25', range: 1, from: 0, to: 0,
    series: null, span: [0, 0], hover: -1, geo: null, seq: 0, sum: null, sumAt: 0, sumSeq: 0,
    cmp: false, smooth: false, prev: null, // 与前期对比、平滑；prev 是前期的曲线
    base: 1,                               // 进入自定义之前的范围，供“返回”用
    events: 'episodes', pair: null,        // 时段列表显示哪一类；相关性里选中的一对
  };
  const serverNow = () => Math.floor(Date.now() / 1000 + st.skew);
  const curDev = () => st.devices.find((d) => d.id === st.dev) || null;

  function readHash() {
    const p = new URLSearchParams(location.hash.slice(1));
    if (p.get('d')) st.dev = p.get('d');
    if (BY_KEY[p.get('m')]) st.metric = p.get('m');
    st.cmp = p.get('c') === '1';
    st.smooth = p.get('s') === '1';
    if (p.has('r')) {
      const r = parseInt(p.get('r'), 10);
      if (r >= 0 && r < RANGES.length) st.range = r;
    }
    if (st.range === CUSTOM) {
      st.from = parseInt(p.get('f'), 10) || 0;
      st.to = parseInt(p.get('t'), 10) || 0;
      if (!(st.from && st.to > st.from && st.to - st.from <= MAX_SPAN)) st.range = 1;
    }
  }
  // push：换时间范围时记进浏览历史，浏览器的“后退”就能回到上一个范围
  function writeHash(push) {
    const p = new URLSearchParams();
    if (st.dev) p.set('d', st.dev);
    p.set('m', st.metric);
    p.set('r', st.range);
    if (st.range === CUSTOM) { p.set('f', st.from); p.set('t', st.to); }
    if (st.cmp) p.set('c', '1');
    if (st.smooth) p.set('s', '1');
    const url = '#' + p.toString();
    if (url === location.hash) return;
    history[push ? 'pushState' : 'replaceState'](null, '', url);
  }
  function span() {
    if (st.range === CUSTOM) return [st.from, st.to];
    const end = (Math.floor(serverNow() / 60) + 1) * 60;
    return [end - RANGES[st.range].span, end];
  }

  // ── 顶栏与当前值 ──
  function renderHeader() {
    const d = curDev();
    $('devname').textContent = d ? (d.name || d.id) : '室内空气';
    document.title = d ? (d.name || d.id) + ' · 室内空气' : '室内空气';
    const sel = $('devsel');
    const multi = st.devices.length > 1;
    sel.hidden = !multi;
    $('devname').parentElement.classList.toggle('multi', multi);
    if (multi) {
      sel.replaceChildren(...st.devices.map((x) => new Option(x.name || x.id, x.id, false, x.id === st.dev)));
    }
    $('rename').hidden = !d;
    renderAgo();
  }
  function renderAgo() {
    const d = curDev();
    const el = $('ago');
    if (!d || !d.latest) { el.textContent = ''; $('dot').classList.remove('on'); return; }
    const age = serverNow() - d.last_seen;
    el.textContent = ago(Math.max(0, serverNow() - d.latest.ts - (d.latest.dur || 60)));
    el.classList.toggle('stale', age > ONLINE_S);
    $('dot').classList.toggle('on', age <= ONLINE_S);
  }

  // 综合分级看的五项，由外到内各画一圈，名字写在圆弧下方的缺口里
  // 270° 的圆弧画 k 成（0 到 1），后面留一整圈空白
  const ringDash = (r, k) => (r * Math.PI * 1.5 * Math.max(0.001, k)).toFixed(1) + ' ' + (r * Math.PI * 2).toFixed(1);
  function buildRings() {
    const NS = 'http://www.w3.org/2000/svg';
    const add = (parent, tag, attrs) => {
      const e = document.createElementNS(NS, tag);
      for (const k in attrs) e.setAttribute(k, attrs[k]);
      return parent.appendChild(e);
    };
    const svg = $('rings');
    const turned = add(svg, 'g', { transform: 'rotate(135 100 96)' });
    OVERALL.forEach((k, i) => {
      const r = 89 - i * 12, at = r * Math.SQRT1_2;
      const c = { cx: 100, cy: 96, r };
      add(turned, 'circle', Object.assign({ class: 'track' }, c)).style.strokeDasharray = ringDash(r, 1);
      add(turned, 'circle', Object.assign({ class: 'arc', 'data-key': k }, c));
      add(svg, 'text', { x: (100 - at + 8).toFixed(1), y: (96 + at + 3.4).toFixed(1), 'data-key': k }).textContent = BY_KEY[k].name;
    });
  }
  function renderRings(rec, worst) {
    const said = [];
    for (const a of $('rings').querySelectorAll('.arc')) {
      const m = BY_KEY[a.dataset.key], v = rec && rec[m.key], l = levelOf(m, v);
      a.classList.toggle('on', l > 0);
      a.style.stroke = lvColor(l);
      a.style.strokeDasharray = ringDash(Number(a.getAttribute('r')), l ? scoreOf(m, v) / 100 : 0);
      if (l) said.push(m.name + ' ' + LEVELS[l].text);
    }
    for (const t of $('rings').querySelectorAll('text')) t.classList.toggle('worst-ring', t.dataset.key === worst);
    $('rings').setAttribute('aria-label', said.join('，') || '没有数据');
  }
  function buildTiles() {
    const box = $('tiles');
    for (const m of METRICS) {
      const b = document.createElement('button');
      b.className = 'tile';
      b.dataset.key = m.key;
      b.innerHTML = '<span class="name"></span><span class="lv"><i></i><span></span></span><span class="val"><span class="num">--</span><small></small></span>';
      b.querySelector('.name').textContent = m.name;
      b.querySelector('small').textContent = m.unit;
      b.addEventListener('click', () => selectMetric(m.key));
      box.appendChild(b);
      const c = document.createElement('button');
      c.dataset.key = m.key;
      c.textContent = m.name;
      c.addEventListener('click', () => selectMetric(m.key));
      $('chips').appendChild(c);
    }
  }
  function pressed(b, cls, on) {
    b.classList.toggle(cls, on);
    b.setAttribute('aria-pressed', on);
  }
  function renderNow() {
    for (const b of $('chips').children) {
      const on = b.dataset.key === st.metric;
      if (on && !b.classList.contains('on')) { // 手机上指标栏要横向滚动，选中的保持可见
        const c = $('chips');
        if (b.offsetLeft < c.scrollLeft || b.offsetLeft + b.offsetWidth > c.scrollLeft + c.clientWidth) c.scrollLeft = b.offsetLeft - 40;
      }
      pressed(b, 'on', on);
    }
    const d = curDev();
    const rec = d && d.latest;
    // 最新一条超过 10 分钟就不当作"现在"
    const fresh = rec && serverNow() - rec.ts < 600;
    for (const b of $('tiles').children) {
      const m = BY_KEY[b.dataset.key];
      const v = fresh ? rec[m.key] : null;
      b.querySelector('.num').textContent = fmt(v, m.dec);
      const l = levelOf(m, v);
      b.querySelector('.lv i').style.background = lvColor(l);
      b.querySelector('.lv span').textContent = l ? LEVELS[l].text : '';
      pressed(b, 'sel', m.key === st.metric);
    }
    const o = fresh ? overall(rec) : { lvl: 0, worst: null, score: -1 };
    $('lvl').textContent = LEVELS[o.lvl].text;
    $('lvl').classList.toggle('two', LEVELS[o.lvl].text.length > 1);
    $('lvl').style.color = lvColor(o.lvl);
    $('worst').textContent = o.worst ? '最弱的是 ' + BY_KEY[o.worst].name : (rec ? '离线' : '');
    renderRings(fresh ? rec : null, o.worst);
  }

  // ── 曲线 ──
  function buildRanges() {
    const box = $('ranges');
    RANGES.forEach((r, i) => {
      const b = document.createElement('button');
      b.textContent = r.text;
      b.addEventListener('click', () => selectRange(i));
      box.appendChild(b);
    });
  }
  // 对比用的前期：整天整天地往前推，保证钟点相同（服务器的 prev 用同一规则）
  const prevDays = () => { const [f, t] = span(); return Math.max(1, Math.ceil((t - f) / 86400)); };
  const prevName = () => { const n = prevDays(); return n === 1 ? '前一天' : '前 ' + n + ' 天'; };
  function renderRanges() {
    [...$('ranges').children].forEach((b, i) => pressed(b, 'on', i === st.range));
    $('custom').hidden = st.range !== CUSTOM;
    if (st.range === CUSTOM) { $('from').value = toInput(st.from); $('to').value = toInput(st.to); }
    $('back').textContent = '返回 ' + RANGES[st.base].text;
    $('next').disabled = span()[1] >= serverNow();
    renderOpts();
  }
  function renderOpts() {
    pressed($('cmp'), 'on', st.cmp);
    pressed($('smooth'), 'on', st.smooth);
    $('cmp').textContent = '对比' + prevName();
    $('cmp').dataset.tip = '叠加' + prevName() + '同一钟点的曲线（虚线）';
  }
  function renderTitle() {
    const m = BY_KEY[st.metric];
    $('cname').textContent = m.name;
    $('cunit').textContent = m.unit;
  }
  function renderStats() {
    const m = BY_KEY[st.metric];
    const s = st.series && st.series.stats[m.key];
    $('smin').textContent = fmt(s && s.min, m.dec);
    $('savg').textContent = fmt(s && s.avg, m.dec);
    $('smax').textContent = fmt(s && s.max, m.dec);
    const p = st.prev && st.prev.stats[m.key];
    if (s && s.avg != null && p && p.avg != null) $('savg').appendChild(el('small', null, prevName() + ' ' + fmt(p.avg, m.dec)));
  }
  function renderExport() {
    const a = $('export');
    a.hidden = !st.dev;
    if (!st.dev) return;
    const [f, t] = st.span;
    a.href = 'api/v1/export.csv?device=' + encodeURIComponent(st.dev) + '&from=' + f + '&to=' + t;
    $('csvhour').href = a.href + '&step=3600&tz=' + tzMin();
    $('csvday').href = a.href + '&step=86400&tz=' + tzMin();
  }

  function niceTicks(lo, hi, want) {
    const raw = (hi - lo) / Math.max(1, want);
    const p = Math.pow(10, Math.floor(Math.log10(raw)));
    const f = raw / p;
    const step = (f < 1.5 ? 1 : f < 3 ? 2 : f < 7 ? 5 : 10) * p;
    const out = [];
    for (let v = Math.ceil(lo / step) * step; v <= hi + step * 1e-6; v += step) out.push(Math.round(v / step) * step);
    return { step, ticks: out };
  }
  const TSTEPS = [60, 300, 600, 900, 1800, 3600, 7200, 10800, 21600, 43200, 86400, 172800, 259200, 604800];
  function timeTicks(t0, t1, width) {
    const want = Math.max(2, Math.floor(width / 96));
    const step = TSTEPS.find((s) => (t1 - t0) / s <= want) || 604800;
    // 按本地时间对齐（整点、零点）
    const off = new Date(t0 * 1000).getTimezoneOffset() * 60;
    const out = [];
    for (let t = Math.ceil((t0 - off) / step) * step + off; t <= t1; t += step) {
      const d = new Date(t * 1000);
      const midnight = d.getHours() === 0 && d.getMinutes() === 0;
      out.push({ t, label: step >= 86400 || midnight ? (d.getMonth() + 1) + '/' + d.getDate() : hhmm(t), major: midnight });
    }
    return out;
  }

  // 把画布调到所在格子的大小，返回画笔和尺寸；格子没显示时返回 null
  const FONT = '12px "PingFang SC", "Microsoft YaHei", "Noto Sans SC", system-ui, sans-serif';
  function pen(cv) {
    const W = cv.parentElement.clientWidth, H = cv.parentElement.clientHeight, dpr = window.devicePixelRatio || 1;
    if (!W || !H) return null;
    if (cv.width !== Math.round(W * dpr) || cv.height !== Math.round(H * dpr)) {
      cv.width = Math.round(W * dpr);
      cv.height = Math.round(H * dpr);
    }
    const g = cv.getContext('2d');
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, W, H);
    g.font = FONT;
    g.lineJoin = 'round';
    return { g, W, H };
  }
  // 相邻两段隔得太远就断开；返回下标的分组
  function runsOf(ts, vals, step) {
    const runs = [];
    let run = [];
    for (let i = 0; i < ts.length; i++) {
      if (vals[i] == null) continue;
      if (run.length && ts[i] - ts[run[run.length - 1]] > step * 2.5) { runs.push(run); run = []; }
      run.push(i);
    }
    if (run.length) runs.push(run);
    return runs;
  }
  // 高斯加权的滑动平均：按时间远近给权重，不跨越空白；两头用剩下的点重新归一，不会往里缩
  function smoothed(ts, vals, step, width) {
    const out = vals.map(() => null), sd = Math.max(step, width / 100);
    for (const r of runsOf(ts, vals, step)) {
      let a = 0;
      for (let k = 0; k < r.length; k++) {
        const t = ts[r[k]];
        while (ts[r[a]] < t - 3 * sd) a++;
        let sw = 0, sv = 0;
        for (let j = a; j < r.length && ts[r[j]] <= t + 3 * sd; j++) {
          const d = (ts[r[j]] - t) / sd, w = Math.exp(-d * d / 2);
          sw += w;
          sv += w * vals[r[j]];
        }
        out[r[k]] = sv / sw;
      }
    }
    return out;
  }
  function polyline(g, pts) {
    g.beginPath();
    pts.forEach((p, k) => (k ? g.lineTo(p[0], p[1]) : g.moveTo(p[0], p[1])));
    g.stroke();
  }

  function drawChart() {
    const box = pen($('chart'));
    if (!box) return;
    const { g, W, H } = box;

    const m = BY_KEY[st.metric];
    const s = st.series;
    const [t0, t1] = st.span;
    const step = s ? s.step : 60;
    const ts = s ? s.ts : [], avg = s ? s.avg[m.key] : [], mn = s ? s.min[m.key] : [], mx = s ? s.max[m.key] : [];
    const L = 48, R = 12, T = 12, B = 28, pw = W - L - R, ph = H - T - B;

    // 纵轴范围：数据的上下限，至少 axis[1] 宽，免得小波动被放大成锯齿
    let lo = Infinity, hi = -Infinity;
    for (let i = 0; i < ts.length; i++) {
      if (avg[i] == null) continue;
      lo = Math.min(lo, mn[i]);
      hi = Math.max(hi, mx[i]);
    }
    // 前期曲线平移到同一横轴上
    const pv = st.prev, shift = pv ? t0 - pv.from : 0;
    const pavg = pv ? (st.smooth ? smoothed(pv.ts, pv.avg[m.key], pv.step, t1 - t0) : pv.avg[m.key]) : [];
    if (lo <= hi) for (const v of pavg) if (v != null) { lo = Math.min(lo, v); hi = Math.max(hi, v); }
    const has = lo <= hi;
    $('empty').hidden = has || !s;
    const [amin, aspan] = m.axis;
    if (!has) { lo = amin === -40 ? 15 : amin; hi = lo + aspan * 2; }
    const floor = Math.min(amin, has ? lo : amin);
    if (hi - lo < aspan) { const c = (hi + lo) / 2; lo = c - aspan / 2; hi = c + aspan / 2; }
    const padY = (hi - lo) * 0.08;
    lo = Math.max(floor, lo - padY);
    hi += padY;
    const yt = niceTicks(lo, hi, Math.max(3, Math.floor(ph / 60)));
    const x = (t) => L + pw * (t - t0) / (t1 - t0);
    const y = (v) => T + ph * (1 - (v - lo) / (hi - lo));

    const cText = cssVar('--muted'), cLine = cssVar('--line'), cAcc = cssVar('--accent');
    g.textBaseline = 'middle';

    // 舒适区间（画在网格下面）
    if (m.band) {
      g.fillStyle = withAlpha(cssVar('--good'), 0.06);
      const yb = (v) => Math.min(T + ph, Math.max(T, y(v))); // 区间比纵轴范围大时不画到图外
      g.fillRect(L, yb(m.band[1]), pw, yb(m.band[0]) - yb(m.band[1]));
    }
    // 分级线：虚线，颜色是越过这条线之后的等级
    const drawThresholds = () => {
      if (m.band) return;
      g.lineWidth = 1;
      g.setLineDash([5, 5]);
      m.th.forEach((b, i) => {
        if (b <= lo || b >= hi) return;
        g.strokeStyle = withAlpha(cssVar(LEVELS[i + 2].color), 0.7);
        g.beginPath();
        g.moveTo(L, Math.round(y(b)) + 0.5);
        g.lineTo(L + pw, Math.round(y(b)) + 0.5);
        g.stroke();
      });
      g.setLineDash([]);
    };

    // 网格与刻度
    g.strokeStyle = cLine;
    g.lineWidth = 1;
    g.fillStyle = cText;
    g.textAlign = 'right';
    const ydec = yt.step < 1 ? 1 : 0;
    for (const v of yt.ticks) {
      const yy = Math.round(y(v)) + 0.5;
      g.beginPath();
      g.moveTo(L, yy);
      g.lineTo(L + pw, yy);
      g.stroke();
      g.fillText(v.toFixed(ydec), L - 8, yy);
    }
    g.textAlign = 'center';
    g.textBaseline = 'top';
    for (const tk of timeTicks(t0, t1, pw)) {
      const xx = Math.round(x(tk.t)) + 0.5;
      if (xx < L + 14 || xx > L + pw - 14) continue;
      g.fillStyle = tk.major ? cssVar('--text') : cText;
      g.fillText(tk.label, xx, T + ph + 9);
      if (tk.major) {
        g.strokeStyle = cLine;
        g.beginPath();
        g.moveTo(xx, T);
        g.lineTo(xx, T + ph);
        g.stroke();
      }
    }

    drawThresholds(); // 分级线压在网格上面，免得和网格线重合时看不见

    const runs = runsOf(ts, avg, step);
    const cx = (i) => x(ts[i] + step / 2);

    g.save();
    g.beginPath();
    g.rect(L, T - 2, pw, ph + 4);
    g.clip();
    if (pv) {
      g.strokeStyle = cText;
      g.lineWidth = 1.5;
      g.setLineDash([4, 4]);
      for (const r of runsOf(pv.ts, pavg, pv.step)) polyline(g, r.map((i) => [x(pv.ts[i] + shift + pv.step / 2), y(pavg[i])]));
      g.setLineDash([]);
    }
    if (step > 20) {
      g.fillStyle = withAlpha(cAcc, st.smooth ? 0.1 : 0.16);
      for (const r of runs) {
        if (r.length < 2) continue;
        g.beginPath();
        r.forEach((i, k) => (k ? g.lineTo(cx(i), y(mx[i])) : g.moveTo(cx(i), y(mx[i]))));
        for (let k = r.length - 1; k >= 0; k--) g.lineTo(cx(r[k]), y(mn[r[k]]));
        g.closePath();
        g.fill();
      }
    }
    const line = st.smooth ? smoothed(ts, avg, step, t1 - t0) : avg;
    g.fillStyle = cAcc;
    for (const r of runs) {
      if (r.length === 1) {
        g.beginPath();
        g.arc(cx(r[0]), y(avg[r[0]]), 2.5, 0, Math.PI * 2);
        g.fill();
        continue;
      }
      if (st.smooth) {
        g.strokeStyle = withAlpha(cAcc, 0.35);
        g.lineWidth = 1;
        polyline(g, r.map((i) => [cx(i), y(avg[i])]));
      }
      g.strokeStyle = cAcc;
      g.lineWidth = 2;
      polyline(g, r.map((i) => [cx(i), y(line[i])]));
    }
    // 正在框选的范围
    if (st.drag && st.drag.on) {
      const a = Math.max(L, Math.min(st.drag.x0, st.drag.x1)), b = Math.min(L + pw, Math.max(st.drag.x0, st.drag.x1));
      g.fillStyle = withAlpha(cAcc, 0.14);
      g.fillRect(a, T, b - a, ph);
    }
    g.restore();

    // 游标
    const tip = $('tip');
    const h = st.hover;
    if (h >= 0 && h < ts.length && avg[h] != null) {
      const hx = cx(h), hy = y(line[h]);
      g.strokeStyle = cssVar('--muted');
      g.lineWidth = 1;
      g.beginPath();
      g.moveTo(Math.round(hx) + 0.5, T);
      g.lineTo(Math.round(hx) + 0.5, T + ph);
      g.stroke();
      g.fillStyle = cssVar('--card');
      g.strokeStyle = cAcc;
      g.lineWidth = 3;
      g.beginPath();
      g.arc(hx, hy, 5, 0, Math.PI * 2);
      g.fill();
      g.stroke();

      const when = step > 20 ? mdhm(ts[h]) + '–' + hhmm(ts[h] + step) : mdhmS(ts[h]);
      let html = '<span class="rng">' + when + '</span>&nbsp; <b>' + fmt(avg[h], m.dec) + '</b> ' + m.unit + (LEVELS[levelOf(m, avg[h])].text === '--' ? '' : ' · ' + LEVELS[levelOf(m, avg[h])].text);
      if (st.smooth) html += '<br><span class="rng">平滑后 ' + fmt(line[h], m.dec) + '</span>';
      if (pv) {
        const k = pv.ts.findIndex((t) => Math.abs(t + shift - ts[h]) < pv.step / 2);
        if (k >= 0 && pv.avg[m.key][k] != null) html += '<br><span class="rng">' + prevName() + ' ' + fmt(pv.avg[m.key][k], m.dec) + '</span>';
      }
      if (step > 20 && mn[h] !== mx[h]) html += '<br><span class="rng">' + fmt(mn[h], m.dec) + ' ~ ' + fmt(mx[h], m.dec) + '</span>';
      tip.innerHTML = html;
      tip.hidden = false;
      const tw = tip.offsetWidth;
      tip.style.left = Math.min(Math.max(hx - tw / 2, 0), W - tw) + 'px';
    } else {
      tip.hidden = true;
    }
    st.geo = { L, pw, cx, n: ts.length, at: (px) => t0 + (t1 - t0) * Math.min(1, Math.max(0, (px - L) / pw)) };
    $('chart').setAttribute('aria-label', m.name + ' 曲线，' + mdhm(t0) + ' 到 ' + mdhm(t1)
      + (has ? '，平均 ' + fmt(s.stats[m.key].avg, m.dec) + ' ' + m.unit : '，没有数据') + '。左右方向键逐点查看');
  }

  function hoverAt(clientX) {
    const geo = st.geo, s = st.series;
    if (!geo || !s || !s.ts.length) return;
    const px = clientX - $('chart').getBoundingClientRect().left;
    const avg = s.avg[st.metric];
    let best = -1, bd = Infinity;
    for (let i = 0; i < geo.n; i++) {
      if (avg[i] == null) continue;
      const d = Math.abs(geo.cx(i) - px);
      if (d < bd) { bd = d; best = i; }
    }
    if (bd > 40) best = -1;
    if (best !== st.hover) { st.hover = best; drawChart(); }
  }

  // ── 汇总 ──
  const DAILY_KEYS = ['pm25', 'co2', 't', 'rh', 'voc', 'nox', 'pm10'];
  const WEEK = '日一二三四五六';
  const SUM_STALE_MS = 5 * 60000; // 长时间段的汇总要算一会儿，自动刷新时最多 5 分钟重算一次
  const tzMin = () => -new Date().getTimezoneOffset();
  const lvColor = (k) => 'var(' + LEVELS[k].color + ')';
  const lvInk = (k) => 'var(' + LEVELS[k].ink + ')';
  // 整行可点的地方：点按之外也能用键盘。focus 是放焦点的那一格（表格的行本身不改成按钮，免得读屏丢掉表格结构）
  function clickable(row, focus, fn) {
    row.addEventListener('click', fn);
    focus.tabIndex = 0;
    focus.setAttribute('role', 'button');
    focus.addEventListener('keydown', (e) => {
      if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); fn(); }
    });
  }
  function el(tag, cls, text) {
    const e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text != null) e.textContent = text;
    return e;
  }
  function fmtPct(p) {
    p = Math.min(100, Math.max(0, p));
    return (p >= 10 || p === 0 ? Math.round(p) : p.toFixed(1)) + '%';
  }
  function dur(min) {
    if (min < 1) return Math.round(min * 60) + ' 秒';
    min = Math.round(min);
    if (min < 60) return min + ' 分钟';
    const h = Math.floor(min / 60), m = min % 60;
    if (h >= 48) return (min / 1440).toFixed(1) + ' 天';
    return h + ' 小时' + (m ? ' ' + m + ' 分' : '');
  }
  // 服务器按 tz 切好的"日"：start 是当地零点的 Unix 秒；用 UTC 取年月日，不受浏览器时区影响
  function dayLabel(start, tz) {
    const d = new Date((start + tz * 60) * 1000);
    return { md: (d.getUTCMonth() + 1) + '/' + d.getUTCDate(), wd: WEEK[d.getUTCDay()] };
  }
  // 一级之内的位置：0 = 这一级的下沿，1 = 上沿
  function levelFrac(m, v, l) {
    const c = (x) => Math.min(1, Math.max(0, x));
    const lo = [0, m.key === 'co2' ? 400 : 0, m.th[0], m.th[1], m.th[2]][l];
    const hi = [1, m.th[0], m.th[1], m.th[2], m.th[2] * 2][l];
    return c((v - lo) / (hi - lo));
  }
  const tint = (c, p) => 'color-mix(in srgb, var(' + c + ') ' + Math.round(p) + '%, var(--card2))';
  const HEAT_STOPS = ['--good', '--fair', '--poor', '--bad'];
  // 热力图配色：从"优"连续过渡到"很差"，每一级的中点正好是这一级的颜色；
  // 温湿度偏低用蓝、偏高用橙，离舒适区中点越远越深
  function heatColor(m, v) {
    if (m.band) {
      const [gl, gh, fl, fh] = m.band;
      const mid = (gl + gh) / 2;
      return tint(v < mid ? '--accent' : '--poor', 12 + 88 * Math.min(1, Math.abs(v - mid) / ((fh - fl) / 2)));
    }
    const l = levelOf(m, v);
    const b = l - 1 + levelFrac(m, v, l); // 0 … 4
    if (b <= 0.5) return tint('--good', 25 + 150 * b);
    const i = Math.min(2, Math.floor(b - 0.5));
    const f = Math.min(1, b - 0.5 - i);
    // 在 oklch 里插值：绿 → 黄 → 橙 → 红，中间不会发灰发浑
    return 'color-mix(in oklch, var(' + HEAT_STOPS[i + 1] + ') ' + Math.round(f * 100) + '%, var(' + HEAT_STOPS[i] + '))';
  }

  async function loadSummary(quiet) {
    if (!st.dev) return;
    const seq = ++st.sumSeq;
    const sp = span();
    if (!quiet) $('summary').classList.add('busy');
    try {
      const s = await api('api/v1/summary?device=' + encodeURIComponent(st.dev) + '&from=' + sp[0] + '&to=' + sp[1] + '&tz=' + tzMin());
      if (seq !== st.sumSeq) return;
      st.sum = s;
      st.sumAt = Date.now();
      if (!quiet) st.pair = null;
      renderSummary();
    } finally {
      if (seq === st.sumSeq) $('summary').classList.remove('busy');
    }
  }
  const sumDue = () => !st.sum || st.span[1] - st.span[0] <= 2 * 86400 || Date.now() - st.sumAt > SUM_STALE_MS;

  function renderSummary() {
    const s = st.sum;
    const has = !!(s && s.n);
    $('summary').hidden = !has;
    if (!has) return;
    renderOverallBar(s);
    renderSumTable(s);
    renderMetricCards();
    renderCorr(s);
    renderDaily(s);
    renderEvents(s);
  }
  // 只跟所选指标有关的几张卡片
  function renderMetricCards() {
    for (const e of document.querySelectorAll('.mname')) e.textContent = BY_KEY[st.metric].name;
    renderHeat();
    drawProfile();
    drawDist();
    pairUp();
  }
  // 相邻两张卡片只剩一张时让它占满整行，都没有就收起这一行
  function pairUp() {
    for (const d of document.querySelectorAll('.duo')) {
      const n = [...d.children].filter((c) => !c.hidden).length;
      d.hidden = n === 0;
      d.classList.toggle('solo', n === 1);
    }
  }

  function renderOverallBar(s) {
    const lv = s.overall.levels;
    const tot = lv[1] + lv[2] + lv[3] + lv[4];
    const bar = $('obar');
    bar.replaceChildren();
    for (let k = 1; k <= 4; k++) {
      if (!lv[k]) continue;
      const p = (lv[k] / tot) * 100;
      const d = el('div', null, p >= 9 ? LEVELS[k].text + ' ' + fmtPct(p) : '');
      d.style.flexGrow = lv[k];
      d.style.background = lvColor(k);
      d.classList.toggle('ink', k === 2 || k === 3); // 黄、橙底上用深字
      d.dataset.tip = LEVELS[k].text + ' ' + fmtPct(p) + ' · ' + dur(lv[k]);
      bar.appendChild(d);
    }
    $('cover').textContent = '完整度 ' + fmtPct(s.expected ? (s.covered / s.expected) * 100 : 100);
    $('cover').dataset.tip = '有数据 / 应有：' + Math.round(s.covered) + ' / ' + s.expected + ' 分钟';
  }

  // 与前期相比：温湿度给差值，其余给百分比。污染物明显变差、变好才上色
  function deltaCell(m, x, p) {
    if (!p || p.avg == null || x.avg == null) return el('td', 'flat', '–');
    const d = x.avg - p.avg, tip = prevName() + '平均 ' + fmt(p.avg, m.dec) + ' ' + m.unit;
    let text, cls = 'flat';
    if (m.band || p.avg < Math.pow(10, -m.dec) * 5) text = Math.abs(d).toFixed(m.dec);
    else {
      const k = (d / p.avg) * 100;
      text = Math.abs(k).toFixed(0) + '%';
      if (Math.abs(k) >= 10) cls = k > 0 ? 'up' : 'down';
    }
    const td = el('td', cls, /^[0.%]+$/.test(text) ? '持平' : (d > 0 ? '+' : '−') + text);
    td.dataset.tip = m.band ? tip : tip + '\n较差及以上占 ' + fmtPct(p.over);
    return td;
  }
  function trendCell(m, t) {
    if (!t) return el('td', 'flat', '–');
    const week = t.slope * 7, small = Math.abs(week) < Math.pow(10, -m.dec);
    const sure = t.p < 0.05 && !small;
    const td = el('td', sure ? '' : 'flat', sure ? (week > 0 ? '↗ +' : '↘ −') + Math.abs(week).toFixed(m.dec) + '/周' : '平稳');
    td.dataset.tip = '按 ' + t.n + ' 个数据完整的日子计算\n每周 ' + (week < 0 ? '−' : '+') + Math.abs(week).toFixed(m.dec + 1) + ' ' + m.unit
      + (sure ? '' : small ? '，变化很小' : '，还不能和随机起伏区分开');
    return td;
  }
  function renderSumTable(s) {
    const body = $('sumbody');
    body.replaceChildren();
    const withPrev = !!s.prev, withTrend = METRICS.some((m) => s.metrics[m.key] && s.metrics[m.key].trend);
    const heads = ['', '平均', withPrev && '较' + prevName(), withTrend && '走势', '中位数', 'P95', '最低', '最高'].filter((h) => h !== false);
    $('sumhead').replaceChildren(...heads.map((h) => el('th', null, h)), el('th', 'dist-h', '分级'));
    for (const m of METRICS) {
      const x = s.metrics[m.key];
      if (!x || !x.n) continue;
      const tr = el('tr');
      tr.dataset.key = m.key;
      tr.classList.toggle('sel', m.key === st.metric);
      const th = el('th');
      const dot = el('i', 'ldot');
      dot.style.background = lvColor(levelOf(m, x.avg));
      th.append(dot, m.name, el('small', null, m.unit));
      tr.append(th, el('td', null, fmt(x.avg, m.dec)));
      if (withPrev) tr.appendChild(deltaCell(m, x, s.prev.metrics[m.key]));
      if (withTrend) tr.appendChild(trendCell(m, x.trend));
      for (const [v, t] of [[x.p50], [x.p95], [x.min, x.min_ts], [x.max, x.max_ts]]) {
        const td = el('td', null, fmt(v, m.dec));
        if (t) td.dataset.tip = mdhm(t);
        tr.appendChild(td);
      }
      const td = el('td', 'dist-c');
      const dist = el('div', 'dist');
      const lvTot = x.levels.reduce((a, b) => a + b, 0);
      x.levels.forEach((n, i) => {
        if (!n) return;
        const seg = el('i');
        seg.style.flexGrow = n;
        seg.style.background = lvColor(i + 1);
        seg.dataset.tip = LEVELS[i + 1].text + ' ' + fmtPct((n / lvTot) * 100) + ' · ' + dur(n);
        dist.appendChild(seg);
      });
      td.appendChild(dist);
      tr.appendChild(td);
      clickable(tr, th, () => selectMetric(m.key));
      body.appendChild(tr);
    }
  }
  function renderSumSel() {
    for (const tr of $('sumbody').children) tr.classList.toggle('sel', tr.dataset.key === st.metric);
  }

  function renderHeat() {
    const s = st.sum, m = BY_KEY[st.metric], card = $('heatcard');
    const h = s && s.heat;
    const vals = h && h.avg[m.key];
    const cells = new Map();
    let d0 = Infinity, d1 = -Infinity;
    if (vals) {
      const off = s.tz * 60;
      h.ts.forEach((t, i) => {
        if (vals[i] == null) return;
        const d = Math.floor((t + off) / 86400);
        cells.set(d * 24 + Math.floor((((t + off) % 86400) + 86400) % 86400 / 3600), vals[i]);
        d0 = Math.min(d0, d);
        d1 = Math.max(d1, d);
      });
    }
    card.hidden = cells.size < 2 || s.to - s.from < 12 * 3600;
    if (card.hidden) return;
    d0 = Math.max(d0, d1 - 30); // 最多画最近 31 天
    const box = $('heat');
    const frag = document.createDocumentFragment();
    frag.appendChild(el('span', 'hl'));
    for (let hr = 0; hr < 24; hr++) frag.appendChild(el('span', 'hl', hr % 6 === 0 ? String(hr) : ''));
    const cell = (v, label) => {
      const c = el('span', 'c');
      if (v != null) {
        c.style.background = heatColor(m, v);
        c.dataset.tip = label + '\n' + fmt(v, m.dec) + ' ' + m.unit + ' · ' + LEVELS[levelOf(m, v)].text;
      }
      return c;
    };
    for (let d = d1; d >= d0; d--) {
      const dl = dayLabel(d * 86400 - s.tz * 60, s.tz);
      frag.appendChild(el('span', 'dl', dl.md));
      for (let hr = 0; hr < 24; hr++) frag.appendChild(cell(cells.get(d * 24 + hr), dl.md + ' ' + hr + ':00'));
    }
    const avg = s.hours[m.key];
    frag.appendChild(el('span', 'dl avg-row', '平均'));
    for (let hr = 0; hr < 24; hr++) {
      const c = cell(avg[hr], hr + ':00 平均');
      c.classList.add('avg-row');
      frag.appendChild(c);
    }
    box.replaceChildren(frag);
  }

  // ── 小图 ──
  // 画纵轴刻度和横线，返回坐标换算；lo、hi 已含余量
  function frame(box, lo, hi, L) {
    const { g, W, H } = box, T = 10, B = 22, R = 10, pw = W - L - R, ph = H - T - B;
    const y = (v) => T + ph * (1 - (v - lo) / (hi - lo));
    const yt = niceTicks(lo, hi, 4);
    g.strokeStyle = cssVar('--line');
    g.fillStyle = cssVar('--muted');
    g.lineWidth = 1;
    g.textAlign = 'right';
    g.textBaseline = 'middle';
    for (const v of yt.ticks) {
      const yy = Math.round(y(v)) + 0.5;
      g.beginPath(); g.moveTo(L, yy); g.lineTo(L + pw, yy); g.stroke();
      g.fillText(v.toFixed(yt.step < 1 ? 1 : 0), L - 8, yy);
    }
    return { L, T, pw, ph, y };
  }
  function legend(id, items) {
    $(id).replaceChildren(...items.map(([color, text, cls]) => {
      const e = el('span'), i = el('i', cls);
      i.style[cls === 'box' ? 'background' : 'borderColor'] = color;
      e.append(i, text);
      return e;
    }));
  }

  function drawProfile() {
    const s = st.sum, m = BY_KEY[st.metric], p = s && s.profile && s.profile[m.key];
    $('profcard').hidden = !(p && p.all.days);
    if ($('profcard').hidden) return;
    const split = p.work.days >= 2 && p.rest.days >= 2;
    const lines = split ? [[p.work, '--accent', '工作日', []], [p.rest, '--accent2', '周末', [6, 4]]] : [[p.all, '--accent', '中位数', []]];
    legend('proflegend', lines.map(([, c, t, dash]) => ['var(' + c + ')', t, dash.length ? 'dash' : ''])
      .concat([['var(--card2)', '多数日子的范围', 'box']]));
    const box = pen($('prof'));
    if (!box) return;
    const all = p.all.lo.concat(p.all.hi, ...lines.map((l) => l[0].mid)).filter((v) => v != null);
    let lo = Math.min(...all), hi = Math.max(...all);
    if (hi - lo < m.axis[1] / 2) { const c = (hi + lo) / 2; lo = c - m.axis[1] / 4; hi = c + m.axis[1] / 4; }
    const pad = (hi - lo) * 0.08;
    const { g } = box, f = frame(box, Math.max(m.band ? -Infinity : 0, lo - pad), hi + pad, 42);
    const x = (h) => f.L + (f.pw * (h + 0.5)) / 24;
    const hrs = [...Array(24).keys()].filter((h) => p.all.mid[h] != null);
    g.fillStyle = cssVar('--card2');
    for (const r of runsOf(hrs, hrs, 0.5)) { // 钟点连续的部分才连成一片
      const q = r.map((i) => hrs[i]);
      g.beginPath();
      q.forEach((h, k) => (k ? g.lineTo(x(h), f.y(p.all.hi[h])) : g.moveTo(x(h), f.y(p.all.hi[h]))));
      q.slice().reverse().forEach((h) => g.lineTo(x(h), f.y(p.all.lo[h])));
      g.closePath();
      g.fill();
    }
    g.lineWidth = 2;
    const hr24 = [...Array(24).keys()];
    for (const [d, c, , dash] of lines) {
      g.strokeStyle = cssVar(c);
      g.setLineDash(dash);
      for (const r of runsOf(hr24, d.mid, 0.5)) polyline(g, r.map((h) => [x(h), f.y(d.mid[h])]));
    }
    g.setLineDash([]);
    g.fillStyle = cssVar('--muted');
    g.textAlign = 'center';
    g.textBaseline = 'top';
    for (let h = 0; h < 24; h += 6) g.fillText(h + ':00', Math.max(x(h), f.L + 12), f.T + f.ph + 7);
    $('prof').tipAt = (px) => {
      const h = Math.min(23, Math.max(0, Math.floor(((px - f.L) / f.pw) * 24)));
      if (p.all.mid[h] == null) return '';
      return h + ':00–' + (h + 1) + ':00\n' + lines.map((l) => l[2] + ' ' + fmt(l[0].mid[h], m.dec)).join('　')
        + '\n多数日子 ' + fmt(p.all.lo[h], m.dec) + ' ~ ' + fmt(p.all.hi[h], m.dec) + ' ' + m.unit;
    };
  }

  function drawDist() {
    const s = st.sum, m = BY_KEY[st.metric], x = s && s.metrics[m.key], d = x && x.dist;
    $('distcard').hidden = !d;
    if (!d) return;
    const n = d.w.length, tot = d.w.reduce((a, b) => a + b, 0), top = Math.max(...d.w);
    const mid = (i) => d.lo + (i + 0.5) * d.step;
    const used = [1, 2, 3, 4].filter((k) => d.w.some((w, i) => w && levelOf(m, mid(i)) === k));
    legend('distlegend', used.map((k) => [lvColor(k), LEVELS[k].text, 'box']).concat([['var(--text)', '中位数 ' + fmt(x.p50, m.dec), '']]));
    const box = pen($('dist'));
    if (!box) return;
    const { g, W, H } = box, L = 10, T = 10, B = 22, pw = W - 20, ph = H - T - B, bw = pw / n;
    const X = (v) => L + ((v - d.lo) / d.step) * bw;
    d.w.forEach((w, i) => {
      if (!w) return;
      const h = Math.max(1, (ph * w) / top), gap = bw > 6 ? 1 : 0;
      g.fillStyle = cssVar(LEVELS[levelOf(m, mid(i))].color);
      g.beginPath();
      if (g.roundRect && bw > 8) g.roundRect(L + i * bw + gap, T + ph - h, bw - 2 * gap, h, [Math.min(4, h), Math.min(4, h), 0, 0]);
      else g.rect(L + i * bw + gap, T + ph - h, bw - 2 * gap, h);
      g.fill();
    });
    g.strokeStyle = cssVar('--line');
    g.lineWidth = 1;
    g.beginPath(); g.moveTo(L, T + ph + 0.5); g.lineTo(L + pw, T + ph + 0.5); g.stroke();
    g.strokeStyle = cssVar('--text');
    g.lineWidth = 2;
    const mx = Math.min(L + pw, Math.max(L, X(x.p50)));
    g.beginPath(); g.moveTo(mx, T); g.lineTo(mx, T + ph); g.stroke();
    g.fillStyle = cssVar('--muted');
    g.textAlign = 'center';
    g.textBaseline = 'top';
    const tk = niceTicks(d.lo, d.lo + n * d.step, Math.max(2, Math.floor(pw / 80)));
    for (const v of tk.ticks) if (X(v) > L + 12 && X(v) < L + pw - 12) g.fillText(v.toFixed(tk.step < 1 ? 1 : 0), X(v), T + ph + 7);
    const dd = d.step < 1 ? Math.max(1, m.dec) : 0;
    $('dist').tipAt = (px) => {
      const i = Math.floor((px - L) / bw);
      if (i < 0 || i >= n) return '';
      const a = (d.lo + i * d.step).toFixed(dd), b = (d.lo + (i + 1) * d.step).toFixed(dd);
      // 最外面两格并进了更远的值
      const name = i === n - 1 && x.max >= d.lo + n * d.step ? '≥ ' + a : i === 0 && x.min < d.lo ? '< ' + b : a + ' ~ ' + b;
      return name + ' ' + m.unit + '\n' + fmtPct((d.w[i] / tot) * 100) + ' · ' + dur(d.w[i]);
    };
  }

  function renderCorr(s) {
    const card = $('corrcard'), c = s.corr;
    card.hidden = !c;
    if (!c) { $('paircard').hidden = true; pairUp(); return; }
    const box = $('corr');
    const n = c.keys.length;
    box.style.gridTemplateColumns = '44px repeat(' + n + ', 1fr)';
    const frag = document.createDocumentFragment();
    frag.appendChild(el('span', 'n'));
    for (const k of c.keys) frag.appendChild(el('span', 'n', BY_KEY[k].name));
    c.keys.forEach((a, i) => {
      frag.appendChild(el('span', 'n row', BY_KEY[a].name));
      c.keys.forEach((b, j) => {
        const r = c.r[i][j];
        if (i === j) { frag.appendChild(el('span', 'c diag')); return; }
        const cellEl = el('button', 'c', r == null ? '--' : r.toFixed(2).replace(/^(-?)0\./, '$1.'));
        cellEl.dataset.pair = i + ',' + j;
        cellEl.setAttribute('aria-label', BY_KEY[a].name + ' 与 ' + BY_KEY[b].name + ' ' + (r == null ? '无' : r.toFixed(2)));
        if (r != null) {
          const p = Math.round(Math.abs(r) * 88);
          cellEl.style.background = 'color-mix(in srgb, var(' + (r >= 0 ? '--accent' : '--accent2') + ') ' + p + '%, var(--card2))';
          cellEl.classList.toggle('strong', Math.abs(r) >= 0.6);
        }
        cellEl.addEventListener('click', () => { st.pair = [i, j]; renderPair(); });
        frag.appendChild(cellEl);
      });
    });
    box.replaceChildren(frag);
    renderPair();
  }
  // 没点过格子时，显示与所选指标关系最强的一对；PM 各档本来就同升同降，不拿来当默认
  function defaultPair(c) {
    const pm = (k) => k.startsWith('pm');
    let i = c.keys.indexOf(st.metric), best = null, bv = -1;
    if (i < 0) i = 0;
    c.keys.forEach((k, j) => {
      const r = c.r[i][j];
      if (j === i || r == null || (pm(k) && pm(c.keys[i]))) return;
      if (Math.abs(r) > bv) { bv = Math.abs(r); best = [j, i]; }
    });
    return best;
  }
  function renderPair() {
    const c = st.sum && st.sum.corr;
    if (!c) return;
    const pr = st.pair || defaultPair(c);
    for (const b of $('corr').querySelectorAll('button')) pressed(b, 'on', !!pr && b.dataset.pair === pr.join(','));
    $('paircard').hidden = !pr;
    pairUp();
    if (!pr) return;
    const [i, j] = pr, a = BY_KEY[c.keys[i]], b = BY_KEY[c.keys[j]], lag = c.lag[i][j];
    const v = (r) => (r == null ? '--' : r.toFixed(2));
    $('pairname').textContent = a.name + ' 与 ' + b.name;
    $('pair').textContent = ('直线 ' + v(c.r[i][j]) + '　名次 ' + v(c.rs[i][j])
      + (lag ? '　' + (lag[0] > 0 ? b.name : a.name) + ' 晚 ' + Math.abs(lag[0]) + ' 小时时 ' + v(lag[1]) : ''));
    $('pair').dataset.tip = '直线：皮尔逊系数，看是否按比例一起变\n名次：斯皮尔曼系数，只看同升同降，不受尖峰影响\n每个点是一小时的平均';
    drawScatter(a, b);
  }
  function drawScatter(a, b) {
    const h = st.sum.heat, pts = [];
    if (h) h.ts.forEach((t, k) => { const p = h.avg[a.key][k], q = h.avg[b.key][k]; if (p != null && q != null) pts.push([p, q, t]); });
    $('scatwrap').hidden = pts.length < 6;
    if (pts.length < 6) return;
    const box = pen($('scat'));
    if (!box) return;
    const ext = (k, ax) => {
      let lo = Infinity, hi = -Infinity;
      for (const p of pts) { lo = Math.min(lo, p[k]); hi = Math.max(hi, p[k]); }
      const pad = Math.max((hi - lo) * 0.06, ax / 40);
      return [lo - pad, hi + pad];
    };
    const [x0, x1] = ext(0, a.axis[1]), [y0, y1] = ext(1, b.axis[1]);
    const { g } = box, f = frame(box, y0, y1, 42), X = (v) => f.L + (f.pw * (v - x0)) / (x1 - x0);
    g.fillStyle = withAlpha(cssVar('--accent'), pts.length > 400 ? 0.3 : 0.5);
    for (const p of pts) { g.beginPath(); g.arc(X(p[0]), f.y(p[1]), 3, 0, Math.PI * 2); g.fill(); }
    g.fillStyle = cssVar('--muted');
    g.textAlign = 'center';
    g.textBaseline = 'top';
    const tk = niceTicks(x0, x1, Math.max(2, Math.floor(f.pw / 90)));
    for (const v of tk.ticks) if (X(v) > f.L + 10 && X(v) < f.L + f.pw - 60) g.fillText(v.toFixed(tk.step < 1 ? 1 : 0), X(v), f.T + f.ph + 7);
    g.textAlign = 'right';
    g.fillText(a.name + ' →', f.L + f.pw, f.T + f.ph + 7);
    g.textAlign = 'left';
    g.fillText('↑ ' + b.name, f.L + 6, f.T - 4);
    $('scat').tipAt = (px, py) => {
      let best = null, bd = 144;
      for (const p of pts) {
        const d = (X(p[0]) - px) ** 2 + (f.y(p[1]) - py) ** 2;
        if (d < bd) { bd = d; best = p; }
      }
      return best ? mdhm(best[2]) + ' 起一小时\n' + a.name + ' ' + fmt(best[0], a.dec) + '　' + b.name + ' ' + fmt(best[1], b.dec) : '';
    };
  }

  function renderDaily(s) {
    const card = $('dailycard');
    card.hidden = s.daily.length < 2;
    pairUp();
    if (card.hidden) return;
    const keys = DAILY_KEYS.filter((k) => s.metrics[k] && s.metrics[k].n);
    const t = $('daily');
    const head = el('tr');
    head.appendChild(el('th'));
    for (const k of keys) head.appendChild(el('th', null, BY_KEY[k].name));
    const thead = el('thead');
    thead.appendChild(head);
    const tbody = el('tbody');
    for (const day of s.daily.slice().reverse()) {
      const tr = el('tr');
      const dl = dayLabel(day.start, s.tz);
      const th = el('th', null, dl.md);
      th.appendChild(el('small', null, dl.wd));
      tr.appendChild(th);
      if (day.covered < 0.75 * 1440) { // 只有半天数据的平均和整天的不好比，淡一些
        tr.className = 'part';
        th.dataset.tip = '这一天有 ' + dur(day.covered) + ' 的数据';
      }
      for (const k of keys) {
        const m = BY_KEY[k], v = day.avg[k];
        const td = el('td', null, fmt(v, m.dec));
        if (v != null) {
          td.style.color = lvInk(levelOf(m, v));
          td.dataset.tip = fmt(day.min[k], m.dec) + ' ~ ' + fmt(day.max[k], m.dec) + ' ' + m.unit;
        }
        tr.appendChild(td);
      }
      clickable(tr, th, () => focusRange(day.start, day.start + 86400));
      tbody.appendChild(tr);
    }
    t.replaceChildren(thead, tbody);
  }

  const EVENTS = [
    { key: 'episodes', text: '超标', n: (s) => s.episodes_total, list: (s) => s.episodes, note: '连续处于“较差”及以上' },
    { key: 'anomalies', text: '反常', n: (s) => s.anomalies_total, list: (s) => s.anomalies, note: '与近几周同一时刻相比明显偏高或偏低，不一定超标' },
    { key: 'ventilation', text: '换气', n: (s) => (s.ventilation ? s.ventilation.total : 0), list: (s) => (s.ventilation ? s.ventilation.items : []),
      note: '按 CO₂ 下降的快慢估算每小时换几次气，屋里有人时偏低' },
  ];
  function renderEvents(s) {
    $('evtabs').replaceChildren(...EVENTS.map((e) => {
      const b = el('button', null, e.text + ' ' + e.n(s));
      pressed(b, 'on', e.key === st.events);
      b.addEventListener('click', () => { st.events = e.key; renderEvents(s); });
      return b;
    }));
    const cur = EVENTS.find((e) => e.key === st.events), items = cur.list(s);
    let note = cur.note;
    if (cur.key === 'ventilation' && items.length) note = '中位数每小时 ' + s.ventilation.median + ' 次。' + note;
    if (cur.n(s) > items.length) note += '。列出' + (cur.key === 'ventilation' ? '最近' : '最突出') + '的 ' + items.length + ' 段';
    $('evnote').textContent = note;
    $('epnone').hidden = items.length > 0;
    $('eps').replaceChildren(...items.map((e) => eventRow(cur.key, e)));
  }
  function eventRow(kind, e) {
    const vent = kind === 'ventilation', m = BY_KEY[vent ? 'co2' : e.metric];
    const li = el('li'), dot = el('i', 'ldot'), min = (e.end - e.start) / 60;
    dot.style.background = vent ? 'var(--accent)' : lvColor(e.level);
    const val = vent ? el('span', 'peak', e.ach.toFixed(1)) : el('span', 'peak', fmt(e.peak, m.dec));
    val.appendChild(el('small', null, vent ? '次/小时' : m.unit));
    const sameDay = new Date(e.start * 1000).toDateString() === new Date((e.end - 1) * 1000).toDateString();
    let when = mdhm(e.start) + ' – ' + (sameDay ? hhmm(e.end) : mdhm(e.end)) + ' · ' + dur(kind === 'episodes' ? e.minutes : min);
    if (kind === 'anomalies') when += ' · 平时约 ' + fmt(e.usual, m.dec);
    if (vent) when += ' · ' + e.from + ' → ' + e.to + ' ppm';
    const name = el('b', null, m.name + (kind === 'anomalies' ? (e.dir > 0 ? ' 偏高' : ' 偏低') : vent ? ' 下降' : ''));
    li.append(dot, name, val, el('span', 'when', when));
    if (!vent) li.dataset.tip = (e.dir < 0 ? '最低 ' : '峰值 ') + mdhm(e.peak_ts);
    clickable(li, name, () => {
      const pad = Math.max(1800, Math.round((e.end - e.start) / 2));
      st.metric = m.key;
      renderTitle();
      renderNow();
      focusRange(e.start - pad, Math.min(e.end + pad, serverNow() + 60));
    });
    return li;
  }

  // 把曲线切到某一段（点每日、超标时段）
  function setRange(f, t) {
    if (st.range !== CUSTOM) st.base = st.range;
    st.range = CUSTOM;
    st.from = Math.floor(f / 60) * 60;
    st.to = Math.ceil(t / 60) * 60;
    writeHash(true);
    renderRanges();
    loadRange();
  }
  function focusRange(f, t) {
    setRange(f, t);
    const calm = window.matchMedia && matchMedia('(prefers-reduced-motion: reduce)').matches;
    $('chartcard').scrollIntoView({ behavior: calm ? 'auto' : 'smooth', block: 'start' });
  }
  // 往前、往后挪一个时间段。往后挪到头就回到原来那个跟着时间走的范围
  function shiftRange(dir) {
    const [f, t] = span(), d = t - f, now = serverNow();
    if (dir > 0 && t + d >= now) {
      const i = RANGES.findIndex((r) => r.span === d);
      if (i >= 0) { selectRange(i); return; }
      setRange(now + 60 - d, now + 60);
      return;
    }
    setRange(f + dir * d, t + dir * d);
  }
  function loadRange() {
    return Promise.all([loadSeries(), loadSummary()]).then(() => showError(false)).catch(() => showError(true));
  }

  // ── 加载 ──
  function showError(on) { $('err').hidden = !on; }

  async function loadDevices() {
    const d = await api('api/v1/devices');
    st.skew = d.now - Date.now() / 1000;
    st.devices = d.devices;
    const has = st.devices.length > 0;
    $('main').hidden = !has;
    $('welcome').hidden = has;
    if (!has) {
      $('ingest-url').textContent = new URL('api/v1/ingest', location.href).href;
      renderHeader();
      return false;
    }
    if (!curDev()) {
      st.dev = st.devices.slice().sort((a, b) => b.last_seen - a.last_seen)[0].id;
    }
    renderHeader();
    renderNow();
    return true;
  }

  async function loadSeries(quiet) {
    if (!st.dev) return;
    const seq = ++st.seq;
    const sp = span();
    if (!quiet) $('wrap').classList.add('busy');
    try {
      const points = Math.min(720, Math.max(60, Math.round($('wrap').clientWidth / 2)));
      const get = (f, t) => api('api/v1/series?device=' + encodeURIComponent(st.dev) + '&from=' + f + '&to=' + t
        + '&points=' + points + '&tz=' + tzMin());
      const off = prevDays() * 86400;
      const [s, pv] = await Promise.all([get(sp[0], sp[1]), st.cmp ? get(sp[0] - off, sp[1] - off) : null]);
      if (seq !== st.seq) return; // 用户已经切到别的范围了
      const at = st.hover >= 0 && st.series ? st.series.ts[st.hover] : null;
      st.series = s;
      st.prev = pv;
      st.span = sp;
      st.hover = at == null ? -1 : s.ts.indexOf(at); // 自动刷新时游标留在原来的时刻
      renderStats();
      renderExport();
      drawChart();
    } finally {
      if (seq === st.seq) $('wrap').classList.remove('busy');
    }
  }

  async function refresh(all) {
    try {
      const ok = await loadDevices();
      if (ok && (all || st.range !== CUSTOM)) {
        await Promise.all([loadSeries(!all), all || sumDue() ? loadSummary(!all) : null]);
      }
      showError(false);
    } catch (e) {
      showError(true);
    }
  }

  // ── 交互 ──
  function selectMetric(key) {
    if (key === st.metric) return;
    st.metric = key;
    st.hover = -1;
    writeHash();
    renderTitle();
    renderNow();
    renderStats();
    drawChart(); // 同一段时间的数据已经在手上，不用重新请求
    renderSumSel();
    if (!st.sum || !st.sum.n) return;
    renderMetricCards();
    st.pair = null;
    renderPair();
  }
  function selectRange(i) {
    if (i === CUSTOM) {
      if (st.range !== CUSTOM) { const [f, t] = span(); setRange(f, t); }
      return;
    }
    st.range = st.base = i;
    writeHash(true);
    renderRanges();
    loadRange();
  }
  function customChanged() {
    const f = Date.parse($('from').value) / 1000, t = Date.parse($('to').value) / 1000;
    const ok = f > 0 && t > f && t - f <= MAX_SPAN;
    for (const id of ['from', 'to']) $(id).setAttribute('aria-invalid', !ok);
    $('to').setCustomValidity(ok || !f || !t ? '' : t <= f ? '结束要晚于开始' : '一次最多看 400 天');
    if (!ok) { $('to').reportValidity(); return; }
    setRange(f, t);
  }

  // 说明气泡：带 data-tip 的元素，和自己会回答某一点是什么的小图（canvas.tipAt）
  function bindTips() {
    const pop = $('pop');
    let cur = null;
    const hide = () => { cur = null; pop.hidden = true; };
    const place = (x, y) => {
      const w = pop.offsetWidth, h = pop.offsetHeight;
      pop.style.left = Math.max(8, Math.min(x - w / 2, window.innerWidth - w - 8)) + 'px';
      pop.style.top = (y - h - 12 < 8 ? y + 18 : y - h - 12) + 'px';
    };
    const show = (text, x, y) => {
      if (!text) { hide(); return; }
      pop.textContent = text;
      pop.hidden = false;
      place(x, y);
    };
    const onPoint = (e) => {
      const t = e.target.closest ? e.target.closest('[data-tip], canvas') : null;
      if (!t || (t.tagName === 'CANVAS' && !t.tipAt)) { if (cur) hide(); return; }
      cur = t;
      if (t.tipAt) {
        const r = t.getBoundingClientRect();
        show(t.tipAt(e.clientX - r.left, e.clientY - r.top), e.clientX, e.clientY);
      } else {
        const r = t.getBoundingClientRect();
        show(t.dataset.tip, r.left + r.width / 2, r.top);
      }
    };
    document.addEventListener('pointermove', onPoint);
    document.addEventListener('pointerdown', onPoint);
    document.addEventListener('pointerleave', hide);
    document.addEventListener('focusin', (e) => {
      const t = e.target.closest('[data-tip]');
      if (!t || !e.target.matches(':focus-visible')) return;
      cur = t;
      const r = t.getBoundingClientRect();
      show(t.dataset.tip, r.left + r.width / 2, r.top);
    });
    document.addEventListener('focusout', hide);
    window.addEventListener('scroll', hide, { passive: true });
  }

  // 曲线上：移动看数值；鼠标横向拖动框选一段放大（触屏上拖动仍是看数值和滚动页面）；方向键逐点看
  function bindChart() {
    const cv = $('chart');
    const px = (e) => e.clientX - cv.getBoundingClientRect().left;
    cv.addEventListener('pointermove', (e) => {
      if (st.drag) {
        st.drag.x1 = px(e);
        if (Math.abs(st.drag.x1 - st.drag.x0) > 6) st.drag.on = true;
        if (st.drag.on) { st.hover = -1; drawChart(); return; }
      }
      hoverAt(e.clientX);
    });
    cv.addEventListener('pointerdown', (e) => {
      hoverAt(e.clientX);
      if (e.pointerType !== 'mouse' || e.button !== 0 || !st.geo) return;
      st.drag = { x0: px(e), x1: px(e), on: false };
      cv.setPointerCapture(e.pointerId);
    });
    const drop = (e) => {
      const d = st.drag;
      st.drag = null;
      if (!d || !d.on) return;
      const a = st.geo.at(Math.min(d.x0, d.x1)), b = st.geo.at(Math.max(d.x0, d.x1));
      if (e.type === 'pointerup' && b - a >= 300) setRange(a, b);
      else drawChart();
    };
    cv.addEventListener('pointerup', drop);
    cv.addEventListener('pointercancel', drop);
    cv.addEventListener('pointerleave', () => { if (!st.drag && st.hover >= 0) { st.hover = -1; drawChart(); } });
    cv.addEventListener('keydown', (e) => {
      const s = st.series;
      if (!s || !s.ts.length) return;
      if (e.key === 'Escape') { st.drag = null; st.hover = -1; drawChart(); return; }
      const dir = e.key === 'ArrowLeft' ? -1 : e.key === 'ArrowRight' ? 1 : 0;
      if (!dir) return;
      e.preventDefault();
      const avg = s.avg[st.metric], n = s.ts.length;
      for (let i = st.hover < 0 ? (dir < 0 ? n - 1 : 0) : st.hover + dir; i >= 0 && i < n; i += dir) {
        if (avg[i] != null) { st.hover = i; drawChart(); break; }
      }
    });
  }

  function redrawAll() {
    drawChart();
    if (st.sum && st.sum.n) { drawProfile(); drawDist(); renderPair(); }
  }

  // ── 更新服务器 ──
  const up = { info: null, busy: false, note: '' };
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
  function renderUpdate() {
    const u = up.info, b = $('update'), v = $('ver');
    v.hidden = !u;
    if (!u) return;
    const failed = !up.busy && u.state === 'failed';
    b.hidden = !(up.busy || u.latest);
    b.disabled = up.busy;
    b.classList.toggle('failed', failed);
    b.title = failed ? u.error + '（点击重试）' : '';
    b.textContent = up.busy ? '更新中…' : failed ? '更新失败' : '更新到 ' + u.latest;
    v.textContent = up.note || u.version;
    v.disabled = up.busy || !u.enabled;
  }
  async function loadUpdate(force) {
    up.info = await api('api/v1/update' + (force ? '?check=1' : ''));
    if (up.info.state === 'running' && !up.busy) followUpdate(up.info.version);
    renderUpdate();
  }
  async function checkNow() {
    if (up.note) return;
    up.note = '检查中…';
    renderUpdate();
    try {
      await loadUpdate(true);
      up.note = !up.info.checked ? '检查失败' : up.info.latest ? '' : '已是最新';
    } catch (e) {
      up.note = '检查失败';
    }
    if (up.info.latest) window.scrollTo({ top: 0, behavior: 'smooth' });
    renderUpdate();
    if (up.note) setTimeout(() => { up.note = ''; renderUpdate(); }, 2500);
  }
  // 服务器更新时会重启几秒，这期间的请求失败不算错
  async function followUpdate(from) {
    up.busy = true;
    renderUpdate();
    for (const end = Date.now() + 420000; Date.now() < end;) {
      await sleep(1500);
      try {
        const u = await api('api/v1/update');
        if (u.state === 'running') continue;
        if (u.version !== from) { location.reload(); return; }
        up.info = u;
        break;
      } catch (e) { /* 正在重启 */ }
    }
    up.busy = false;
    renderUpdate();
  }
  async function startUpdate() {
    // 没设网页密码时要用访问令牌证明是主人，输对一次就记在这个浏览器里
    const headers = { 'Content-Type': 'application/json' };
    let t = '', ask = '访问令牌（与设备上填的相同）';
    if (up.info.token) { try { t = localStorage.getItem('airmon-token') || ''; } catch (e) {} }
    for (;;) {
      if (up.info.token) {
        if (!t) t = (prompt(ask) || '').trim();
        if (!t) return;
        headers.Authorization = 'Bearer ' + (/^[\x21-\x7e]+$/.test(t) ? t : '-');
      }
      let r;
      try {
        r = await fetch('api/v1/update', { method: 'POST', headers, body: '{}' });
      } catch (e) { showError(true); return; }
      if (r.ok) break;
      if (r.status !== 401 || !up.info.token) { showError(true); return; }
      t = '';
      ask = '令牌不对，请重新输入';
    }
    if (t) { try { localStorage.setItem('airmon-token', t); } catch (e) {} }
    followUpdate(up.info.version);
  }

  function init() {
    readHash();
    buildRings();
    buildTiles();
    buildRanges();
    renderTitle();
    renderRanges();

    $('devsel').addEventListener('change', (e) => {
      st.dev = e.target.value;
      writeHash();
      renderHeader();
      renderNow();
      loadRange();
    });
    $('rename').addEventListener('click', async () => {
      const d = curDev();
      if (!d) return;
      const name = prompt('设备名称', d.name || d.id);
      if (name == null) return;
      try {
        await api('api/v1/devices/' + encodeURIComponent(d.id), {
          method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ name }),
        });
        await refresh(false);
      } catch (e) {
        showError(true);
      }
    });
    $('theme').addEventListener('click', () => {
      const t = document.documentElement.getAttribute('data-theme') === 'dark' ? 'light' : 'dark';
      document.documentElement.setAttribute('data-theme', t);
      try { localStorage.setItem('airmon-theme', t); } catch (e) {}
      redrawAll();
    });
    if (window.matchMedia) {
      matchMedia('(prefers-color-scheme: dark)').addEventListener('change', (e) => {
        let saved = null;
        try { saved = localStorage.getItem('airmon-theme'); } catch (err) {}
        if (saved) return;
        document.documentElement.setAttribute('data-theme', e.matches ? 'dark' : 'light');
        redrawAll();
      });
    }
    $('update').addEventListener('click', startUpdate);
    $('ver').addEventListener('click', checkNow);
    $('from').addEventListener('change', customChanged);
    $('to').addEventListener('change', customChanged);

    $('prev').addEventListener('click', () => shiftRange(-1));
    $('next').addEventListener('click', () => shiftRange(1));
    $('back').addEventListener('click', () => selectRange(st.base));
    $('cmp').addEventListener('click', () => {
      st.cmp = !st.cmp;
      writeHash();
      renderOpts();
      loadSeries().catch(() => showError(true));
    });
    $('smooth').addEventListener('click', () => {
      st.smooth = !st.smooth;
      writeHash();
      renderOpts();
      drawChart();
    });
    bindChart();
    bindTips();
    let raf = 0;
    const ro = new ResizeObserver(() => { cancelAnimationFrame(raf); raf = requestAnimationFrame(redrawAll); });
    for (const id of ['wrap', 'summary']) ro.observe($(id));

    writeHash();
    refresh(true);
    setInterval(() => refresh(false), REFRESH_MS);
    setInterval(renderAgo, 15000);
    const quiet = () => { if (!up.busy) loadUpdate(false).catch(() => {}); };
    quiet();
    setInterval(quiet, 3600000);
    document.addEventListener('visibilitychange', () => { if (!document.hidden) refresh(false); });
    // 手动改地址栏里 # 后面的参数、或者前进后退
    window.addEventListener('hashchange', () => {
      readHash();
      renderTitle();
      renderRanges();
      renderHeader();
      renderNow();
      loadRange();
    });
  }

  init();
})();
