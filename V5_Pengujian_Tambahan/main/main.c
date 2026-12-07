
#define BASELINE_MODE 1      /* 1 = baseline tanpa task pesaing (15 kombinasi), 0 = 360 kombinasi dengan pesaing */
#if BASELINE_MODE
  #define SCEN_NAME "baseline_no_competitor"
#else
  #define SCEN_NAME "with_competitor"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_system.h"
#include "sdkconfig.h"
#if !BASELINE_MODE
#include "calib_table.h"
#endif

#if defined(CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS) && defined(CONFIG_FREERTOS_USE_TRACE_FACILITY)
  #define HAVE_STATS 1
#else
  #define HAVE_STATS 0
#endif

#define REQUIRE_STATS 1      /* 1 = run-time stats HARUS aktif (data CPU ikut). 0 = HARUS mati */

#if CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ != 240
#error "CPU harus 240 MHz (sama dengan kalibrasi beban). Hapus sdkconfig, lalu build ulang."
#endif
#if CONFIG_FREERTOS_HZ != 1000
#error "Tick harus 1000 Hz. Hapus sdkconfig, lalu build ulang."
#endif
#if REQUIRE_STATS && !HAVE_STATS
#error "REQUIRE_STATS=1 tetapi run-time stats mati di sdkconfig."
#endif
#if !REQUIRE_STATS && HAVE_STATS
#error "REQUIRE_STATS=0 tetapi run-time stats aktif di sdkconfig."
#endif

#if BASELINE_MODE
  #define N_COMBOS 15
#else
  #define N_COMBOS 360
#endif

/* ================= PENGATURAN ================= */
#define RUN_TEST      0      /* 1 = uji kecil, 0 = pengambilan penuh */
#define RUN_FIRST_ID  1      /* lanjut setelah reset: ubah id awal */
#define RUN_LAST_ID   N_COMBOS
/* ============================================== */

#if RUN_TEST
  #define N_PER_RUN  20
  #define TS_SECONDS 6
#else
  #define N_PER_RUN  100
  #define TS_SECONDS 30
#endif

#define N_RUNS          5
#define WARMUP          10
#define MAXREC          (N_PER_RUN + 2)
#define COMP_PERIOD_MS  7
#define MAIN_WORK_ITER  500
#define MAIN_PRIO       5
#define N_COMP_MAX      4
#define TS_MAX          60
#define CPU_MHZ         CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ

typedef struct {
    int64_t  ready_us, in_us, finish_us;
    uint32_t tst_cyc;
    int8_t   core;
    uint8_t  state;    /* 0 kosong, 1 ready, 2 switch-in */
    uint8_t  pair_ok, prev, fin, late;
} rec_t;

typedef struct {
    uint16_t id;
    uint8_t  pinned, load, count, prio, ts;
    uint16_t period_ms;
    uint32_t iter;
    uint16_t actual_x100;
    int8_t   core_sel;   /* 0 / 1 = pinned ke core itu, -1 = unpinned */
} plan_t;

typedef struct {
    uint32_t idle[2];
    uint64_t comp, mainc;
    int64_t  t_us;
    bool     ok;
} snap_t;

static rec_t s_rec[MAXREC];
static struct { void *tcb; uint32_t cyc; uint8_t pending; } s_out[2];
static void *volatile s_main;
static void *volatile s_comp[N_COMP_MAX];
static volatile bool     s_en, s_go;
static volatile int      s_n, s_last_ready;
static volatile uint32_t s_done_n, s_comp_iter, s_period_ms, s_sink;
static volatile uint32_t s_comp_ran[N_COMP_MAX][2];
static TaskHandle_t s_orch;

