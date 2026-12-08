#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <semaphore.h>
#include <sys/types.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/shm.h>
#include "common.h"

#define MAX_COOKS 64
#define MAX_CAPACITY 1000
#define MAX_STOVES 64
#define MAX_PREPARATION_MS 600000
#define LINE_SIZE 256
#define PANEL_TIMEOUT 10
#define STATS_TIMEOUT 3

typedef struct
{
    int id;
    char dish[DISH_NAME_SIZE];
    int preparationms;
    struct timespec arrival;
}Order;

Order *queue=NULL;
int capacity=0;
int head=0;
int tail=0;
int queuecount=0;
int maxqueuecount=0;
int stopping=0;

int numcooks=0;
int numstoves=0;
int *stoveowner=NULL;
int stovesinuse=0;
int maxstovesinuse=0;

int ordersread=0;
int invalidlines=0;
int receptionistwaits=0;
int cancelledorders=0;
int senderrors=0;
long totalqueuewaitms=0;
int ordersfromqueue=0;

int msgid=-1;
int shmid=-1;
KitchenStats localstats;
KitchenStats *stats=NULL;
int statsready=0;

sem_t emptyslots;
sem_t fullslots;
sem_t stoves;
int semaphorescreated=0;

pthread_mutex_t queuemutex;
pthread_mutex_t stovemutex;
pthread_mutex_t printmutex;
pthread_mutex_t countermutex;
int mutexescreated=0;

struct timespec starttime;

void emergencycleanup(void)
{
    if(msgid>=0)
    {
        msgctl(msgid,IPC_RMID,NULL);
    }
    if(shmid>=0)
    {
        shmctl(shmid,IPC_RMID,NULL);
    }
}

void fatalerror(int code,const char *where)
{
    errno=code;
    perror(where);
    emergencycleanup();
    _exit(1);
}

void lockmutex(pthread_mutex_t *mutex)
{
    int result=pthread_mutex_lock(mutex);
    if(result!=0)
    {
        fatalerror(result,"pthread_mutex_lock");
    }
}

void unlockmutex(pthread_mutex_t *mutex)
{
    int result=pthread_mutex_unlock(mutex);
    if(result!=0)
    {
        fatalerror(result,"pthread_mutex_unlock");
    }
}

void waitsemaphore(sem_t *semaphore)
{
    while(sem_wait(semaphore)!=0)
    {
        if(errno!=EINTR)
        {
            fatalerror(errno,"sem_wait");
        }
    }
}

void postsemaphore(sem_t *semaphore)
{
    if(sem_post(semaphore)!=0)
    {
        fatalerror(errno,"sem_post");
    }
}

void logmessage(const char *format,...)
{
    char hour[TIME_SIZE];
    struct timespec now;
    va_list args;

    lockmutex(&printmutex);
    gettimestamp(hour,sizeof(hour));
    clock_gettime(CLOCK_MONOTONIC,&now);
    printf("[%s | +%6ld ms] ",hour,diffms(starttime,now));
    va_start(args,format);
    vprintf(format,args);
    va_end(args);
    printf("\n");
    fflush(stdout);
    unlockmutex(&printmutex);
}

int isstopping(void)
{
    int value;

    lockmutex(&queuemutex);
    value=stopping;
    unlockmutex(&queuemutex);
    return value;
}

int readnumber(const char *text,int min,int max,int *value)
{
    char *end;
    long number;

    errno=0;
    number=strtol(text,&end,10);
    if(errno!=0 || end==text || *end!='\0' || number<min || number>max)
    {
        return 0;
    }
    *value=(int)number;
    return 1;
}

int parseline(char *line,int linenumber,Order *order)
{
    char dish[DISH_NAME_SIZE];
    char extra;
    int id;
    int preparation;
    int length;
    int n;

    line[strcspn(line,"\r\n")]='\0';
    n=0;
    while(line[n]==' ' || line[n]=='\t')
    {
        n++;
    }
    if(line[n]=='\0' || line[n]=='#')
    {
        return 0;
    }
    if(linenumber==1 && isalpha((unsigned char)line[n]))
    {
        return 0;
    }
    n=sscanf(line," %d ; %63[^;] ; %d %c",&id,dish,&preparation,&extra);
    if(n!=3)
    {
        return -1;
    }
    length=strlen(dish);
    while(length>0 && (dish[length-1]==' ' || dish[length-1]=='\t'))
    {
        dish[length-1]='\0';
        length--;
    }
    if(id<=0 || length==0 || preparation<0 || preparation>MAX_PREPARATION_MS)
    {
        return -1;
    }
    order->id=id;
    strcpy(order->dish,dish);
    order->preparationms=preparation;
    return 1;
}

