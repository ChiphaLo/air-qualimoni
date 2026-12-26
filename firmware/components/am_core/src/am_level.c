#include "am_types.h"

/* 分级阈值是界面提示用的经验值，不是法规判定：
 *   PM2.5 / PM10 取 HJ 633 空气质量分指数 50/100/150 对应的 24 h 浓度限值；
 *   CO2 取常见室内通风建议值；VOC / NOx 指数以 Sensirion 算法的典型均值 100 / 1 为基准。 */
typedef struct {
    float b1, b2, b3; /* v < b1 优，< b2 良，< b3 较差，否则很差 */
} am_thresh_t;

static const am_thresh_t s_thresh[AM_M_COUNT] = {
    [AM_M_PM1] = {35.f, 75.f, 115.f},
    [AM_M_PM25] = {35.f, 75.f, 115.f},
    [AM_M_PM4] = {35.f, 75.f, 115.f},
    [AM_M_PM10] = {50.f, 150.f, 250.f},
    [AM_M_CO2] = {800.f, 1200.f, 2000.f},
    [AM_M_VOC] = {150.f, 250.f, 400.f},
    [AM_M_NOX] = {20.f, 150.f, 300.f},
};

/* 温湿度按舒适区间分级，只有 优 / 良 / 较差 三档，不参与综合分级 */
typedef struct {
    float good_lo, good_hi, fair_lo, fair_hi;
} am_band_t;

static const am_band_t s_band_temp = {18.f, 26.f, 16.f, 28.f};
static const am_band_t s_band_rh = {40.f, 60.f, 30.f, 70.f};

static const am_metric_info_t s_info[AM_M_COUNT] = {
    [AM_M_PM1] = {"pm1", "µg/m³", 1, 0.f, 20.f},
    [AM_M_PM25] = {"pm25", "µg/m³", 1, 0.f, 20.f},
    [AM_M_PM4] = {"pm4", "µg/m³", 1, 0.f, 20.f},
    [AM_M_PM10] = {"pm10", "µg/m³", 1, 0.f, 20.f},
    [AM_M_CO2] = {"co2", "ppm", 0, 400.f, 400.f},
    [AM_M_TEMP] = {"t", "°C", 1, -40.f, 4.f},
    [AM_M_RH] = {"rh", "%", 1, 0.f, 10.f},
    [AM_M_VOC] = {"voc", "", 0, 0.f, 100.f},
    [AM_M_NOX] = {"nox", "", 0, 0.f, 10.f},
};

const am_metric_info_t *am_metric_info(am_metric_t m)
{
    return (m >= 0 && m < AM_M_COUNT) ? &s_info[m] : NULL;
}

static bool is_band_metric(am_metric_t m)
{
    return m == AM_M_TEMP || m == AM_M_RH;
}

am_level_t am_level_of(am_metric_t m, float v)
{
    if (m < 0 || m >= AM_M_COUNT || v != v) {
        return AM_LVL_UNKNOWN;
    }
    if (is_band_metric(m)) {
        const am_band_t *b = (m == AM_M_TEMP) ? &s_band_temp : &s_band_rh;
        if (v >= b->good_lo && v <= b->good_hi) {
            return AM_LVL_GOOD;
        }
        if (v >= b->fair_lo && v <= b->fair_hi) {
            return AM_LVL_FAIR;
        }
        return AM_LVL_POOR;
    }
    const am_thresh_t *t = &s_thresh[m];
    if (v < t->b1) {
        return AM_LVL_GOOD;
    }
    if (v < t->b2) {
        return AM_LVL_FAIR;
    }
    if (v < t->b3) {
        return AM_LVL_POOR;
    }
    return AM_LVL_BAD;
}

bool am_level_bounds(am_metric_t m, float b[3])
{
    if (m < 0 || m >= AM_M_COUNT || is_band_metric(m)) {
        return false;
    }
    b[0] = s_thresh[m].b1;
    b[1] = s_thresh[m].b2;
    b[2] = s_thresh[m].b3;
    return true;
}

