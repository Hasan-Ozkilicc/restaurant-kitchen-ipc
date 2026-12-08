#ifndef COMMON_H
#define COMMON_H

#include <stddef.h>
#include <time.h>
#include <pthread.h>

#define MSG_KEY 0x5A10
#define SHM_KEY 0x5A20

#define MSG_DISH 1
#define MSG_END 2
#define MSG_ACK 3

#define DISH_NAME_SIZE 64
#define TIME_SIZE 64

#define exit_on_error(s,m) if((s)<0){perror(m);exit(1);}

typedef struct
{
    long mtype;
    int ordernumber;
    int cook;
    int stove;
    int preparationms;
    int total;
    char dish[DISH_NAME_SIZE];
    char finishtime[TIME_SIZE];
}DishMessage;

typedef struct
{
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    volatile int ready;
    int finished;
    int readers;
    int received;
    int cooking;
    int served;
    long totalpreparationms;
}KitchenStats;

void gettimestamp(char *buffer,size_t size);
long diffms(struct timespec start,struct timespec end);

#endif