void insertorder(Order *order)
{
    if(sem_trywait(&emptyslots)!=0)
    {
        if(errno!=EAGAIN && errno!=EINTR)
        {
            fatalerror(errno,"sem_trywait");
        }
        if(order->id>0)
        {
            lockmutex(&countermutex);
            receptionistwaits++;
            unlockmutex(&countermutex);
            logmessage("RECEPTIONIST: QUEUE FULL (%d/%d), WAITING FOR A FREE SLOT TO PLACE ORDER %d",capacity,capacity,order->id);
        }
        waitsemaphore(&emptyslots);
    }
    lockmutex(&queuemutex);
    clock_gettime(CLOCK_MONOTONIC,&order->arrival);
    queue[tail]=*order;
    tail=(tail+1)%capacity;
    queuecount++;
    if(queuecount>maxqueuecount)
    {
        maxqueuecount=queuecount;
    }
    if(order->id>0)
    {
        logmessage("RECEPTIONIST: ORDER %d (%s, %d ms) RECEIVED IN THE QUEUE [%d/%d]",order->id,order->dish,order->preparationms,queuecount,capacity);
    }
    unlockmutex(&queuemutex);
    postsemaphore(&fullslots);
}

void insertendorders(int amount)
{
    Order endorder;
    int i;

    memset(&endorder,0,sizeof(endorder));
    endorder.id=-1;
    for(i=0;i<amount;i++)
    {
        insertorder(&endorder);
    }
}

void *receptionist(void *arg)
{
    FILE *file=(FILE*)arg;
    char line[LINE_SIZE];
    int linenumber=0;
    int result;
    int c;
    Order order;

    logmessage("RECEPTIONIST: STARTED READING ORDERS");
    while(fgets(line,sizeof(line),file)!=NULL)
    {
        linenumber++;
        if(strchr(line,'\n')==NULL && !feof(file))
        {
            while((c=fgetc(file))!=EOF && c!='\n')
            {
            }
            invalidlines++;
            logmessage("RECEPTIONIST: LINE %d IGNORED (LINE TOO LONG)",linenumber);
            continue;
        }
        if(isstopping())
        {
            logmessage("RECEPTIONIST: KITCHEN IS CLOSING, STOPPED READING ORDERS");
            break;
        }
        result=parseline(line,linenumber,&order);
        if(result==0)
        {
            continue;
        }
        if(result<0)
        {
            invalidlines++;
            logmessage("RECEPTIONIST: LINE %d IGNORED (INVALID FORMAT): \"%s\"",linenumber,line);
            continue;
        }
        ordersread++;
        insertorder(&order);
        lockmutex(&stats->mutex);
        stats->received++;
        unlockmutex(&stats->mutex);
    }
    if(ferror(file))
    {
        perror("fgets");
    }
    logmessage("RECEPTIONIST: NO MORE ORDERS (%d READ), TELLING %d COOKS TO FINISH",ordersread,numcooks);
    insertendorders(numcooks);
    return NULL;
}

void simulatecooking(int milliseconds)
{
    long remaining=(long)milliseconds*1000L;
    long part;

    while(remaining>0)
    {
        part=remaining;
        if(part>500000)
        {
            part=500000;
        }
        if(usleep((useconds_t)part)!=0 && errno!=EINTR)
        {
            perror("usleep");
        }
        remaining-=part;
    }
}

int reservestove(int cook)
{
    int stove=-1;
    int i;

    waitsemaphore(&stoves);
    lockmutex(&stovemutex);
    for(i=0;i<numstoves;i++)
    {
        if(stoveowner[i]==0)
        {
            stove=i;
            break;
        }
    }
    if(stove<0)
    {
        unlockmutex(&stovemutex);
        fprintf(stderr,"ERROR: SEMAPHORE ALLOWED ENTRY BUT NO STOVE IS FREE\n");
        emergencycleanup();
        _exit(1);
    }
    stoveowner[stove]=cook;
    stovesinuse++;
    if(stovesinuse>maxstovesinuse)
    {
        maxstovesinuse=stovesinuse;
    }
    logmessage("COOK %d: RESERVED STOVE %d (STOVES IN USE: %d/%d)",cook,stove+1,stovesinuse,numstoves);
    unlockmutex(&stovemutex);
    return stove;
}