/* ---------- rencana kombinasi (pemetaan sama dengan Versi 2 dan 3) ---------- */
#if BASELINE_MODE
/* baseline: tanpa task pesaing. idx%3: 0 = pinned core 0, 1 = pinned core 1, 2 = unpinned; idx/3 = periode */
static bool plan_get(int idx, plan_t *p)
{
    static const uint16_t PERIODS[5] = {5, 10, 20, 50, 100};
    if (idx < 0 || idx >= N_COMBOS) {
        return false;
    }
    int a = idx % 3, pi = idx / 3;
    p->id = (uint16_t)(idx + 1);
    p->core_sel = (a == 0) ? 0 : (a == 1) ? 1 : -1;
    p->pinned = (a != 2);
    p->load = 0;
    p->count = 0;
    p->prio = 0;
    p->period_ms = PERIODS[pi];
    p->ts = 0;
    p->iter = 0;
    p->actual_x100 = 0;
    return true;
}
#else
static bool plan_get(int idx, plan_t *p)
{
    static const uint8_t  LOADS[3]   = {20, 50, 80};
    static const uint8_t  COUNTS[4]  = {1, 2, 3, 4};
    static const uint8_t  PRIOS[3]   = {4, 5, 6};
    static const uint16_t PERIODS[5] = {5, 10, 20, 50, 100};
    if (idx < 0 || idx >= N_COMBOS) {
        return false;
    }
    int a = idx % 2, pr = (idx / 2) % 3, c = (idx / 6) % 4, l = (idx / 24) % 3, pi = (idx / 72) % 5;
    p->id = (uint16_t)(idx + 1);
    p->pinned = (a == 0);
    p->core_sel = p->pinned ? 1 : -1;
    p->load = LOADS[l];
    p->count = COUNTS[c];
    p->prio = PRIOS[pr];
    p->period_ms = PERIODS[pi];
    p->ts = (pi == 2) && (c == 0 || c == 3) && (pr >= 1);   /* 24 kombinasi untuk deret waktu CPU */
    p->iter = 0;
    p->actual_x100 = 0;
    for (int i = 0; i < CALIB_N; i++) {
        const calib_entry_t *e = &CALIB_TABLE[i];
        if (e->pinned == p->pinned && e->load == p->load && e->count == p->count && e->prio == p->prio) {
            p->iter = e->iter;
            p->actual_x100 = e->actual_x100;
            return true;
        }
    }
    return false;
}
#endif

/* ---------- hook scheduler ---------- */
void IRAM_ATTR exp_hook_out(void *tcb)
{
    if (!s_en) {
        return;
    }
    int c = esp_cpu_get_core_id();
    s_out[c].tcb = tcb;
    s_out[c].pending = 1;
    s_out[c].cyc = esp_cpu_get_cycle_count();   /* dibaca terakhir */
}

void IRAM_ATTR exp_hook_in(void *tcb)
{
    uint32_t cyc = esp_cpu_get_cycle_count();   /* dibaca pertama */
    if (!s_en) {
        return;
    }
    int c = esp_cpu_get_core_id();
    if (tcb == s_main) {
        int j = s_last_ready;
        if (j >= 0 && s_rec[j].state == 1) {
            rec_t *r = &s_rec[j];
            r->in_us   = esp_timer_get_time();
            r->core    = (int8_t)c;
            r->pair_ok = s_out[c].pending;
            r->tst_cyc = cyc - s_out[c].cyc;
            void *pv = s_out[c].tcb;
            uint8_t k = 1;                       /* idle / sistem */
            if (pv == s_main) {
                k = 3;
            } else {
                for (int i = 0; i < N_COMP_MAX; i++) {
                    if (pv == s_comp[i]) {
                        k = 2;
                    }
                }
            }
            r->prev  = k;
            r->state = 2;
        }
    }
    s_out[c].pending = 0;
}

void IRAM_ATTR exp_hook_ready(void *tcb)
{
    if (!s_en || tcb != s_main) {
        return;
    }
    int idx = (int)s_done_n - WARMUP;
    if (idx < 0 || idx >= s_n) {
        return;
    }
    if (s_rec[idx].state == 0) {
        s_rec[idx].ready_us = esp_timer_get_time();
        s_rec[idx].state = 1;
        s_last_ready = idx;
    }
}

/* ---------- beban: perkalian integer, wraparound unsigned ---------- */
static void burst(uint32_t n)
{
    uint32_t x = 12345u;
    for (uint32_t i = 0; i < n; i++) {
        x = x * 1664525u + 1013904223u;
    }
    s_sink = x;
}

static void comp_task(void *arg)
{
    int k = (int)(intptr_t)arg;
    TickType_t last = xTaskGetTickCount();
    for (;;) {
        burst(s_comp_iter);
        s_comp_ran[k][esp_cpu_get_core_id()]++;     /* core saat burst selesai */
        vTaskDelayUntil(&last, pdMS_TO_TICKS(COMP_PERIOD_MS));
    }
}

