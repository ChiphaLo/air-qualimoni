"""汇总里用到的统计方法。只依赖标准库，不碰数据库，输入输出都是普通的列表和数，便于单独测试。

各函数对缺测（None）、长短不一的记录、时间上的空白都要给出合理结果：宁可返回 None，也不给没有依据的数。
"""
from __future__ import annotations

import math
from bisect import bisect_left
from statistics import median


# ── 分布 ──────────────────────────────────────────────────

def weighted_quantile(bins, p):
    """bins 是按值升序的 [(值, 权重)]；返回累计权重首次达到 p（0–1）的那个值（加权的最近秩法）"""
    total = sum(w for _, w in bins)
    if total <= 0:
        return None
    need, acc = p * total - 1e-9, 0
    for v, w in bins:
        acc += w
        if acc >= need:
            return v
    return bins[-1][0]


def _nice_step(raw, least):
    if raw <= least:
        return least
    p = 10.0 ** math.floor(math.log10(raw))
    return next(s * p for s in (1, 2, 5, 10) if s * p >= raw * (1 - 1e-9))


def distribution(bins, least, want=30):
    """画直方图用的粗分箱。横轴取 P0.5–P99.5，两头更远的值并进最外面的箱，免得几个尖峰把主体压扁。
    返回 {"lo", "step", "w"}：第 i 箱是 [lo+i·step, lo+(i+1)·step)，w 与输入权重同单位。"""
    if not bins:
        return None
    a, b = weighted_quantile(bins, 0.005), weighted_quantile(bins, 0.995)
    step = _nice_step((b - a) / want, least)
    first = math.floor(a / step + 1e-6)
    n = math.floor(b / step + 1e-6) - first + 1
    out = [0] * n
    for v, w in bins:
        out[min(n - 1, max(0, math.floor(v / step + 1e-6) - first))] += w
    return {"lo": round(first * step, 6), "step": round(step, 6), "w": out}


# ── 相关 ──────────────────────────────────────────────────

def pearson(xs, ys):
    n = len(xs)
    if n < 3:
        return None
    mx, my = sum(xs) / n, sum(ys) / n
    dx, dy = [x - mx for x in xs], [y - my for y in ys]
    vx, vy = sum(d * d for d in dx), sum(d * d for d in dy)
    # 有一项几乎是常数，相关系数没有意义
    if vx <= 1e-12 * n * max(1.0, mx * mx) or vy <= 1e-12 * n * max(1.0, my * my):
        return None
    r = sum(a * b for a, b in zip(dx, dy)) / math.sqrt(vx * vy)
    return max(-1.0, min(1.0, r))


def ranks(xs):
    """名次，从 1 起；相同的值取平均名次"""
    order = sorted(range(len(xs)), key=xs.__getitem__)
    out = [0.0] * len(xs)
    i = 0
    while i < len(order):
        j = i
        while j + 1 < len(order) and xs[order[j + 1]] == xs[order[i]]:
            j += 1
        for k in range(i, j + 1):
            out[order[k]] = (i + j) / 2.0 + 1
        i = j + 1
    return out


def spearman(xs, ys):
    return pearson(ranks(xs), ranks(ys))


def paired(xs, ys, lag=0):
    """取出两列都有值的位置；lag > 0 时拿 x[i] 配 y[i+lag]，即看 y 是否晚 lag 格跟上来"""
    if lag >= 0:
        p = [(x, y) for x, y in zip(xs, ys[lag:]) if x is not None and y is not None]
    else:
        p = [(x, y) for x, y in zip(xs[-lag:], ys) if x is not None and y is not None]
    return [x for x, _ in p], [y for _, y in p]


def best_lag(xs, ys, r0, max_lag=6, min_pairs=48, gain=0.1, least=0.4):
    """错开几格后相关性明显变强时返回 (格数, 系数)，否则 None。xs、ys 是等间隔的，缺测为 None"""
    best = None
    for lag in range(-max_lag, max_lag + 1):
        if lag == 0:
            continue
        a, b = paired(xs, ys, lag)
        r = pearson(a, b) if len(a) >= min_pairs else None
        if r is not None and (best is None or abs(r) > abs(best[1])):
            best = (lag, r)
    if best and abs(best[1]) >= least and abs(best[1]) >= abs(r0 or 0) + gain:
        return best
    return None