void releasestove(int cook,int stove)
{
    lockmutex(&stovemutex);
    stoveowner[stove]=0;
    stovesinuse--;
    logmessage("COOK %d: RELEASED STOVE %d (STOVES IN USE: %d/%d)",cook,stove+1,stovesinuse,numstoves);
    unlockmutex(&stovemutex);
    postsemaphore(&stoves);
}

void preparedish(int cook,Order *order)
{
    DishMessage message;
    struct timespec begin;
    struct timespec end;
    long realms;
    int stove;
    int result;

    stove=reservestove(cook);

    lockmutex(&stats->mutex);
    stats->cooking++;
    unlockmutex(&stats->mutex);

    logmessage("COOK %d: STARTED PREPARING ORDER %d (%s, %d ms) ON STOVE %d",cook,order->id,order->dish,order->preparationms,stove+1);
    clock_gettime(CLOCK_MONOTONIC,&begin);
    simulatecooking(order->preparationms);
    clock_gettime(CLOCK_MONOTONIC,&end);
    realms=diffms(begin,end);
    logmessage("COOK %d: FINISHED ORDER %d (%s) IN %ld ms",cook,order->id,order->dish,realms);

    memset(&message,0,sizeof(message));
    message.mtype=MSG_DISH;
    message.ordernumber=order->id;
    message.cook=cook;
    message.stove=stove+1;
    message.preparationms=(int)realms;
    snprintf(message.dish,sizeof(message.dish),"%s",order->dish);
    gettimestamp(message.finishtime,sizeof(message.finishtime));

    releasestove(cook,stove);

    lockmutex(&stats->mutex);
    stats->cooking--;
    unlockmutex(&stats->mutex);

    do
    {
        result=msgsnd(msgid,&message,sizeof(message)-sizeof(long),0);
    }while(result<0 && errno==EINTR);
    if(result<0)
    {
        perror("msgsnd");
        lockmutex(&countermutex);
        senderrors++;
        unlockmutex(&countermutex);
        return;
    }
    lockmutex(&stats->mutex);
    stats->served++;
    stats->totalpreparationms+=realms;
    unlockmutex(&stats->mutex);
    logmessage("COOK %d: SENT ORDER %d (%s) TO THE PANEL",cook,order->id,order->dish);
}

void *cook(void *arg)
{
    int id=*(int*)arg;
    int stop;
    long waitms;
    struct timespec now;
    Order order;

    logmessage("COOK %d: READY",id);
    while(1)
    {
        waitsemaphore(&fullslots);
        lockmutex(&queuemutex);
        order=queue[head];
        head=(head+1)%capacity;
        queuecount--;
        stop=stopping;
        unlockmutex(&queuemutex);
        postsemaphore(&emptyslots);

        if(order.id<0)
        {
            logmessage("COOK %d: NO MORE ORDERS, LEAVING THE KITCHEN",id);
            break;
        }
        clock_gettime(CLOCK_MONOTONIC,&now);
        waitms=diffms(order.arrival,now);
        lockmutex(&countermutex);
        totalqueuewaitms+=waitms;
        ordersfromqueue++;
        unlockmutex(&countermutex);
        if(stop)
        {
            lockmutex(&countermutex);
            cancelledorders++;
            unlockmutex(&countermutex);
            logmessage("COOK %d: ORDER %d (%s) CANCELLED, KITCHEN IS CLOSING",id,order.id,order.dish);
            continue;
        }
        logmessage("COOK %d: TOOK ORDER %d (%s) FROM THE QUEUE (WAITED %ld ms)",id,order.id,order.dish,waitms);
        preparedish(id,&order);
    }
    return NULL;
}

void *signalthread(void *arg)
{
    sigset_t *set=(sigset_t*)arg;
    int signalnumber;
    int received=0;
    int result;

    while(1)
    {
        result=sigwait(set,&signalnumber);
        if(result!=0)
        {
            errno=result;
            perror("sigwait");
            return NULL;
        }
        if(signalnumber==SIGUSR1)
        {
            return NULL;
        }
        received++;
        if(received==1)
        {
            logmessage("SIGNAL %d RECEIVED: KITCHEN IS CLOSING, QUEUED ORDERS WILL BE CANCELLED (SEND AGAIN TO FORCE EXIT)",signalnumber);
            lockmutex(&queuemutex);
            stopping=1;
            unlockmutex(&queuemutex);
        }
        else
        {
            fprintf(stderr,"SECOND SIGNAL RECEIVED: FORCED EXIT, REMOVING IPC RESOURCES\n");
            emergencycleanup();
            _exit(1);
        }
    }
}

