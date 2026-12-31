#ifndef SHOT_HOST_TEST_INCLUDES_H
#define SHOT_HOST_TEST_INCLUDES_H
#include <stdint.h>
typedef struct { uint32_t CYCCNT; } test_dwt_t;
typedef struct { uint32_t State; } CAN_HandleTypeDef;
typedef struct { uint32_t StdId, IDE, RTR, DLC; } CAN_TxHeaderTypeDef;
extern test_dwt_t test_dwt;
extern uint32_t test_uid, test_primask;
extern CAN_HandleTypeDef hcan2;
#define DWT (&test_dwt)
#define UID_BASE ((uintptr_t)&test_uid)
#define CAN_ID_STD 0U
#define CAN_RTR_DATA 0U
#define HAL_CAN_STATE_LISTENING 2U
#define HAL_OK 0U
static inline uint32_t __get_PRIMASK(void) { return test_primask; }
static inline void __disable_irq(void) { test_primask = 1U; }
static inline void __set_PRIMASK(uint32_t state) { test_primask = state; }
static inline void __DMB(void) { }
uint32_t HAL_GetTick(void);
uint32_t HAL_CAN_GetTxMailboxesFreeLevel(CAN_HandleTypeDef *can);
uint32_t HAL_CAN_AddTxMessage(CAN_HandleTypeDef *can, CAN_TxHeaderTypeDef *header,
                             uint8_t bytes[8], uint32_t *mailbox);
#endif
