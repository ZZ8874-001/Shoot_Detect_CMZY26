#include "cal_store.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint8_t memory[2U*CAL_STORE_SLOT_SIZE],old_image[sizeof(memory)],pair_image[sizeof(memory)];
static uint32_t calls,cut,partial,read_fail=UINT32_MAX;
static bool AcceptA(const void *p){return ((const uint8_t *)p)[0]==0x53U;}
static uint32_t Fixture_Crc(const uint8_t *p,uint32_t n)
{
    uint32_t c=UINT32_MAX;
    for(uint32_t i=0U;i<n;++i){c^=p[i];for(uint32_t b=0U;b<8U;++b)c=(c>>1)^((c&1U)?0xEDB88320U:0U);}
    return ~c;
}
static bool operation(uint32_t address,const uint8_t *data,uint32_t size,bool erase)
{
    uint32_t offset=address-CAL_STORE_BASE;
    assert(offset<=sizeof(memory)-size);
    bool broken=++calls==cut;
    uint32_t n=broken?(partial<size?partial:size):size;
    for(uint32_t i=0U;i<n;++i) {
        if(erase)memory[offset+i]=0xFFU;
        else {assert((memory[offset+i]&data[i])==data[i]);memory[offset+i]&=data[i];}
    }
    return !broken;
}
bool CalFlash_Read(uint32_t address,void *data,uint32_t size)
{
    uint32_t off=address-CAL_STORE_BASE;
    assert(off<=sizeof(memory)-size);
    if(read_fail>=off&&read_fail-off<size)return false;
    memcpy(data,memory+off,size);return true;
}
bool CalFlash_Erase(uint32_t a){return operation(a,NULL,CAL_STORE_PAGE_SIZE,true);}
bool CalFlash_Program(uint32_t a,uint64_t d){assert((a&7U)==0U);return operation(a,(const uint8_t *)&d,8U,false);}
static void Run(void)
{
    for(uint32_t i=0U;i<1000U&&s_store.state!=CAL_STORE_DONE&&s_store.state!=CAL_STORE_FAILED;++i)
        CalStore_Service(true);
    assert(s_store.state==CAL_STORE_DONE||s_store.state==CAL_STORE_FAILED);
}
int main(void)
{
    uint8_t a[688],b[688],out[688];
    memset(a,0x53,sizeof(a));memset(b,0xA6,sizeof(b));memset(memory,0xFF,sizeof(memory));
    CalStore_Init();assert(!CalStore_ConfirmLoaded());
    assert(!CalStore_Load(out,sizeof(out))&&s_store.slot_a==CAL_SLOT_EMPTY&&s_store.slot_b==CAL_SLOT_EMPTY);
    assert(CalStore_Request(a,sizeof(a)));Run();assert(s_store.active_slot==0U&&s_store.sequence==1U);
    memcpy(old_image,memory,sizeof(memory));
    calls=0U;assert(CalStore_Request(b,sizeof(b)));Run();uint32_t operations=calls;
    assert(s_store.active_slot==1U&&s_store.sequence==2U&&CalStore_Load(out,sizeof(out))&&!memcmp(out,b,sizeof(b)));
    CalStore_Init();assert(s_store.slot_a==CAL_SLOT_VALID&&s_store.slot_b==CAL_SLOT_VALID&&s_store.active_slot==1U);
    assert(CalStore_LoadChecked(out,sizeof(out),AcceptA)&&s_store.active_slot==0U&&s_store.slot_b==CAL_SLOT_INCOMPATIBLE);
    uint32_t before_confirm=calls;
    assert(CalStore_ConfirmLoaded()&&s_store.state==CAL_STORE_DONE&&calls==before_confirm&&s_store.saves==0U);
    uint32_t cases=0U;
    for(uint32_t n=1U;n<=operations;++n)for(uint32_t variant=0U;variant<5U;++variant) {
        memcpy(memory,old_image,sizeof(memory));cut=n;partial=(uint32_t[]){0U,1U,4U,7U,1024U}[variant];calls=0U;
        CalStore_Init();assert(CalStore_Request(b,sizeof(b)));Run();
        cut=0U;CalStore_Init();assert(CalStore_Load(out,sizeof(out)));
        assert(!memcmp(out,a,sizeof(a))||!memcmp(out,b,sizeof(b)));
        assert(!memcmp(memory,old_image,CAL_STORE_SLOT_SIZE));++cases;
    }
    memcpy(memory,old_image,sizeof(memory));cut=0U;CalStore_Init();
    assert(CalStore_Request(b,sizeof(b)));Run();memcpy(pair_image,memory,sizeof(memory));
    for(uint32_t n=1U;n<=operations;++n)for(uint32_t variant=0U;variant<5U;++variant) {
        memcpy(memory,pair_image,sizeof(memory));cut=n;partial=(uint32_t[]){0U,1U,4U,7U,1024U}[variant];calls=0U;
        CalStore_Init();assert(s_store.active_slot==1U&&CalStore_Request(a,sizeof(a)));Run();
        cut=0U;CalStore_Init();assert(CalStore_Load(out,sizeof(out)));
        assert(!memcmp(out,a,sizeof(a))||!memcmp(out,b,sizeof(b)));
        assert(!memcmp(memory+CAL_STORE_SLOT_SIZE,pair_image+CAL_STORE_SLOT_SIZE,CAL_STORE_SLOT_SIZE));++cases;
    }
    memcpy(memory,old_image,sizeof(memory));cut=0U;CalStore_Init();
    assert(CalStore_Request(b,sizeof(b))&&!CalStore_ConfirmLoaded());CalStore_Service(false);
    assert(s_store.state==CAL_STORE_FAILED&&s_store.reason==2U);
    CalStore_Init();assert(CalStore_Load(out,sizeof(out))&&!memcmp(out,a,sizeof(a)));
    assert(CalStore_Request(b,sizeof(b)));Run();
    memory[CAL_STORE_SLOT_SIZE+100U]^=1U;CalStore_Init();
    assert(s_store.slot_b==CAL_SLOT_CORRUPT&&s_store.active_slot==0U&&CalStore_Load(out,sizeof(out)));
    assert(CalStore_Request(b,sizeof(b)));Run();read_fail=CAL_STORE_SLOT_SIZE+96U;
    CalStore_Init();assert(s_store.active_slot==0U&&s_store.slot_b==CAL_SLOT_CORRUPT);read_fail=UINT32_MAX;
    CalStore_Init();assert(s_store.active_slot==1U);
    assert(CalStore_Request(a,sizeof(a)));CalStore_Service(true);CalStore_Cancel();
    CalStore_Init();assert(s_store.active_slot==1U&&CalStore_Load(out,sizeof(out))&&!memcmp(out,b,sizeof(b)));
    assert(!CalStore_Request(a,CAL_STORE_PAYLOAD_MAX+1U));
    /* 两份合法但相同序号/不同数据时拒绝任意选区；后续保存的序号必须前进。 */
    memcpy(memory,pair_image,sizeof(memory));
    uint32_t one=1U;memcpy(memory+CAL_STORE_SLOT_SIZE+32U,&one,4U);
    uint32_t crc=Fixture_Crc(memory+CAL_STORE_SLOT_SIZE+16U,24U);
    memcpy(memory+CAL_STORE_SLOT_SIZE+40U,&crc,4U);
    CalStore_Init();assert(s_store.active_slot==CAL_STORE_NONE&&s_store.reason==1U&&s_store.sequence==1U);
    assert(CalStore_Request(a,sizeof(a)));Run();CalStore_Init();
    assert(s_store.active_slot==0U&&s_store.sequence==2U&&CalStore_Load(out,sizeof(out))&&!memcmp(out,a,sizeof(a)));
    printf("PASS: dual-slot persistence %u power-cut cases, torn commit/erase, CRC/ECC fallback, cancellation and old-copy retention\n",cases);
    return 0;
}