void alarmhandler(int signalnumber)
{
    (void)signalnumber;
}

int createstats(void)
{
    pthread_mutexattr_t mutexattr;
    pthread_condattr_t condattr;
    int oldid;
    int result;

    shmid=shmget(SHM_KEY,sizeof(KitchenStats),IPC_CREAT|IPC_EXCL|0600);
    if(shmid<0 && errno==EEXIST)
    {
        oldid=shmget(SHM_KEY,0,0600);
        if(oldid>=0)
        {
            printf("WARNING: OLD SHARED MEMORY FOUND (ID %d), REMOVING IT\n",oldid);
            if(shmctl(oldid,IPC_RMID,NULL)<0)
            {
                perror("shmctl(IPC_RMID) old region");
            }
        }
        shmid=shmget(SHM_KEY,sizeof(KitchenStats),IPC_CREAT|IPC_EXCL|0600);
    }
    if(shmid<0)
    {
        perror("shmget");
        printf("WARNING: SHARED MEMORY NOT AVAILABLE, STATISTICS ONLY INSIDE THE KITCHEN\n");
        stats=&localstats;
    }
    else
    {
        stats=(KitchenStats*)shmat(shmid,NULL,0);
        if(stats==(void*)-1)
        {
            perror("shmat");
            if(shmctl(shmid,IPC_RMID,NULL)<0)
            {
                perror("shmctl(IPC_RMID)");
            }
            shmid=-1;
            printf("WARNING: SHARED MEMORY NOT AVAILABLE, STATISTICS ONLY INSIDE THE KITCHEN\n");
            stats=&localstats;
        }
    }
    memset(stats,0,sizeof(KitchenStats));

    result=pthread_mutexattr_init(&mutexattr);
    if(result==0)
    {
        result=pthread_mutexattr_setpshared(&mutexattr,PTHREAD_PROCESS_SHARED);
    }
    if(result==0)
    {
        result=pthread_mutex_init(&stats->mutex,&mutexattr);
        pthread_mutexattr_destroy(&mutexattr);
    }
    if(result!=0)
    {
        errno=result;
        perror("pthread_mutex_init (shared memory)");
        return -1;
    }
    result=pthread_condattr_init(&condattr);
    if(result==0)
    {
        result=pthread_condattr_setpshared(&condattr,PTHREAD_PROCESS_SHARED);
    }
    if(result==0)
    {
        result=pthread_cond_init(&stats->changed,&condattr);
        pthread_condattr_destroy(&condattr);
    }
    if(result!=0)
    {
        errno=result;
        perror("pthread_cond_init (shared memory)");
        pthread_mutex_destroy(&stats->mutex);
        return -1;
    }
    __sync_synchronize();
    stats->ready=1;
    statsready=1;
    return 0;
}

void closestats(void)
{
    struct timespec deadline;
    int result;

    if(stats==NULL)
    {
        return;
    }
    if(statsready)
    {
        lockmutex(&stats->mutex);
        stats->finished=1;
        pthread_cond_broadcast(&stats->changed);
        clock_gettime(CLOCK_REALTIME,&deadline);
        deadline.tv_sec+=STATS_TIMEOUT;
        while(stats->readers>0)
        {
            result=pthread_cond_timedwait(&stats->changed,&stats->mutex,&deadline);
            if(result==ETIMEDOUT)
            {
                printf("WARNING: STATISTICS PROCESS DID NOT DETACH IN %d SECONDS\n",STATS_TIMEOUT);
                break;
            }
            if(result!=0 && result!=EINTR)
            {
                errno=result;
                perror("pthread_cond_timedwait");
                break;
            }
        }
        unlockmutex(&stats->mutex);
        result=pthread_cond_destroy(&stats->changed);
        if(result!=0)
        {
            errno=result;
            perror("pthread_cond_destroy");
        }
        result=pthread_mutex_destroy(&stats->mutex);
        if(result!=0)
        {
            errno=result;
            perror("pthread_mutex_destroy (shared memory)");
        }
        statsready=0;
    }
    if(shmid>=0)
    {
        if(shmdt(stats)<0)
        {
            perror("shmdt");
        }
        if(shmctl(shmid,IPC_RMID,NULL)<0)
        {
            perror("shmctl(IPC_RMID)");
        }
        else
        {
            printf("SHARED MEMORY REMOVED (ID %d)\n",shmid);
        }
        shmid=-1;
    }
    stats=NULL;
}