/* ---------- task utama: dibangunkan vTaskDelayUntil ---------- */
static void main_task_delay(void *arg)
{
    const TickType_t per = pdMS_TO_TICKS(s_period_ms);
    while (!s_go) {
        vTaskDelay(1);
    }
    TickType_t last = xTaskGetTickCount();
    if (s_n > 0) {
        s_en = true;
    }
    for (;;) {
        vTaskDelayUntil(&last, per);
        burst(MAIN_WORK_ITER);
        int idx = (int)s_done_n - WARMUP;
        s_done_n++;
        /* rilis berikutnya sudah jatuh tempo saat pekerjaan ini selesai? (resolusi 1 tick) */
        TickType_t now = xTaskGetTickCount();
        uint8_t late = ((int32_t)(now - (TickType_t)(last + per)) >= 0) ? 1 : 0;
        if (idx >= 0 && idx < s_n) {
            s_rec[idx].finish_us = esp_timer_get_time();
            s_rec[idx].fin = 1;
            s_rec[idx].late = late;
            if (idx == s_n - 1) {
                xTaskNotifyGive(s_orch);
            }
        }
    }
}

/* ---------- statistik waktu CPU (hanya jika run-time stats aktif) ---------- */
static void take_snap(snap_t *s, int ncomp)
{
    memset(s, 0, sizeof(*s));
#if HAVE_STATS
    UBaseType_t cap = uxTaskGetNumberOfTasks() + 4;
    TaskStatus_t *a = malloc(cap * sizeof(TaskStatus_t));
    if (a == NULL) {
        return;
    }
    uint32_t tot = 0;
    UBaseType_t n = uxTaskGetSystemState(a, cap, &tot);
    int found = 0;
    for (UBaseType_t i = 0; i < n; i++) {
        for (int k = 0; k < ncomp; k++) {
            if (a[i].xHandle == (TaskHandle_t)s_comp[k]) {
                s->comp += a[i].ulRunTimeCounter;
                found++;
            }
        }
        if (a[i].xHandle == (TaskHandle_t)s_main) {
            s->mainc = a[i].ulRunTimeCounter;
            found++;
        }
        if (strcmp(a[i].pcTaskName, "IDLE0") == 0) {
            s->idle[0] = a[i].ulRunTimeCounter;
        }
        if (strcmp(a[i].pcTaskName, "IDLE1") == 0) {
            s->idle[1] = a[i].ulRunTimeCounter;
        }
    }
    free(a);
    s->t_us = esp_timer_get_time();
    s->ok = (found == ncomp + 1);
#else
    (void)ncomp;
#endif
}

#if HAVE_STATS
static void cpu_pct(const snap_t *a, const snap_t *b, double *c0, double *c1, double *comp, double *mn)
{
    double win = (double)(b->t_us - a->t_us);
    *c0   = (1.0 - (double)(uint32_t)(b->idle[0] - a->idle[0]) / win) * 100.0;
    *c1   = (1.0 - (double)(uint32_t)(b->idle[1] - a->idle[1]) / win) * 100.0;
    *comp = (double)(b->comp - a->comp) / win * 100.0;
    *mn   = (double)(b->mainc - a->mainc) / win * 100.0;
}
#endif

/* ---------- keluaran CSV ---------- */
static void fld64(int ok, int64_t v)
{
    if (ok) {
        printf("%" PRId64, v);
    }
    putchar(',');
}

static void fldi(int ok, int v)
{
    if (ok) {
        printf("%d", v);
    }
    putchar(',');
}

static void print_header(void)
{
    printf("experiment_id,session_id,release_mode,affinity,workload_target,workload_actual,"
           "competitor_count,competitor_priority,priority_level,main_priority,main_period_ms,"
           "offset_idx,offset_us,sample_no,ideal_release_us,ready_us,start_us,finish_us,"
           "tst_cyc,tst_us,jitter_us,dispatch_us,execution_us,main_core,prev_task,"
           "deadline_miss,overrun,total_iterations,tst_valid,jitter_valid,invalid_reason,"
           "ready_delay_us,pin_core\n");
}

static const char *prev_name(uint8_t k)
{
    return k == 1 ? "idle_or_system" : k == 2 ? "competitor" : k == 3 ? "main" : "";
}

