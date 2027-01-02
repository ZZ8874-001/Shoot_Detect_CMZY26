#include "cal_store.h"
#include <string.h>

#define STORE_MAGIC UINT32_C(0x43414C35)
#define STORE_FORMAT 1U
#define STORE_HARDWARE UINT32_C(0x04320501) /* L432 / CH5 differential / 前端格式1 */
#define STORE_HEADER_SIZE 64U
#define STORE_STARTED UINT64_C(0x5354415254414231)
#define STORE_COMMITTED UINT64_C(0x434F4D4D49544142)

typedef struct {
    uint64_t started, committed;
    uint32_t magic, format, length, hardware, sequence, payload_crc, header_crc, reserved;
    uint64_t pad[2];
} store_header_t;
_Static_assert(sizeof(store_header_t)==STORE_HEADER_SIZE,"persistent header ABI");
_Static_assert(CAL_STORE_BASE+2U*CAL_STORE_SLOT_SIZE==UINT32_C(0x08020000),"calibration partition bounds");
_Static_assert(CAL_STORE_SLOT_SIZE%CAL_STORE_PAGE_SIZE==0U,"independent erase pages");
_Static_assert(STORE_HEADER_SIZE+CAL_STORE_PAYLOAD_MAX<CAL_STORE_SLOT_SIZE,"payload fits slot");
static struct {
    uint8_t image[STORE_HEADER_SIZE+CAL_STORE_PAYLOAD_MAX];
    store_header_t header[2];
    uint32_t selected, target, erased, written, length;
} s_store_private;
volatile cal_store_metrics_t s_store;