int createmessagequeue(void)
{
    DishMessage old;
    int removed=0;

    msgid=msgget(MSG_KEY,IPC_CREAT|0600);
    if(msgid<0)
    {
        perror("msgget");
        return -1;
    }
    while(msgrcv(msgid,&old,sizeof(old)-sizeof(long),0,IPC_NOWAIT)>=0)
    {
        removed++;
    }
    if(errno!=ENOMSG)
    {
        perror("msgrcv (cleaning old messages)");
        return -1;
    }
    if(removed>0)
    {
        printf("WARNING: %d OLD MESSAGES REMOVED FROM THE QUEUE\n",removed);
    }
    return 0;
}

int sendendmessage(int total)
{
    DishMessage message;
    int result;

    memset(&message,0,sizeof(message));
    message.mtype=MSG_END;
    message.ordernumber=-1;
    message.total=total;
    strcpy(message.dish,"END_OF_SERVICE");
    gettimestamp(message.finishtime,sizeof(message.finishtime));
    do
    {
        result=msgsnd(msgid,&message,sizeof(message)-sizeof(long),0);
    }while(result<0 && errno==EINTR);
    if(result<0)
    {
        perror("msgsnd (end of service)");
        return -1;
    }
    logmessage("KITCHEN: END OF SERVICE MESSAGE SENT TO THE PANEL (%d DISHES)",total);
    return 0;
}

int waitpanelanswer(void)
{
    DishMessage answer;
    ssize_t result;

    logmessage("KITCHEN: WAITING FOR THE PANEL TO CONFIRM (MAX %d s)",PANEL_TIMEOUT);
    alarm(PANEL_TIMEOUT);
    result=msgrcv(msgid,&answer,sizeof(answer)-sizeof(long),MSG_ACK,0);
    alarm(0);
    if(result<0)
    {
        if(errno==EINTR)
        {
            logmessage("KITCHEN: PANEL DID NOT ANSWER IN %d s (IS ./painel RUNNING?)",PANEL_TIMEOUT);
        }
        else
        {
            perror("msgrcv (panel answer)");
        }
        return -1;
    }
    logmessage("KITCHEN: PANEL CONFIRMED THAT IT SHOWED %d DISHES",answer.total);
    return 0;
}

void destroysync(void)
{
    if(semaphorescreated>=1 && sem_destroy(&emptyslots)<0)
    {
        perror("sem_destroy(emptyslots)");
    }
    if(semaphorescreated>=2 && sem_destroy(&fullslots)<0)
    {
        perror("sem_destroy(fullslots)");
    }
    if(semaphorescreated>=3 && sem_destroy(&stoves)<0)
    {
        perror("sem_destroy(stoves)");
    }
    if(mutexescreated>=1)
    {
        pthread_mutex_destroy(&queuemutex);
    }
    if(mutexescreated>=2)
    {
        pthread_mutex_destroy(&stovemutex);
    }
    if(mutexescreated>=3)
    {
        pthread_mutex_destroy(&countermutex);
    }
    if(mutexescreated>=4)
    {
        pthread_mutex_destroy(&printmutex);
    }
    semaphorescreated=0;
    mutexescreated=0;
}

void freeall(FILE *file)
{
    if(msgid>=0)
    {
        if(msgctl(msgid,IPC_RMID,NULL)<0)
        {
            perror("msgctl(IPC_RMID)");
        }
        else
        {
            printf("MESSAGE QUEUE REMOVED (ID %d)\n",msgid);
        }
        msgid=-1;
    }
    closestats();
    destroysync();
    free(queue);
    free(stoveowner);
    queue=NULL;
    stoveowner=NULL;
    if(file!=NULL)
    {
        fclose(file);
    }
}

