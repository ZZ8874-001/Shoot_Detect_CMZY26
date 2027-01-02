/* 宿主原生流式回放驱动（P1）：读取 GateProfile 二进制与原始 u16 码流，
 * 按指定切片大小喂入 GateDetector，并在每片后以因果历史适配器运行 Service。
 * 用法: gate_replay_host <gate_profile.bin> <raw_u16.bin> [feed_chunk] [max_service]
 * 输出：RESULT ... 与 DIAG ... 行，供 Python 校验脚本解析。 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gate_detector.h"

typedef struct {
    const uint16_t *raw;
    uint64_t length;
    uint64_t available; /* 已喂入的样本数（因果历史：不可读未来样本） */
} host_history_t;

static gate_history_status_t Host_Read(void *ctx, uint64_t first, uint16_t count,
                                       uint16_t *out, uint16_t *got)
{
    host_history_t *h = (host_history_t *)ctx;
    *got = 0U;
    if (first >= h->available) return GATE_HIST_BUSY;
    if (first >= h->length) return GATE_HIST_EXPIRED;
    uint64_t avail = h->available - first;
    if (avail > h->length - first) avail = h->length - first;
    uint16_t n = (avail < count) ? (uint16_t)avail : count;
    memcpy(out, h->raw + first, (size_t)n * sizeof(uint16_t));
    *got = n;
    return GATE_HIST_OK;
}

