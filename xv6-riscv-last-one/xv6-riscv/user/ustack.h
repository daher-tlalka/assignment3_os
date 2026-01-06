#include "kernel/types.h"

#define MAX_OP 512

struct header{
    uint len_st;
    uint len;
    struct header *prev;
};

// struct stack_header{
//     uint free_stack_size;
//     struct header*  st_header;
// };

void* ustack_malloc(uint len);
int ustack_free(void);