int createsync(void)
{
    int result;

    if(sem_init(&emptyslots,0,capacity)<0)
    {
        perror("sem_init(emptyslots)");
        return -1;
    }
    semaphorescreated=1;
    if(sem_init(&fullslots,0,0)<0)
    {
        perror("sem_init(fullslots)");
        return -1;
    }
    semaphorescreated=2;
    if(sem_init(&stoves,0,numstoves)<0)
    {
        perror("sem_init(stoves)");
        return -1;
    }
    semaphorescreated=3;
    if((result=pthread_mutex_init(&queuemutex,NULL))!=0)
    {
        errno=result;
        perror("pthread_mutex_init(queuemutex)");
        return -1;
    }
    mutexescreated=1;
    if((result=pthread_mutex_init(&stovemutex,NULL))!=0)
    {
        errno=result;
        perror("pthread_mutex_init(stovemutex)");
        return -1;
    }
    mutexescreated=2;
    if((result=pthread_mutex_init(&countermutex,NULL))!=0)
    {
        errno=result;
        perror("pthread_mutex_init(countermutex)");
        return -1;
    }
    mutexescreated=3;
    if((result=pthread_mutex_init(&printmutex,NULL))!=0)
    {
        errno=result;
        perror("pthread_mutex_init(printmutex)");
        return -1;
    }
    mutexescreated=4;
    return 0;
}

void printsummary(struct timespec endtime)
{
    int served;
    long totalpreparation;

    lockmutex(&stats->mutex);
    served=stats->served;
    totalpreparation=stats->totalpreparationms;
    unlockmutex(&stats->mutex);

    printf("\n---------------- KITCHEN SUMMARY ----------------\n");
    printf("Orders read from file:            %d\n",ordersread);
    printf("Invalid lines ignored:            %d\n",invalidlines);
    printf("Orders cancelled (closing):       %d\n",cancelledorders);
    printf("Messages that failed to send:     %d\n",senderrors);
    printf("TOTAL DISHES SERVED:              %d\n",served);
    if(served>0)
    {
        printf("Average preparation time:         %.2f ms\n",(double)totalpreparation/served);
    }
    if(ordersfromqueue>0)
    {
        printf("Average waiting time in queue:    %.2f ms\n",(double)totalqueuewaitms/ordersfromqueue);
    }
    printf("Receptionist waits (queue full):  %d\n",receptionistwaits);
    printf("Max orders in queue:              %d (capacity %d)\n",maxqueuecount,capacity);
    printf("Max stoves used at the same time: %d (stoves %d) -> %s\n",maxstovesinuse,numstoves,maxstovesinuse<=numstoves?"OK":"ERROR");
    printf("Total time:                       %ld ms\n",diffms(starttime,endtime));
    printf("-------------------------------------------------\n");
}