# ── 走势 ──────────────────────────────────────────────────

def trend(points, min_n=7):
    """逐日平均的长期走势。points 是 [(第几天, 值)]，天数可以不连续。

    斜率用 Theil–Sen（所有两两斜率的中位数），个别反常的日子带不偏它；是否真有走势用 Mann–Kendall 检验，
    并按去掉走势后相邻两天的自相关放大方差——今天和昨天本来就像，不修正会把随机起伏当成走势。
    返回 {"slope": 每天变化, "p": 显著性, "n": 天数}；天数不够返回 None。"""
    n = len(points)
    if n < min_n:
        return None
    slopes, s = [], 0
    for i in range(n - 1):
        xi, yi = points[i]
        for xj, yj in points[i + 1:]:
            slopes.append((yj - yi) / (xj - xi))
            s += (yj > yi) - (yj < yi)
    slope = median(slopes)
    counts = {}
    for _, y in points:
        counts[y] = counts.get(y, 0) + 1
    var = (n * (n - 1) * (2 * n + 5) - sum(c * (c - 1) * (2 * c + 5) for c in counts.values())) / 18.0
    if var <= 0:
        return {"slope": 0.0, "p": 1.0, "n": n}
    rest = [y - slope * x for x, y in points]
    near = [(a, b) for (xa, _), (xb, _), a, b in zip(points, points[1:], rest, rest[1:]) if xb - xa == 1]
    rho = pearson([a for a, _ in near], [b for _, b in near]) if len(near) >= 5 else None
    if rho and rho > 0:
        rho = min(rho, 0.9)
        var *= (1 + rho) / (1 - rho)
    z = (s - (s > 0) + (s < 0)) / math.sqrt(var)
    return {"slope": slope, "p": math.erfc(abs(z) / math.sqrt(2)), "n": n}


# ── 日内规律 ───────────────────────────────────────────────

def quantile(sorted_vals, p):
    """普通分位数，相邻两个值之间线性插值"""
    k = (len(sorted_vals) - 1) * p
    i = int(k)
    if i + 1 >= len(sorted_vals):
        return sorted_vals[-1]
    return sorted_vals[i] + (sorted_vals[i + 1] - sorted_vals[i]) * (k - i)


def day_profile(hours, vals):
    """hours 是当地时间从 1970-01-01 起的第几小时，vals 是对应的小时平均。
    返回 {"all"|"work"|"rest": {"mid", "lo", "hi", "days"}}，各 24 个数：中位数、P25、P75。
    周末只按星期几分，不认节假日和调休。"""
    box = {k: [[] for _ in range(24)] for k in ("all", "work", "rest")}
    days = {k: set() for k in box}
    for h, v in zip(hours, vals):
        if v is None:
            continue
        d = h // 24
        kind = "rest" if (d + 4) % 7 in (0, 6) else "work"   # 1970-01-01 是星期四
        for k in ("all", kind):
            box[k][h % 24].append(v)
            days[k].add(d)
    out = {}
    for k, cols in box.items():
        cols = [sorted(x) for x in cols]
        out[k] = {"days": len(days[k])}
        for name, p in (("mid", 0.5), ("lo", 0.25), ("hi", 0.75)):
            out[k][name] = [quantile(x, p) if x else None for x in cols]
    return out


# ── 异常 ──────────────────────────────────────────────────

BASE_BEFORE_D, BASE_AFTER_D = 21, 14   # 拿前三周、后两周同一时刻前后的数当"平时"
BASE_MIN_DAYS = 5