static uint32_t Store_Crc(const void *data,uint32_t n)
{
    const uint8_t *p=data;
    uint32_t crc=UINT32_MAX;
    for(uint32_t i=0U;i<n;++i) {
        crc^=p[i];
        for(uint32_t b=0U;b<8U;++b)crc=(crc>>1)^((crc&1U)?UINT32_C(0xEDB88320):0U);
    }
    return ~crc;
}
static uint32_t Store_Address(uint32_t slot) { return CAL_STORE_BASE+slot*CAL_STORE_SLOT_SIZE; }
static cal_slot_state_t Store_Scan(uint32_t slot)
{
    store_header_t *h=&s_store_private.header[slot];
    uint32_t address=Store_Address(slot);
    if(!CalFlash_Read(address,h,sizeof(*h)))return CAL_SLOT_CORRUPT;
    if(h->started==UINT64_MAX && h->committed==UINT64_MAX) {
        /* 擦除中断可能使头部看似全FF、后部仍有旧数据；检查整区但不凭此跳过后续擦除。 */
        uint64_t line;
        for(uint32_t i=0U;i<CAL_STORE_SLOT_SIZE;i+=8U)
            if(!CalFlash_Read(address+i,&line,8U)||line!=UINT64_MAX)return CAL_SLOT_CORRUPT;
        return CAL_SLOT_EMPTY;
    }
    if(h->started!=STORE_STARTED)return CAL_SLOT_CORRUPT;
    if(h->committed!=STORE_COMMITTED)return CAL_SLOT_WRITING;
    if(h->magic!=STORE_MAGIC || h->format!=STORE_FORMAT || h->hardware!=STORE_HARDWARE)
        return CAL_SLOT_INCOMPATIBLE;
    if(h->length==0U || h->length>CAL_STORE_PAYLOAD_MAX || h->sequence==0U ||
       Store_Crc(&h->magic,24U)!=h->header_crc)return CAL_SLOT_CORRUPT;
    if(!CalFlash_Read(address+STORE_HEADER_SIZE,s_store_private.image,h->length) ||
       Store_Crc(s_store_private.image,h->length)!=h->payload_crc)return CAL_SLOT_CORRUPT;
    return CAL_SLOT_VALID;
}
void CalStore_Init(void)
{
    memset(&s_store_private,0,sizeof(s_store_private));
    s_store=(cal_store_metrics_t){.active_slot=CAL_STORE_NONE,.target_slot=CAL_STORE_NONE};
    s_store.slot_a=(uint32_t)Store_Scan(0U);
    s_store.slot_b=(uint32_t)Store_Scan(1U);
    s_store_private.selected=CAL_STORE_NONE;
    if(s_store.slot_a==CAL_SLOT_VALID)s_store_private.selected=0U;
    if(s_store.slot_b==CAL_SLOT_VALID && (s_store_private.selected==CAL_STORE_NONE ||
       s_store_private.header[1].sequence>s_store_private.header[0].sequence))s_store_private.selected=1U;
    if(s_store.slot_a==CAL_SLOT_VALID && s_store.slot_b==CAL_SLOT_VALID &&
       s_store_private.header[0].sequence==s_store_private.header[1].sequence &&
       (s_store_private.header[0].length!=s_store_private.header[1].length ||
        s_store_private.header[0].payload_crc!=s_store_private.header[1].payload_crc)) {
        s_store_private.selected=CAL_STORE_NONE;s_store.reason=1U;
    }
    s_store.active_slot=s_store_private.selected;
    if(s_store.slot_a==CAL_SLOT_VALID)s_store.sequence=s_store_private.header[0].sequence;
    if(s_store.slot_b==CAL_SLOT_VALID&&s_store_private.header[1].sequence>s_store.sequence)
        s_store.sequence=s_store_private.header[1].sequence;
}
bool CalStore_LoadPayload(void *payload,uint32_t capacity,uint32_t *length,
                          cal_store_accept_t accept)
{
    uint32_t first=s_store_private.selected;
    s_store.loaded=0U;
    if(length!=NULL)*length=0U;
    if(payload==NULL||first==CAL_STORE_NONE)return false;
    for(uint32_t attempt=0U;attempt<2U;++attempt) {
        uint32_t slot=attempt==0U?first:1U-first;
        uint32_t state=slot==0U?s_store.slot_a:s_store.slot_b;
        if(state!=CAL_SLOT_VALID)continue;
        uint32_t len=s_store_private.header[slot].length;
        if(len==0U||len>CAL_STORE_PAYLOAD_MAX||len>capacity) {
            if(slot==0U)s_store.slot_a=CAL_SLOT_INCOMPATIBLE;else s_store.slot_b=CAL_SLOT_INCOMPATIBLE;
            continue;
        }
        if(!CalFlash_Read(Store_Address(slot)+STORE_HEADER_SIZE,payload,len) ||
           Store_Crc(payload,len)!=s_store_private.header[slot].payload_crc)continue;
        if(accept!=NULL&&!accept(payload,len)) {
            if(slot==0U)s_store.slot_a=CAL_SLOT_INCOMPATIBLE;else s_store.slot_b=CAL_SLOT_INCOMPATIBLE;
            continue;
        }
        s_store_private.selected=slot;s_store.active_slot=slot;
        if(s_store.sequence<s_store_private.header[slot].sequence)
            s_store.sequence=s_store_private.header[slot].sequence;
        s_store.loaded=1U;
        if(length!=NULL)*length=len;
        return true;
    }
    /* 无可采纳副本也保留已观察到的序号上限，防止下一次显式保存产生倒退序号。 */
    s_store_private.selected=CAL_STORE_NONE;s_store.active_slot=CAL_STORE_NONE;
    return false;
}
static uint32_t s_legacy_size;
static bool (*s_legacy_accept)(const void *);
static bool Store_LegacyAccept(const void *payload,uint32_t length)
{
    return length==s_legacy_size&&(s_legacy_accept==NULL||s_legacy_accept(payload));
}
bool CalStore_LoadChecked(void *payload,uint32_t size,bool (*accept)(const void *))
{
    uint32_t len=0U;
    s_legacy_size=size;s_legacy_accept=accept;
    bool ok=CalStore_LoadPayload(payload,size,&len,Store_LegacyAccept);
    s_legacy_accept=NULL;
    return ok;
}
bool CalStore_Load(void *payload,uint32_t size){return CalStore_LoadChecked(payload,size,NULL);}
bool CalStore_ConfirmLoaded(void)
{
    if(s_store.loaded==0U || s_store_private.selected==CAL_STORE_NONE ||
       (s_store.state>=CAL_STORE_ERASING&&s_store.state<=CAL_STORE_COMMITTING))return false;
    s_store.reason=0U;s_store.state=CAL_STORE_DONE;
    return true;
}
bool CalStore_Request(const void *payload,uint32_t size)
{
    if(payload==NULL || size==0U || size>CAL_STORE_PAYLOAD_MAX || s_store.sequence==UINT32_MAX ||
       (s_store.state>=CAL_STORE_ERASING&&s_store.state<=CAL_STORE_COMMITTING))return false;
    s_store_private.target=s_store_private.selected==0U?1U:0U;
    memset(s_store_private.image,0xFF,sizeof(s_store_private.image));
    store_header_t h={.started=STORE_STARTED,.committed=UINT64_MAX,.magic=STORE_MAGIC,
        .format=STORE_FORMAT,.length=size,.hardware=STORE_HARDWARE,.sequence=s_store.sequence+1U,
        .payload_crc=Store_Crc(payload,size)};
    h.header_crc=Store_Crc(&h.magic,24U);
    memcpy(s_store_private.image,&h,sizeof(h));
    memcpy(s_store_private.image+STORE_HEADER_SIZE,payload,size);
    s_store_private.length=(STORE_HEADER_SIZE+size+7U)&~7U;
    s_store_private.erased=s_store_private.written=0U;
    s_store.target_slot=s_store_private.target;s_store.reason=0U;s_store.offset=0U;s_store.length=size;
    s_store.state=CAL_STORE_ERASING;
    return true;
}
static void Store_Fail(uint32_t reason)
{
    s_store.reason=reason;s_store.state=CAL_STORE_FAILED;++s_store.errors;
}
void CalStore_Cancel(void)
{
    if(s_store.state>=CAL_STORE_ERASING&&s_store.state<=CAL_STORE_COMMITTING)Store_Fail(7U);
}
void CalStore_Service(bool power_ok)
{
    if(s_store.state<CAL_STORE_ERASING||s_store.state>CAL_STORE_COMMITTING)return;
    if(!power_ok){Store_Fail(2U);return;}
    uint32_t address=Store_Address(s_store_private.target);
    if(s_store.state==CAL_STORE_ERASING) {
        if(!CalFlash_Erase(address+s_store_private.erased)){Store_Fail(3U);return;}
        if(s_store_private.target==0U)s_store.slot_a=CAL_SLOT_WRITING;else s_store.slot_b=CAL_SLOT_WRITING;
        s_store_private.erased+=CAL_STORE_PAGE_SIZE;
        if(s_store_private.erased==CAL_STORE_SLOT_SIZE)s_store.state=CAL_STORE_WRITING;
    } else if(s_store.state==CAL_STORE_WRITING) {
        uint32_t offset=s_store_private.written;
        if(offset==8U){s_store_private.written+=8U;return;} /* 提交字只在最后编程一次 */
        uint64_t line;
        memcpy(&line,s_store_private.image+offset,8U);
        /* 全FF也可能消耗ECC编程机会，不向它执行编程。 */
        if(line!=UINT64_MAX && !CalFlash_Program(address+offset,line)){Store_Fail(4U);return;}
        s_store_private.written+=8U;s_store.offset=s_store_private.written;
        if(s_store_private.written>=s_store_private.length)s_store.state=CAL_STORE_VERIFYING;
    } else if(s_store.state==CAL_STORE_VERIFYING) {
        uint64_t got,expected;
        for(uint32_t offset=0U;offset<s_store_private.length;offset+=8U) {
            memcpy(&expected,s_store_private.image+offset,8U);
            if(!CalFlash_Read(address+offset,&got,8U)||got!=expected){Store_Fail(5U);return;}
        }
        s_store.state=CAL_STORE_COMMITTING;
    } else {
        if(!CalFlash_Program(address+8U,STORE_COMMITTED) || Store_Scan(s_store_private.target)!=CAL_SLOT_VALID) {
            Store_Fail(6U);return;
        }
        s_store_private.selected=s_store_private.target;
        s_store.active_slot=s_store_private.selected;
        s_store.sequence=s_store_private.header[s_store_private.selected].sequence;
        if(s_store.active_slot==0U)s_store.slot_a=CAL_SLOT_VALID;else s_store.slot_b=CAL_SLOT_VALID;
        s_store.state=CAL_STORE_DONE;++s_store.saves;
    }
}
