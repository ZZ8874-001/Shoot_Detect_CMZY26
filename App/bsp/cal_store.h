#ifndef APP_CAL_STORE_H
#define APP_CAL_STORE_H

#include <stdbool.h>
#include <stdint.h>

#define CAL_STORE_BASE UINT32_C(0x0801D000)
#define CAL_STORE_PAGE_SIZE 2048U
#define CAL_STORE_SLOT_SIZE 6144U
#define CAL_STORE_PAYLOAD_MAX 1536U
#define CAL_STORE_NONE UINT32_MAX
typedef enum { CAL_SLOT_EMPTY=0, CAL_SLOT_WRITING, CAL_SLOT_VALID, CAL_SLOT_CORRUPT, CAL_SLOT_INCOMPATIBLE } cal_slot_state_t;
typedef enum { CAL_STORE_IDLE=0, CAL_STORE_ERASING, CAL_STORE_WRITING, CAL_STORE_VERIFYING,
               CAL_STORE_COMMITTING, CAL_STORE_DONE, CAL_STORE_FAILED } cal_store_state_t;
typedef struct {
    uint32_t state, reason, active_slot, target_slot, slot_a, slot_b;
    uint32_t sequence, loaded, saves, errors, offset, length;
} cal_store_metrics_t;
extern volatile cal_store_metrics_t s_store;

/* 下层只读/单页擦除/一次64位编程，由硬件或宿主故障注入实现。 */
bool CalFlash_Read(uint32_t address, void *data, uint32_t size);
bool CalFlash_Erase(uint32_t address);
bool CalFlash_Program(uint32_t address, uint64_t data);
bool CalFlash_HandleNmi(void);
void CalStore_Init(void);
bool CalStore_Load(void *payload, uint32_t size);
bool CalStore_LoadChecked(void *payload,uint32_t size,bool (*accept)(const void *));
/* 按容量/实际记录长度加载：支持旧688 B schema1/2与更大schema3负载，失败可回退另一副本。 */
typedef bool (*cal_store_accept_t)(const void *payload, uint32_t length);
bool CalStore_LoadPayload(void *payload, uint32_t capacity, uint32_t *length,
                          cal_store_accept_t accept);
/* 已载入同一有效记录时确认SAVE完成，不重复擦写，也不增加saves。 */
bool CalStore_ConfirmLoaded(void);
/* 调用方必须先停ADC/输出并完成电源确认；回读和空区扫描不修复/擦写。 */
bool CalStore_Request(const void *payload, uint32_t size);
void CalStore_Service(bool power_ok);
void CalStore_Cancel(void);

#endif
