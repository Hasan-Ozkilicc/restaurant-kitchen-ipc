#include <stdio.h>
#include <time.h>
#include "common.h"

void gettimestamp(char *buffer,size_t size)
{
    struct timespec now;
    struct tm local;

    clock_gettime(CLOCK_REALTIME,&now);
    localtime_r(&now.tv_sec,&local);
    snprintf(buffer,size,"%02d:%02d:%02d.%03ld",local.tm_hour,local.tm_min,local.tm_sec,now.tv_nsec/1000000);
}

long diffms(struct timespec start,struct timespec end)
{
    return (end.tv_sec-start.tv_sec)*1000L+(end.tv_nsec-start.tv_nsec)/1000000L;
}