static void PrintResult(const gate_result_t *r)
{
    printf("RESULT");
    printf(" seq=%" PRIu32, r->sequence);
    printf(" in=%" PRIu64, r->in_q16);
    printf(" out=%" PRIu64, r->out_q16);
    printf(" center=%" PRIu64, r->center_q16);
    printf(" w=%" PRId32, r->w_q16);
    printf(" w30=%" PRId32, r->w30_q16);
    printf(" w70=%" PRId32, r->w70_q16);
    printf(" w357=%" PRId32, r->w357_q16);
    printf(" indur=%" PRId32, r->entry_dur_q16);
    printf(" outdur=%" PRId32, r->exit_dur_q16);
    printf(" ampin=%" PRId32, r->amp_in_q16);
    printf(" ampout=%" PRId32, r->amp_out_q16);
    printf(" jump=%" PRId32, r->jump_ratio_q16);
    printf(" asym=%" PRId32, r->asymmetry_q16);
    printf(" edge=%" PRId32, r->edge_ratio_q16);
    printf(" fill=%" PRId32, r->fill_q16);
    printf(" drop=%" PRId32, r->drop_q16);
    printf(" prepost=%" PRId32, r->pre_to_post_q16);
    printf(" shaperms=%" PRId32, r->shape_rms_q16);
    printf(" pre=%" PRId32, r->pre_level);
    printf(" top=%" PRId32, r->top_level);
    printf(" end=%" PRId32, r->end_level);
    printf(" post=%" PRId32, r->post_level);
    printf(" speed_reason=%" PRId32, (int32_t)r->speed_reason);
    printf(" speed=%" PRIu32, r->speed_mm_s);
    printf(" speed_valid=%u class=%u reason=%u flags=%u tail=%u seg=%u\n",
           (unsigned)r->speed_valid, (unsigned)r->classification, (unsigned)r->reason,
           (unsigned)r->flags, (unsigned)r->tail_ok, (unsigned)r->segment);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s profile.bin raw_u16.bin [feed_chunk] [max_service]\n", argv[0]);
        return 2;
    }
    uint32_t feed_chunk = (argc > 3) ? (uint32_t)strtoul(argv[3], NULL, 0) : 64U;
    uint32_t max_service = (argc > 4) ? (uint32_t)strtoul(argv[4], NULL, 0) : 4096U;
    if (feed_chunk == 0U) feed_chunk = 64U;

    gate_profile_t profile;
    FILE *fp = fopen(argv[1], "rb");
    if (fp == NULL) { fprintf(stderr, "cannot open profile\n"); return 3; }
    size_t rd = fread(&profile, 1U, sizeof(profile), fp);
    fclose(fp);
    gate_profile_error_t perr = GATE_PROFILE_OK;
    if (rd != sizeof(profile) || (!GateProfile_Parse((const uint8_t *)&profile, (uint32_t)rd,
                                                     &profile, &perr))) {
        fprintf(stderr, "profile invalid: %d\n", (int)perr);
        return 4;
    }

    fp = fopen(argv[2], "rb");
    if (fp == NULL) { fprintf(stderr, "cannot open raw\n"); return 5; }
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return 5; }
    long size = ftell(fp);
    if (size < 0) { fclose(fp); return 5; }
    rewind(fp);
    size_t n = (size_t)size / sizeof(uint16_t);
    uint16_t *raw = (uint16_t *)malloc((n == 0U ? 1U : n) * sizeof(uint16_t));
    if (raw == NULL) { fclose(fp); return 5; }
    if (fread(raw, sizeof(uint16_t), n, fp) != n) { free(raw); fclose(fp); return 5; }
    fclose(fp);

    host_history_t hist = { raw, (uint64_t)n, 0U };
    gate_history_t adapter = { Host_Read, &hist };
    GateDetector_Init(&profile, &adapter);

    uint64_t pos = 0U;
    while (pos < (uint64_t)n) {
        uint32_t chunk = (n - pos > feed_chunk) ? feed_chunk : (uint32_t)(n - pos);
        hist.available = pos + chunk;
        if (!GateDetector_OnSamples(1U, pos, raw + pos, chunk)) {
            fprintf(stderr, "OnSamples failed\n");
            free(raw);
            return 6;
        }
        pos += chunk;
        uint32_t calls = 0U;
        gate_result_t result;
        for (;;) {
            uint32_t busy_calls = 0U;
            while (GateDetector_HasWork() && calls < max_service) {
                const gate_detector_diag_t *d0 = GateDetector_Diagnostics();
                uint32_t busy0 = d0->history_busy;
                GateDetector_Service();
                ++calls;
                const gate_detector_diag_t *d1 = GateDetector_Diagnostics();
                if (d1->history_busy != busy0) {
                    ++busy_calls;
                    if (busy_calls > 4U) break; /* 等待未来历史，先喂下一片 */
                } else {
                    busy_calls = 0U;
                }
            }
            while (GateDetector_PopResult(&result)) PrintResult(&result);
            if (!GateDetector_HasWork() || calls >= max_service) break;
            /* 若剩余任务都在等待未来历史，跳出等下一片。 */
            const gate_detector_diag_t *d = GateDetector_Diagnostics();
            (void)d;
            break;
        }
    }
    const gate_detector_diag_t *diag = GateDetector_Diagnostics();
    printf("DIAG samples=%" PRIu32 " filtered=%" PRIu32 " segments=%" PRIu32
           " resets=%" PRIu32 " warmups=%" PRIu32 " candidates=%" PRIu32
           " guard=%" PRIu32 " long=%" PRIu32 " merged=%" PRIu32
           " peak_ovf=%" PRIu32 " task_ovf=%" PRIu32 " task_abort=%" PRIu32
           " pairs=%" PRIu32 " tasks=%" PRIu32 " reported=%" PRIu32
           " confirmed=%" PRIu32 " suspect=%" PRIu32 " merged_cls=%" PRIu32
           " rejected=%" PRIu32 " busy=%" PRIu32 " expired=%" PRIu32
           " pending_max=%" PRIu32 " state=%" PRIu32 " work=%u\n",
           diag->samples, diag->filtered_points, diag->segments, diag->discontinuity_resets,
           diag->warmups, diag->candidates, diag->guard_ignored, diag->long_disturbance,
           diag->merged_peaks, diag->peak_overflow, diag->task_overflow, diag->task_aborted,
           diag->pairs, diag->tasks_created, diag->results_reported,
           diag->confirmed, diag->suspect, diag->merged, diag->rejected,
           diag->history_busy, diag->history_expired, diag->peak_pending_max,
           GateDetector_StateSize(), GateDetector_HasWork() ? 1U : 0U);
    free(raw);
    return 0;
}
