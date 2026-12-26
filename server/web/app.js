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
    { text: '--', color: '--dim' }, { text: '优', color: '--good' }, { text: '良', color: '--fair' },
    { text: '较差', color: '--poor' }, { text: '很差', color: '--bad' },
  ];
  const RANGES = [
    { text: '1 小时', span: 3600 }, { text: '24 小时', span: 86400 }, { text: '7 天', span: 7 * 86400 },
    { text: '30 天', span: 30 * 86400 }, { text: '自定义', span: 0 },
  ];
  const CUSTOM = 4;
  const ONLINE_S = 180;   // 设备每 20 s 出一条记录并上传一次；3 分钟没消息就算离线
  const REFRESH_MS = 60000;
  const RING_LEN = 395.8; // 270° 圆弧的长度（r = 84）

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
  };
  const serverNow = () => Math.floor(Date.now() / 1000 + st.skew);
  const curDev = () => st.devices.find((d) => d.id === st.dev) || null;

  function readHash() {
    const p = new URLSearchParams(location.hash.slice(1));
    if (p.get('d')) st.dev = p.get('d');
    if (BY_KEY[p.get('m')]) st.metric = p.get('m');
    if (p.has('r')) {
      const r = parseInt(p.get('r'), 10);
      if (r >= 0 && r < RANGES.length) st.range = r;
    }
    if (st.range === CUSTOM) {
      st.from = parseInt(p.get('f'), 10) || 0;
      st.to = parseInt(p.get('t'), 10) || 0;
      if (!(st.from && st.to && st.to > st.from)) st.range = 1;
    }
  }
  function writeHash() {
    const p = new URLSearchParams();
    if (st.dev) p.set('d', st.dev);
    p.set('m', st.metric);
    p.set('r', st.range);
    if (st.range === CUSTOM) { p.set('f', st.from); p.set('t', st.to); }
    history.replaceState(null, '', '#' + p.toString());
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

  function buildTiles() {
    const box = $('tiles');
    for (const m of METRICS) {
      const b = document.createElement('button');
      b.className = 'tile';
      b.dataset.key = m.key;
      b.innerHTML = '<span class="name"></span><span class="lv"></span><span class="val"><span class="num">--</span><small></small></span>';
      b.querySelector('.name').textContent = m.name;
      b.querySelector('small').textContent = m.unit;
      b.addEventListener('click', () => selectMetric(m.key));
      box.appendChild(b);
    }
  }
  function renderNow() {
    const d = curDev();
    const rec = d && d.latest;
    // 最新一条超过 10 分钟就不当作"现在"
    const fresh = rec && serverNow() - rec.ts < 600;
    for (const b of $('tiles').children) {
      const m = BY_KEY[b.dataset.key];
      const v = fresh ? rec[m.key] : null;
      b.querySelector('.num').textContent = fmt(v, m.dec);
      b.querySelector('.lv').style.background = 'var(' + LEVELS[levelOf(m, v)].color + ')';
      b.classList.toggle('sel', m.key === st.metric);
    }
    const o = fresh ? overall(rec) : { lvl: 0, worst: null, score: -1 };
    const color = 'var(' + LEVELS[o.lvl].color + ')';
    $('lvl').textContent = LEVELS[o.lvl].text;
    $('lvl').style.color = color;
    $('worst').textContent = o.worst ? BY_KEY[o.worst].name : (rec ? '离线' : '');
    const arc = $('arc');
    arc.style.stroke = color;
    arc.style.strokeDashoffset = String(RING_LEN * (1 - Math.max(0, o.score) / 100));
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
  function renderRanges() {
    [...$('ranges').children].forEach((b, i) => b.classList.toggle('on', i === st.range));
    $('custom').hidden = st.range !== CUSTOM;
    if (st.range === CUSTOM) { $('from').value = toInput(st.from); $('to').value = toInput(st.to); }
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
  }
  function renderExport() {
    const a = $('export');
    a.hidden = !st.dev;
    if (!st.dev) return;
    const [f, t] = st.span;
    a.href = 'api/v1/export.csv?device=' + encodeURIComponent(st.dev) + '&from=' + f + '&to=' + t;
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

  function drawChart() {
    const cv = $('chart'), wrap = $('wrap');
    const W = wrap.clientWidth, H = wrap.clientHeight, dpr = window.devicePixelRatio || 1;
    if (cv.width !== Math.round(W * dpr) || cv.height !== Math.round(H * dpr)) {
      cv.width = Math.round(W * dpr);
      cv.height = Math.round(H * dpr);
    }
    const g = cv.getContext('2d');
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, W, H);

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
    g.font = '12px "PingFang SC", "Microsoft YaHei", system-ui, sans-serif';
    g.textBaseline = 'middle';

    // 舒适区间（画在网格下面）
    if (m.band) {
      g.fillStyle = withAlpha(cssVar('--good'), 0.06);
      g.fillRect(L, y(m.band[1]), pw, y(m.band[0]) - y(m.band[1]));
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

    // 数据：相邻两段隔得太远就断开
    const runs = [];
    let run = [];
    for (let i = 0; i < ts.length; i++) {
      if (avg[i] == null) continue;
      if (run.length && ts[i] - ts[run[run.length - 1]] > step * 2.5) { runs.push(run); run = []; }
      run.push(i);
    }
    if (run.length) runs.push(run);
    const cx = (i) => x(ts[i] + step / 2);

    g.save();
    g.beginPath();
    g.rect(L, T - 2, pw, ph + 4);
    g.clip();
    if (step > 20) {
      g.fillStyle = withAlpha(cAcc, 0.16);
      for (const r of runs) {
        if (r.length < 2) continue;
        g.beginPath();
        r.forEach((i, k) => (k ? g.lineTo(cx(i), y(mx[i])) : g.moveTo(cx(i), y(mx[i]))));
        for (let k = r.length - 1; k >= 0; k--) g.lineTo(cx(r[k]), y(mn[r[k]]));
        g.closePath();
        g.fill();
      }
    }
    g.strokeStyle = cAcc;
    g.fillStyle = cAcc;
    g.lineWidth = 2;
    g.lineJoin = 'round';
    for (const r of runs) {
      if (r.length === 1) {
        g.beginPath();
        g.arc(cx(r[0]), y(avg[r[0]]), 2.5, 0, Math.PI * 2);
        g.fill();
        continue;
      }
      g.beginPath();
      r.forEach((i, k) => (k ? g.lineTo(cx(i), y(avg[i])) : g.moveTo(cx(i), y(avg[i]))));
      g.stroke();
    }
    g.restore();

    // 游标
    const tip = $('tip');
    const h = st.hover;
    if (h >= 0 && h < ts.length && avg[h] != null) {
      const hx = cx(h), hy = y(avg[h]);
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
      let html = '<span class="rng">' + when + '</span>&nbsp; <b>' + fmt(avg[h], m.dec) + '</b> ' + m.unit;
      if (step > 20 && mn[h] !== mx[h]) html += '<br><span class="rng">' + fmt(mn[h], m.dec) + ' ~ ' + fmt(mx[h], m.dec) + '</span>';
      tip.innerHTML = html;
      tip.hidden = false;
      const tw = tip.offsetWidth;
      tip.style.left = Math.min(Math.max(hx - tw / 2, 0), W - tw) + 'px';
    } else {
      tip.hidden = true;
    }
    st.geo = { L, pw, cx, n: ts.length };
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
    renderHeat();
    renderCorr(s);
    renderDaily(s);
    renderEpisodes(s);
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
      d.title = LEVELS[k].text + ' ' + fmtPct(p) + ' · ' + dur(lv[k]);
      bar.appendChild(d);
    }
    $('cover').textContent = '完整度 ' + fmtPct(s.expected ? (s.covered / s.expected) * 100 : 100);
    $('cover').title = Math.round(s.covered) + ' / ' + s.expected + ' 分钟';
  }

  function renderSumTable(s) {
    const body = $('sumbody');
    body.replaceChildren();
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
      tr.appendChild(th);
      for (const [v, t] of [[x.avg], [x.p50], [x.p95], [x.min, x.min_ts], [x.max, x.max_ts]]) {
        const td = el('td', null, fmt(v, m.dec));
        if (t) td.title = mdhm(t);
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
        seg.title = LEVELS[i + 1].text + ' ' + fmtPct((n / lvTot) * 100) + ' · ' + dur(n);
        dist.appendChild(seg);
      });
      td.appendChild(dist);
      tr.appendChild(td);
      tr.addEventListener('click', () => selectMetric(m.key));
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
    $('heatname').textContent = m.name;
    d0 = Math.max(d0, d1 - 30); // 最多画最近 31 天
    const box = $('heat');
    const frag = document.createDocumentFragment();
    frag.appendChild(el('span', 'hl'));
    for (let hr = 0; hr < 24; hr++) frag.appendChild(el('span', 'hl', hr % 6 === 0 ? String(hr) : ''));
    const cell = (v, label) => {
      const c = el('span', 'c');
      if (v != null) {
        c.style.background = heatColor(m, v);
        c.title = label + '  ' + fmt(v, m.dec) + ' ' + m.unit;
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

  function renderCorr(s) {
    const card = $('corrcard'), c = s.corr;
    card.hidden = !c;
    if (!c) return;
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
        const cellEl = el('span', 'c', r == null ? '--' : r.toFixed(2).replace(/^(-?)0\./, '$1.'));
        if (r != null) {
          const p = Math.round(Math.abs(r) * 88);
          cellEl.style.background = 'color-mix(in srgb, var(' + (r >= 0 ? '--accent' : '--poor') + ') ' + p + '%, var(--card2))';
          cellEl.classList.toggle('strong', Math.abs(r) >= 0.6);
          cellEl.title = BY_KEY[a].name + ' · ' + BY_KEY[b].name + '  ' + r.toFixed(2);
        }
        frag.appendChild(cellEl);
      });
    });
    box.replaceChildren(frag);
  }

  function renderDaily(s) {
    const card = $('dailycard');
    card.hidden = s.daily.length < 2;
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
      for (const k of keys) {
        const m = BY_KEY[k], v = day.avg[k];
        const td = el('td', null, fmt(v, m.dec));
        if (v != null) {
          td.style.color = lvColor(levelOf(m, v));
          td.title = fmt(day.min[k], m.dec) + ' ~ ' + fmt(day.max[k], m.dec) + ' ' + m.unit;
        }
        tr.appendChild(td);
      }
      tr.addEventListener('click', () => focusRange(day.start, day.start + 86400));
      tbody.appendChild(tr);
    }
    t.replaceChildren(thead, tbody);
  }

  function renderEpisodes(s) {
    const list = $('eps');
    list.replaceChildren();
    $('epnone').hidden = s.episodes.length > 0;
    $('epcount').textContent = s.episodes_total ? String(s.episodes_total) : '';
    for (const e of s.episodes) {
      const m = BY_KEY[e.metric];
      const li = el('li');
      const dot = el('i', 'ldot');
      dot.style.background = lvColor(e.level);
      const peak = el('span', 'peak', fmt(e.peak, m.dec));
      peak.appendChild(el('small', null, m.unit));
      const sameDay = new Date(e.start * 1000).toDateString() === new Date((e.end - 1) * 1000).toDateString();
      const when = mdhm(e.start) + ' – ' + (sameDay ? hhmm(e.end) : mdhm(e.end)) + ' · ' + dur(e.minutes);
      li.append(dot, el('b', null, m.name), peak, el('span', 'when', when));
      li.title = '峰值 ' + mdhm(e.peak_ts);
      li.addEventListener('click', () => {
        const pad = Math.max(1800, Math.round((e.end - e.start) / 2));
        st.metric = e.metric;
        renderTitle();
        renderNow();
        focusRange(e.start - pad, e.end + pad);
      });
      list.appendChild(li);
    }
  }

  // 把曲线切到某一段（点每日、超标时段）
  function focusRange(f, t) {
    st.range = CUSTOM;
    st.from = Math.floor(f / 60) * 60;
    st.to = Math.ceil(t / 60) * 60;
    writeHash();
    renderRanges();
    loadRange();
    $('wrap').closest('.card').scrollIntoView({ behavior: 'smooth', block: 'start' });
  }
  function loadRange() {
    return Promise.all([loadSeries(), loadSummary()]).catch(() => showError(true));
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

  async function loadSeries() {
    if (!st.dev) return;
    const seq = ++st.seq;
    const sp = span();
    const points = Math.min(720, Math.max(60, Math.round($('wrap').clientWidth / 2)));
    const s = await api('api/v1/series?device=' + encodeURIComponent(st.dev) + '&from=' + sp[0] + '&to=' + sp[1] + '&points=' + points);
    if (seq !== st.seq) return; // 用户已经切到别的范围了
    st.series = s;
    st.span = sp;
    st.hover = -1;
    renderStats();
    renderExport();
    drawChart();
  }

  async function refresh(all) {
    try {
      const ok = await loadDevices();
      if (ok && (all || st.range !== CUSTOM)) {
        await Promise.all([loadSeries(), all || sumDue() ? loadSummary(!all) : null]);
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
    renderHeat();
  }
  function selectRange(i) {
    if (i === CUSTOM && st.range !== CUSTOM) {
      [st.from, st.to] = span();
    }
    st.range = i;
    writeHash();
    renderRanges();
    loadRange();
  }
  function customChanged() {
    const f = Date.parse($('from').value) / 1000, t = Date.parse($('to').value) / 1000;
    if (!(f > 0 && t > f)) return;
    st.from = Math.floor(f);
    st.to = Math.floor(t);
    writeHash();
    loadRange();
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
      drawChart();
    });
    if (window.matchMedia) {
      matchMedia('(prefers-color-scheme: dark)').addEventListener('change', (e) => {
        let saved = null;
        try { saved = localStorage.getItem('airmon-theme'); } catch (err) {}
        if (saved) return;
        document.documentElement.setAttribute('data-theme', e.matches ? 'dark' : 'light');
        drawChart();
      });
    }
    $('update').addEventListener('click', startUpdate);
    $('ver').addEventListener('click', checkNow);
    $('from').addEventListener('change', customChanged);
    $('to').addEventListener('change', customChanged);

    const cv = $('chart');
    cv.addEventListener('pointermove', (e) => hoverAt(e.clientX));
    cv.addEventListener('pointerdown', (e) => hoverAt(e.clientX));
    cv.addEventListener('pointerleave', () => { if (st.hover >= 0) { st.hover = -1; drawChart(); } });
    new ResizeObserver(() => drawChart()).observe($('wrap'));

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
