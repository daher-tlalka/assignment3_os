#include "user/ustack.h"
#include "user/user.h"
#include "kernel/riscv.h"
#include "kernel/stat.h"

typedef struct header Header ;
static  Header *ST_head=0;
static  Header *ST_base;
uint stack_header;
int first_time=1;
void*
ustack_malloc(uint len)
{
    //if the len operation > 512
    if(len > MAX_OP)
        return (void*)-1;
        
    uint temp_len=len;
    len=len+sizeof(Header);
    if(first_time){
        ST_base = (Header*) sbrk(PGSIZE);
        ST_base->prev=ST_base;
        stack_header=sizeof(Header);
        ST_base->len=stack_header;
        ST_base->len_st=temp_len;
        ST_head=ST_base;
        first_time=0;
    }

    //if we need another page
    //if we git to the last of the page 
    if(PGROUNDUP(stack_header)==PGROUNDDOWN(stack_header+len)){
        if(sbrk(PGSIZE)==(char*)-1){
            return (void*)-1;
        }
    }
    stack_header=stack_header+len;

    Header* res_postion=((void*) ST_head) + ST_head->len;

    res_postion->len_st=temp_len;
    res_postion->len=len;
    res_postion->prev=ST_head;

    ST_head=res_postion;


    return (void*)(res_postion +1);

}

int
ustack_free()
{
    //if we delete all the pages
    if(ST_head==0 || ST_head == ST_base)
        return -1;
    
    Header* res_postion=ST_head;
    uint oldSize=res_postion->len;
    uint res_old=res_postion->len_st;
    Header* prev=res_postion->prev;
    //the last page;
    if(PGROUNDDOWN(stack_header)==PGROUNDUP(stack_header- oldSize)){
        sbrk(-PGSIZE);
    }
    ST_head=prev;
    stack_header=stack_header-oldSize;

    if(ST_head==ST_base){
        ST_head=0;
        sbrk(-PGSIZE);

    }
    return res_old;
    
}