/* frekuensi CPU yang sebenarnya, diukur dari cycle counter terhadap esp_timer */
static uint32_t measure_cpu_mhz(void)
{
    int64_t t0 = esp_timer_get_time();
    uint32_t c0 = esp_cpu_get_cycle_count();
    vTaskDelay(pdMS_TO_TICKS(200));
    int64_t t1 = esp_timer_get_time();
    uint32_t c1 = esp_cpu_get_cycle_count();
    uint32_t dt = (uint32_t)(t1 - t0);
    return ((uint32_t)(c1 - c0) + dt / 2) / dt;
}

static void emit(const plan_t *p, const char *session, int run_idx, int n, int sbase,
                 const snap_t *s0, const snap_t *s1)
{
    const int64_t per = (int64_t)p->period_ms * 1000;
    const char *lvl = (p->count == 0) ? "none" : (p->prio < 5 ? "lower" : (p->prio == 5 ? "equal" : "higher"));
    int64_t anchor = 0;
    int anchor_i = -1;
    /* jangkar = nilai terkecil dari (ready_us - i x periode), supaya ready_delay >= 0 */
    for (int i = 0; i < n; i++) {
        if (s_rec[i].state >= 1) {
            int64_t a = s_rec[i].ready_us - (int64_t)i * per;
            if (anchor_i < 0 || a < anchor) {
                anchor = a;
                anchor_i = i;
            }
        }
    }
    uint32_t n_tst = 0, n_jit = 0, n_miss = 0, n_ovr = 0, core_cnt[2] = {0, 0};

    for (int idx = 0; idx < n; idx++) {
        const rec_t *r = &s_rec[idx];
        bool has_ideal = (anchor_i >= 0);
        int64_t ideal = 0;
        if (has_ideal) {
            ideal = anchor + (int64_t)idx * per;
        }

        const char *why = "";
        bool hasr = false, hass = false, hasf = false, hast = false;
        int tstv = 0, jitv = 0, dm = -1, ovr = -1;

        if (r->state == 2) {
            hasr = true;
            hass = true;
            hast = (r->pair_ok != 0);
            tstv = hast && r->prev != 3;
            jitv = 1;
            if (!hast) {
                why = "no_adjacent_switch_out";
            } else if (r->prev == 3) {
                why = "prev_equals_main";
            }
            if (!has_ideal) {
                jitv = 0;
                if (!*why) {
                    why = "no_ideal_schedule";
                }
            } else if (r->in_us < ideal) {
                jitv = 0;
                if (!*why) {
                    why = "negative_jitter_audit";
                }
            } else if (r->in_us < r->ready_us) {
                jitv = 0;
                if (!*why) {
                    why = "ready_after_start";
                }
            }
        } else if (r->state == 1) {
            hasr = true;
            why = "no_switch_in";
        } else {
            why = "no_ready_event";          /* rilis yang menumpuk (task belum sempat blocked) */
        }
        if (r->fin) {
            hasf = true;
            if (has_ideal) {
                dm = (r->finish_us > ideal + per) ? 1 : 0;
            }
            ovr = r->late ? 1 : 0;
        } else if (!*why) {
            why = "no_finish";
        }
        if (tstv) {
            n_tst++;
        }
        if (jitv) {
            n_jit++;
        }
        if (dm == 1) {
            n_miss++;
        }
        if (ovr == 1) {
            n_ovr++;
        }
        if (hass && (r->core == 0 || r->core == 1)) {
            core_cnt[(int)r->core]++;
        }

        printf("%u,%s,%s,%s,%u,%u.%02u,%u,%u,%s,%d,%u,%d,%d,%d,",
               (unsigned)p->id, session, "delayuntil",
               p->pinned ? "pinned" : "unpinned", (unsigned)p->load,
               (unsigned)(p->actual_x100 / 100), (unsigned)(p->actual_x100 % 100),
               (unsigned)p->count, (unsigned)p->prio, lvl, MAIN_PRIO,
               (unsigned)p->period_ms, run_idx, 0, sbase + idx + 1);
        fld64(has_ideal, ideal);
        fld64(hasr, r->ready_us);
        fld64(hass, r->in_us);
        fld64(hasf, r->finish_us);
        if (hast) {
            printf("%" PRIu32, r->tst_cyc);
        }
        putchar(',');
        if (hast) {
            uint64_t ns = (uint64_t)r->tst_cyc * 1000ULL / CPU_MHZ;
            printf("%" PRIu64 ".%03" PRIu64, (uint64_t)(ns / 1000ULL), (uint64_t)(ns % 1000ULL));
        }
        putchar(',');
        fld64(hass && has_ideal, r->in_us - ideal);
        fld64(hasr && hass, r->in_us - r->ready_us);
        fld64(hass && hasf, r->finish_us - r->in_us);
        fldi(hass, r->core);
        printf("%s,", hass ? prev_name(r->prev) : "");
        fldi(dm >= 0, dm);
        fldi(ovr >= 0, ovr);
        printf("%" PRIu32 ",%d,%d,%s,", p->iter, tstv, jitv, why);
        if (hasr && has_ideal) {
            printf("%" PRId64, r->ready_us - ideal);
        }
        printf(",%d\n", (int)p->core_sel);
        if ((idx % 25) == 24) {
            vTaskDelay(1);
        }
    }
    printf("#DIAG id=%u off=%d mode=delayuntil tst_valid=%" PRIu32 " jitter_valid=%" PRIu32
           " deadline_miss=%" PRIu32 " overrun=%" PRIu32 " core0=%" PRIu32 " core1=%" PRIu32 "\n",
           (unsigned)p->id, run_idx, n_tst, n_jit, n_miss, n_ovr, core_cnt[0], core_cnt[1]);
    printf("#COMPCORE id=%u off=%d mode=delayuntil", (unsigned)p->id, run_idx);
    for (int k = 0; k < p->count; k++) {
        printf(" k%d=c0:%" PRIu32 "/c1:%" PRIu32, k, s_comp_ran[k][0], s_comp_ran[k][1]);
    }
    printf("\n");
#if HAVE_STATS
    if (s0->ok && s1->ok) {
        double c0, c1, cp, mn;
        cpu_pct(s0, s1, &c0, &c1, &cp, &mn);
        printf("#CPURUN id=%u mode=delayuntil off=%d win_ms=%" PRId64 " core0=%.2f core1=%.2f comp=%.2f main=%.3f\n",
               (unsigned)p->id, run_idx, (s1->t_us - s0->t_us) / 1000, c0, c1, cp, mn);
    } else {
        printf("#CPURUN id=%u mode=delayuntil off=%d invalid=1\n", (unsigned)p->id, run_idx);
    }
#else
    (void)s0;
    (void)s1;
#endif
}

