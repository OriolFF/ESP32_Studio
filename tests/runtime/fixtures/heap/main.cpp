#include "e32.h"
#include <stdlib.h>
#include <string.h>
#include <vector>
volatile char sink;
static int n = 0;
void app_init(void) { e32_log("free0=%u", (unsigned)e32_free_heap()); }
void app_frame(uint32_t dt) {
    (void)dt;
    n++;
    if (n == 1) {
        char *a = (char *)malloc(20000);
        memset(a, 1, 20000);
        e32_log("a=%p", (void *)a);   // let the pointer escape so the compiler keeps the malloc
        e32_log("free1=%u", (unsigned)e32_free_heap());
        std::vector<char> *v = new std::vector<char>(50000);   // pushes past 60000
        e32_log("v=%p", (void *)v->data());
        e32_log("free2=%u", (unsigned)e32_free_heap());
        delete v;
        free(a);
        e32_log("free3=%u", (unsigned)e32_free_heap());
    }
}