def anomalies(slots, vals, floor, per_day, t_from, k=4.0):
    """与平时同一时刻相比明显反常的时段。

    slots 是当地时间的格号（升序，每天 per_day 格），vals 是各格平均，t_from 之前的格只当基准、不报告。
    "同一时刻"取本格和前后各一格：按整点钟头比的话，每天 11:45 开始做饭这类固定的起伏也会被当成反常。
    平时水平用中位数，正常起伏用 MAD，两者都不会被异常本身带偏；floor 是这项指标有意义的最小起伏，
    免得平时极稳时把一点点变化也报出来。"""
    base = {}        # (周, 一天里第几格) → (中位数, 起伏) 或 None
    by_slot = [([], []) for _ in range(per_day)]
    for s, v in zip(slots, vals):
        if v is not None:
            d, r = divmod(s, per_day)
            by_slot[r][0].append(d)
            by_slot[r][1].append(v)

    def usual(week, r):
        key = (week, r)
        if key not in base:
            days, xs = set(), []
            for q in (r - 1, r, r + 1):
                ds, vs = by_slot[q % per_day]
                a = bisect_left(ds, week * 7 - BASE_BEFORE_D)
                b = bisect_left(ds, week * 7 + 7 + BASE_AFTER_D)
                days.update(ds[a:b])
                xs += vs[a:b]
            base[key] = None
            if len(days) >= BASE_MIN_DAYS:
                mid = median(xs)
                base[key] = (mid, max(floor, 1.4826 * median([abs(x - mid) for x in xs])))
        return base[key]

    out, cur = [], None
    for s, v in zip(slots, vals):
        if s < t_from or v is None:
            continue
        d, r = divmod(s, per_day)
        u = usual(d // 7, r)
        if u is None:
            continue
        z = (v - u[0]) / u[1]
        if abs(z) < k:
            continue
        up = 1 if z > 0 else -1
        if cur and cur["dir"] == up and s - cur["last"] <= 2:   # 中间最多隔一格
            cur["last"] = s
        else:
            cur = {"first": s, "last": s, "dir": up, "score": 0.0}
            out.append(cur)
        if abs(z) > cur["score"]:
            cur.update(score=abs(z), peak=v, peak_slot=s, usual=u[0])
    return out


# ── 换气 ──────────────────────────────────────────────────

OUTDOOR_CO2 = 430.0    # 与设备 CO₂ 校准用的室外值一致


def air_changes(points, step, outdoor=OUTDOOR_CO2):
    """从 CO₂ 下降的快慢估算换气次数（次/小时）。points 是 [(时刻, 平均 ppm)]，间隔 step 秒，可以有空白。

    没有人呼出 CO₂ 时，室内比室外高出的部分按 exp(−换气次数·t) 衰减，取对数后拟合直线，斜率就是换气次数。
    屋里还有人时下降变慢，估出来偏低。只用下降够多（高出的部分至少去掉三成）、贴合直线（R² ≥ 0.9）的段。"""
    if not points:
        return []
    c0 = min(outdoor, min(v for _, v in points))
    out, i, n = [], 0, len(points)
    while i < n:
        if points[i][1] < c0 + 250:
            i += 1
            continue
        low, j = points[i][1], i
        while j + 1 < n and points[j + 1][0] - points[j][0] <= 2 * step:
            v = points[j + 1][1]
            if v > low + 10 or v < c0 + 60:
                break
            low = min(low, v)
            j += 1
        seg = points[i:j + 1]
        nxt = j + 1
        top = max(v for _, v in seg)
        a = max(k for k, (_, v) in enumerate(seg) if v - c0 >= 0.95 * (top - c0))   # 去掉开始下降前的平台
        b = min(range(len(seg)), key=lambda k: seg[k][1])
        seg = seg[a:b + 1]
        i = nxt
        if len(seg) < 4 or seg[-1][1] - c0 > 0.7 * (seg[0][1] - c0):
            continue
        xs = [(t - seg[0][0]) / 3600.0 for t, _ in seg]
        ys = [math.log(v - c0) for _, v in seg]
        r = pearson(xs, ys)
        if r is None or r >= 0 or r * r < 0.9:
            continue
        mx, my = sum(xs) / len(xs), sum(ys) / len(ys)
        ach = -sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sum((x - mx) ** 2 for x in xs)
        out.append({"start": seg[0][0], "end": seg[-1][0] + step, "from": seg[0][1], "to": seg[-1][1],
                    "ach": ach, "r2": r * r})
    return out