/* ---------- penyiapan dan pembersihan task ---------- */
static void reset_state(const plan_t *p, int n)
{
    s_en = false;
    s_go = false;
    s_main = NULL;
    s_n = n;
    memset(s_rec, 0, sizeof(s_rec));
    memset(s_out, 0, sizeof(s_out));
    for (int k = 0; k < N_COMP_MAX; k++) {
        s_comp[k] = NULL;
        s_comp_ran[k][0] = 0;
        s_comp_ran[k][1] = 0;
    }
    s_done_n = 0;
    s_last_ready = -1;
    s_comp_iter = p->iter;
    s_period_ms = p->period_ms;
}

static TaskHandle_t setup_tasks(const plan_t *p)
{
    BaseType_t core = (p->core_sel >= 0) ? (BaseType_t)p->core_sel : tskNO_AFFINITY;
    for (int k = 0; k < p->count; k++) {
        TaskHandle_t h = NULL;
        xTaskCreatePinnedToCore(comp_task, "comp", 2048, (void *)(intptr_t)k, p->prio, &h, core);
        s_comp[k] = h;
    }
    vTaskDelay(pdMS_TO_TICKS(50));
    s_orch = xTaskGetCurrentTaskHandle();
    ulTaskNotifyTake(pdTRUE, 0);
    TaskHandle_t m = NULL;
    xTaskCreatePinnedToCore(main_task_delay, "main_t", 3072, NULL, MAIN_PRIO, &m, core);
    vTaskDelay(pdMS_TO_TICKS(30));
    s_main = m;
    return m;
}

static void teardown_tasks(const plan_t *p, TaskHandle_t m)
{
    s_en = false;
    vTaskDelete(m);
    for (int k = 0; k < p->count; k++) {
        vTaskDelete((TaskHandle_t)s_comp[k]);
    }
    vTaskDelay(pdMS_TO_TICKS(50));
    s_main = NULL;
}