bool am_level_comfort(am_metric_t m, float *lo, float *hi)
{
    if (!is_band_metric(m)) {
        return false;
    }
    const am_band_t *b = (m == AM_M_TEMP) ? &s_band_temp : &s_band_rh;
    *lo = b->good_lo;
    *hi = b->good_hi;
    return true;
}

static float lerp_score(float v, float lo, float hi, float s_lo, float s_hi)
{
    if (hi <= lo) {
        return s_hi;
    }
    float k = (v - lo) / (hi - lo);
    if (k < 0.f) {
        k = 0.f;
    }
    if (k > 1.f) {
        k = 1.f;
    }
    return s_lo + (s_hi - s_lo) * k;
}

int am_score_of(am_metric_t m, float v)
{
    if (m < 0 || m >= AM_M_COUNT || v != v) {
        return -1;
    }
    float s;
    if (is_band_metric(m)) {
        const am_band_t *b = (m == AM_M_TEMP) ? &s_band_temp : &s_band_rh;
        float mid = (b->good_lo + b->good_hi) * 0.5f;
        float d = v > mid ? v - mid : mid - v;
        float d_good = (b->good_hi - b->good_lo) * 0.5f;
        float d_fair = (b->fair_hi - b->fair_lo) * 0.5f;
        if (d <= d_good) {
            s = lerp_score(d, 0.f, d_good, 100.f, 75.f);
        } else if (d <= d_fair) {
            s = lerp_score(d, d_good, d_fair, 75.f, 50.f);
        } else {
            s = lerp_score(d, d_fair, d_fair * 2.f, 50.f, 25.f);
        }
    } else {
        const am_thresh_t *t = &s_thresh[m];
        if (v < t->b1) {
            s = lerp_score(v, 0.f, t->b1, 100.f, 75.f);
        } else if (v < t->b2) {
            s = lerp_score(v, t->b1, t->b2, 75.f, 50.f);
        } else if (v < t->b3) {
            s = lerp_score(v, t->b2, t->b3, 50.f, 25.f);
        } else {
            s = lerp_score(v, t->b3, t->b3 * 2.f, 25.f, 0.f);
        }
    }
    return (int)(s + 0.5f);
}

static const am_metric_t s_overall[] = {AM_M_PM25, AM_M_PM10, AM_M_CO2, AM_M_VOC, AM_M_NOX};

am_level_t am_level_overall(const am_values_t *s, am_metric_t *worst)
{
    am_level_t lvl = AM_LVL_UNKNOWN;
    int worst_score = 101;
    for (size_t i = 0; i < sizeof(s_overall) / sizeof(s_overall[0]); i++) {
        am_metric_t m = s_overall[i];
        if (!(s->valid & AM_BIT(m))) {
            continue;
        }
        int sc = am_score_of(m, s->v[m]);
        if (sc >= 0 && sc < worst_score) {
            worst_score = sc;
            lvl = am_level_of(m, s->v[m]);
            if (worst) {
                *worst = m;
            }
        }
    }
    return lvl;
}

int am_score_overall(const am_values_t *s)
{
    int best = -1;
    for (size_t i = 0; i < sizeof(s_overall) / sizeof(s_overall[0]); i++) {
        am_metric_t m = s_overall[i];
        if (!(s->valid & AM_BIT(m))) {
            continue;
        }
        int sc = am_score_of(m, s->v[m]);
        if (sc >= 0 && (best < 0 || sc < best)) {
            best = sc;
        }
    }
    return best;
}

void am_civil_from_ts(uint32_t ts, int *year, int *mon, int *day, int *hour, int *min, int *sec)
{
    uint32_t days = ts / 86400u;
    uint32_t rem = ts % 86400u;
    /* Howard Hinnant, days_from_civil 的逆运算 */
    int64_t z = (int64_t)days + 719468;
    int64_t era = z / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int y = (int)yoe + (int)era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp < 10 ? mp + 3 : mp - 9;
    if (year) {
        *year = y + (m <= 2);
    }
    if (mon) {
        *mon = (int)m;
    }
    if (day) {
        *day = (int)d;
    }
    if (hour) {
        *hour = (int)(rem / 3600u);
    }
    if (min) {
        *min = (int)(rem % 3600u / 60u);
    }
    if (sec) {
        *sec = (int)(rem % 60u);
    }
}