int main(int argc,char *argv[])
{
    FILE *file;
    pthread_t receptionistthread;
    pthread_t cookthreads[MAX_COOKS];
    pthread_t signalhandlerthread;
    int cookids[MAX_COOKS];
    int createdcooks=0;
    int receptionistcreated=0;
    int signalthreadcreated=0;
    int exitcode=0;
    int served;
    int result;
    int i;
    sigset_t blocked;
    sigset_t alarmset;
    struct sigaction action;
    struct timespec endtime;

    setvbuf(stdout,NULL,_IOLBF,0);
    if(argc!=5)
    {
        fprintf(stderr,"USAGE: %s <orders_file> <num_cooks> <queue_capacity> <num_stoves>\n",argv[0]);
        fprintf(stderr,"EXAMPLE: %s orders.txt 3 5 2\n",argv[0]);
        return 1;
    }
    if(!readnumber(argv[2],1,MAX_COOKS,&numcooks))
    {
        fprintf(stderr,"ERROR: num_cooks must be an integer between 1 and %d\n",MAX_COOKS);
        return 1;
    }
    if(!readnumber(argv[3],1,MAX_CAPACITY,&capacity))
    {
        fprintf(stderr,"ERROR: queue_capacity must be an integer between 1 and %d\n",MAX_CAPACITY);
        return 1;
    }
    if(!readnumber(argv[4],1,MAX_STOVES,&numstoves))
    {
        fprintf(stderr,"ERROR: num_stoves must be an integer between 1 and %d\n",MAX_STOVES);
        return 1;
    }
    file=fopen(argv[1],"r");
    if(file==NULL)
    {
        perror(argv[1]);
        return 1;
    }
    queue=malloc(sizeof(Order)*capacity);
    stoveowner=calloc(numstoves,sizeof(int));
    if(queue==NULL || stoveowner==NULL)
    {
        perror("malloc");
        freeall(file);
        return 1;
    }
    clock_gettime(CLOCK_MONOTONIC,&starttime);
    if(createsync()<0)
    {
        freeall(file);
        return 1;
    }

    memset(&action,0,sizeof(action));
    action.sa_handler=alarmhandler;
    sigemptyset(&action.sa_mask);
    action.sa_flags=0;
    if(sigaction(SIGALRM,&action,NULL)<0)
    {
        perror("sigaction(SIGALRM)");
        freeall(file);
        return 1;
    }
    sigemptyset(&blocked);
    sigaddset(&blocked,SIGINT);
    sigaddset(&blocked,SIGTERM);
    sigaddset(&blocked,SIGUSR1);
    sigaddset(&blocked,SIGALRM);
    if((result=pthread_sigmask(SIG_BLOCK,&blocked,NULL))!=0)
    {
        errno=result;
        perror("pthread_sigmask");
        freeall(file);
        return 1;
    }
    sigdelset(&blocked,SIGALRM);

    if(createmessagequeue()<0)
    {
        freeall(file);
        return 1;
    }
    if(createstats()<0)
    {
        freeall(file);
        return 1;
    }

    printf("===================== KITCHEN OPEN =====================\n");
    printf("Orders file: %s | Cooks: %d | Queue capacity: %d | Stoves: %d\n",argv[1],numcooks,capacity,numstoves);
    printf("Message queue: key 0x%X id %d | Shared memory: key 0x%X id %d\n",MSG_KEY,msgid,SHM_KEY,shmid);
    printf("PID %d (Ctrl+C closes the kitchen in an ordered way)\n",getpid());
    printf("========================================================\n");

    if((result=pthread_create(&signalhandlerthread,NULL,signalthread,&blocked))!=0)
    {
        errno=result;
        perror("pthread_create(signal thread)");
    }
    else
    {
        signalthreadcreated=1;
    }

    for(i=0;i<numcooks;i++)
    {
        cookids[i]=i+1;
        result=pthread_create(&cookthreads[i],NULL,cook,&cookids[i]);
        if(result!=0)
        {
            errno=result;
            perror("pthread_create(cook)");
            break;
        }
        createdcooks++;
    }
    if(createdcooks==0)
    {
        fprintf(stderr,"ERROR: NO COOK THREAD COULD BE CREATED\n");
        exitcode=1;
    }
    else
    {
        if(createdcooks<numcooks)
        {
            fprintf(stderr,"WARNING: ONLY %d OF %d COOKS WERE CREATED\n",createdcooks,numcooks);
            exitcode=1;
        }
        numcooks=createdcooks;
        result=pthread_create(&receptionistthread,NULL,receptionist,file);
        if(result!=0)
        {
            errno=result;
            perror("pthread_create(receptionist)");
            exitcode=1;
            insertendorders(createdcooks);
        }
        else
        {
            receptionistcreated=1;
        }
    }

    if(receptionistcreated)
    {
        result=pthread_join(receptionistthread,NULL);
        if(result!=0)
        {
            errno=result;
            perror("pthread_join(receptionist)");
        }
    }
    for(i=0;i<createdcooks;i++)
    {
        result=pthread_join(cookthreads[i],NULL);
        if(result!=0)
        {
            errno=result;
            perror("pthread_join(cook)");
        }
    }
    logmessage("KITCHEN: ALL THREADS FINISHED");
    if(isstopping())
    {
        logmessage("KITCHEN: SERVICE WAS INTERRUPTED BY A SIGNAL");
        exitcode=1;
    }

    lockmutex(&stats->mutex);
    served=stats->served;
    unlockmutex(&stats->mutex);

    sigemptyset(&alarmset);
    sigaddset(&alarmset,SIGALRM);
    pthread_sigmask(SIG_UNBLOCK,&alarmset,NULL);
    if(sendendmessage(served)==0)
    {
        if(waitpanelanswer()<0)
        {
            exitcode=1;
        }
    }
    else
    {
        exitcode=1;
    }

    if(signalthreadcreated)
    {
        pthread_kill(signalhandlerthread,SIGUSR1);
        result=pthread_join(signalhandlerthread,NULL);
        if(result!=0)
        {
            errno=result;
            perror("pthread_join(signal thread)");
        }
    }

    clock_gettime(CLOCK_MONOTONIC,&endtime);
    printsummary(endtime);
    freeall(file);
    printf("ALL RESOURCES RELEASED. KITCHEN CLOSED.\n");
    return exitcode;
}
