#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <sys/types.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include "common.h"

volatile sig_atomic_t stopstats=0;

typedef struct
{
    int received;
    int cooking;
    int served;
    long totalpreparationms;
}Snapshot;

void stophandler(int signalnumber)
{
    (void)signalnumber;
    stopstats=1;
}

void takesnapshot(KitchenStats *stats,Snapshot *snapshot)
{
    snapshot->received=stats->received;
    snapshot->cooking=stats->cooking;
    snapshot->served=stats->served;
    snapshot->totalpreparationms=stats->totalpreparationms;
}

void printsnapshot(Snapshot *snapshot,const char *label)
{
    char hour[TIME_SIZE];
    double average=0.0;

    if(snapshot->served>0)
    {
        average=(double)snapshot->totalpreparationms/snapshot->served;
    }
    gettimestamp(hour,sizeof(hour));
    printf("[%s] %s DISHES SERVED: %3d | AVERAGE PREPARATION TIME: %8.2f ms | RECEIVED: %3d | COOKING NOW: %2d\n",hour,label,snapshot->served,average,snapshot->received,snapshot->cooking);
}

int kitchenalive(int shmid)
{
    struct shmid_ds info;

    if(shmctl(shmid,IPC_STAT,&info)<0)
    {
        return 0;
    }
    if(info.shm_perm.mode & SHM_DEST)
    {
        return 0;
    }
    return 1;
}

void lockstats(KitchenStats *stats)
{
    int result=pthread_mutex_lock(&stats->mutex);
    if(result!=0)
    {
        errno=result;
        perror("pthread_mutex_lock");
        exit(1);
    }
}

void unlockstats(KitchenStats *stats)
{
    int result=pthread_mutex_unlock(&stats->mutex);
    if(result!=0)
    {
        errno=result;
        perror("pthread_mutex_unlock");
        exit(1);
    }
}

int main(void)
{
    int shmid;
    int status;
    int result;
    int waitingmessage=0;
    int closedunexpectedly=0;
    KitchenStats *stats;
    Snapshot snapshot;
    struct sigaction action;
    struct timespec deadline;

    setvbuf(stdout,NULL,_IOLBF,0);

    memset(&action,0,sizeof(action));
    action.sa_handler=stophandler;
    sigemptyset(&action.sa_mask);
    action.sa_flags=0;
    status=sigaction(SIGINT,&action,NULL);
    exit_on_error(status,"sigaction(SIGINT)");
    status=sigaction(SIGTERM,&action,NULL);
    exit_on_error(status,"sigaction(SIGTERM)");

    while((shmid=shmget(SHM_KEY,sizeof(KitchenStats),0600))<0)
    {
        if(errno!=ENOENT)
        {
            perror("shmget");
            exit(1);
        }
        if(!waitingmessage)
        {
            printf("STATISTICS: SHARED MEMORY NOT FOUND, WAITING FOR ./cozinha TO START...\n");
            waitingmessage=1;
        }
        sleep(1);
        if(stopstats)
        {
            printf("STATISTICS: INTERRUPTED BEFORE THE KITCHEN STARTED\n");
            return 1;
        }
    }

    stats=(KitchenStats*)shmat(shmid,NULL,0);
    if(stats==(void*)-1)
    {
        perror("shmat");
        exit(1);
    }
    while(!stats->ready)
    {
        if(stopstats || !kitchenalive(shmid))
        {
            printf("STATISTICS: KITCHEN NOT READY, EXITING\n");
            shmdt(stats);
            return 1;
        }
        sleep(1);
    }
    __sync_synchronize();

    printf("========================== STATISTICS ==========================\n");
    printf("Shared memory: key 0x%X id %d | PID %d | updated every second\n",SHM_KEY,shmid,getpid());
    printf("================================================================\n");

    lockstats(stats);
    stats->readers++;
    while(!stats->finished && !stopstats)
    {
        takesnapshot(stats,&snapshot);
        unlockstats(stats);
        printsnapshot(&snapshot,"LIVE ");
        if(!kitchenalive(shmid))
        {
            closedunexpectedly=1;
            break;
        }
        lockstats(stats);
        clock_gettime(CLOCK_REALTIME,&deadline);
        deadline.tv_sec+=1;
        while(!stats->finished && !stopstats)
        {
            result=pthread_cond_timedwait(&stats->changed,&stats->mutex,&deadline);
            if(result==ETIMEDOUT)
            {
                break;
            }
            if(result!=0 && result!=EINTR)
            {
                errno=result;
                perror("pthread_cond_timedwait");
                break;
            }
        }
    }
    if(!closedunexpectedly)
    {
        takesnapshot(stats,&snapshot);
        stats->readers--;
        pthread_cond_broadcast(&stats->changed);
        unlockstats(stats);
    }

    printf("================================================================\n");
    if(closedunexpectedly)
    {
        printf("STATISTICS: THE KITCHEN CLOSED UNEXPECTEDLY\n");
    }
    else if(stopstats)
    {
        printf("STATISTICS: INTERRUPTED BY THE USER\n");
    }
    else
    {
        printf("STATISTICS: KITCHEN CLOSED, FINAL VALUES\n");
    }
    printsnapshot(&snapshot,"FINAL");
    printf("================================================================\n");

    if(shmdt(stats)<0)
    {
        perror("shmdt");
        return 1;
    }
    return 0;
}