/* ---------- satu run (rekam sampel) ---------- */
static void run_one(const plan_t *p, const char *session, int run_idx, int n, int sbase)
{
    reset_state(p, n);
    TaskHandle_t m = setup_tasks(p);

    snap_t s0, s1;
    take_snap(&s0, p->count);
    s_go = true;

    uint32_t to_ms = (uint32_t)(WARMUP + n + 30) * p->period_ms + 3000;
    bool done = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(to_ms)) > 0;
    take_snap(&s1, p->count);

    teardown_tasks(p, m);
    if (!done) {
        printf("#WARN id=%u run=%d timeout\n", (unsigned)p->id, run_idx);
    }
    emit(p, session, run_idx, n, sbase, &s0, &s1);
}

#if HAVE_STATS
/* ---------- deret waktu CPU per detik (tanpa rekam sampel) ---------- */
static void run_ts(const plan_t *p)
{
    static double v[TS_MAX][4];
    reset_state(p, 0);
    TaskHandle_t m = setup_tasks(p);

    snap_t prev, cur;
    take_snap(&prev, p->count);
    s_go = true;
    int nt = 0;
    for (int t = 0; t < TS_SECONDS && t < TS_MAX; t++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        take_snap(&cur, p->count);
        if (prev.ok && cur.ok) {
            cpu_pct(&prev, &cur, &v[nt][0], &v[nt][1], &v[nt][2], &v[nt][3]);
            nt++;
        }
        prev = cur;
    }
    teardown_tasks(p, m);
    /* cetak setelah pengukuran selesai, supaya UART tidak mengganggu statistik */
    for (int t = 0; t < nt; t++) {
        printf("#CPUTS id=%u t=%d core0=%.2f core1=%.2f comp=%.2f main=%.3f\n",
               (unsigned)p->id, t + 1, v[t][0], v[t][1], v[t][2], v[t][3]);
    }
    printf("#TSEND,%u,%d\n", (unsigned)p->id, nt);
}
#endif

static void run_combo(int idx, const char *session)
{
    plan_t p;
    if (!plan_get(idx, &p)) {
        printf("#ERR idx=%d tidak ada/kalibrasi hilang\n", idx);
        return;
    }
    for (int r = 0; r < N_RUNS; r++) {
        run_one(&p, session, r, N_PER_RUN, r * N_PER_RUN);
    }
    printf("#END,%u,%d,delayuntil\n", (unsigned)p.id, N_RUNS * N_PER_RUN);
#if HAVE_STATS
    if (p.ts) {
        run_ts(&p);
    }
#endif
}

void app_main(void)
{
    vTaskPrioritySet(NULL, 10);
    char session[9];
    snprintf(session, sizeof(session), "%08" PRIx32, esp_random());
    vTaskDelay(pdMS_TO_TICKS(5000));

    uint32_t mhz = measure_cpu_mhz();
    if (mhz < 236 || mhz > 244) {
        for (;;) {
            printf("#ERR CPU terukur %u MHz, bukan 240 MHz. Pengambilan data dihentikan. "
                   "Hapus sdkconfig, build ulang.\n", (unsigned)mhz);
            vTaskDelay(pdMS_TO_TICKS(2000));
        }
    }

    printf("#SESSION %s mode=%s combos=%d warmup=%d runs=%d n_per_run=%d ts_seconds=%d release=delayuntil scenario=%s\n",
           session, RUN_TEST ? "TEST" : "FULL", N_COMBOS, WARMUP, N_RUNS, N_PER_RUN, TS_SECONDS, SCEN_NAME);
    printf("#CONFIG HZ=%d CPU=%dMHz cpu_terukur=%uMHz idf=%s run_time_stats=%s comp_period_ms=%d\n",
           CONFIG_FREERTOS_HZ, CPU_MHZ, (unsigned)mhz, esp_get_idf_version(), HAVE_STATS ? "aktif" : "mati",
           COMP_PERIOD_MS);
    print_header();

#if RUN_TEST
#if BASELINE_MODE
    static const int test_idx[] = {0, 1, 2, 12, 13, 14};   /* id 1-3 (5 ms) dan id 13-15 (100 ms) */
#else
    static const int test_idx[] = {70, 71, 146, 176, 177, 288, 289};   /* id 71, 72, 147, 177, 178, 289, 290 */
#endif
    for (size_t i = 0; i < sizeof(test_idx) / sizeof(test_idx[0]); i++) {
        run_combo(test_idx[i], session);
    }
#else
    for (int id = RUN_FIRST_ID; id <= RUN_LAST_ID; id++) {
        run_combo(id - 1, session);
    }
#endif
    printf("#SESSION_DONE %s\n", session);
}
