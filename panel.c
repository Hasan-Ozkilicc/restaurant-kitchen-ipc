#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include "common.h"

volatile sig_atomic_t stoppanel=0;

void stophandler(int signalnumber)
{
    (void)signalnumber;
    stoppanel=1;
}

int main(void)
{
    int msgid;
    int status;
    int shown=0;
    int finished=0;
    ssize_t size;
    char hour[TIME_SIZE];
    DishMessage message;
    DishMessage answer;
    struct sigaction action;

    setvbuf(stdout,NULL,_IOLBF,0);

    memset(&action,0,sizeof(action));
    action.sa_handler=stophandler;
    sigemptyset(&action.sa_mask);
    action.sa_flags=0;
    status=sigaction(SIGINT,&action,NULL);
    exit_on_error(status,"sigaction(SIGINT)");
    status=sigaction(SIGTERM,&action,NULL);
    exit_on_error(status,"sigaction(SIGTERM)");

    msgid=msgget(MSG_KEY,IPC_CREAT|0600);
    exit_on_error(msgid,"msgget");

    printf("========================= COUNTER PANEL =========================\n");
    printf("Message queue: key 0x%X id %d | PID %d\n",MSG_KEY,msgid,getpid());
    printf("Waiting for dishes from the kitchen...\n");
    printf("=================================================================\n");

    while(!stoppanel)
    {
        size=msgrcv(msgid,&message,sizeof(message)-sizeof(long),-MSG_END,0);
        if(size<0)
        {
            if(errno==EINTR)
            {
                continue;
            }
            if(errno==EIDRM || errno==EINVAL)
            {
                printf("PANEL: THE MESSAGE QUEUE WAS REMOVED, CLOSING THE PANEL\n");
                break;
            }
            perror("msgrcv");
            exit(1);
        }
        gettimestamp(hour,sizeof(hour));
        if(message.mtype==MSG_DISH)
        {
            shown++;
            printf("[%s] DISH READY -> ORDER #%-4d | %-20s | COOK %-2d | STOVE %-2d | %5d ms | FINISHED AT %s\n",hour,message.ordernumber,message.dish,message.cook,message.stove,message.preparationms,message.finishtime);
        }
        else if(message.mtype==MSG_END)
        {
            printf("[%s] END OF SERVICE RECEIVED (KITCHEN SERVED %d DISHES)\n",hour,message.total);
            if(message.total!=shown)
            {
                printf("PANEL: WARNING, %d DISHES SHOWN BUT KITCHEN REPORTED %d\n",shown,message.total);
            }
            memset(&answer,0,sizeof(answer));
            answer.mtype=MSG_ACK;
            answer.total=shown;
            strcpy(answer.dish,"PANEL_ACK");
            gettimestamp(answer.finishtime,sizeof(answer.finishtime));
            do
            {
                status=msgsnd(msgid,&answer,sizeof(answer)-sizeof(long),0);
            }while(status<0 && errno==EINTR);
            if(status<0)
            {
                perror("msgsnd (answer to kitchen)");
            }
            finished=1;
            break;
        }
    }

    if(stoppanel && !finished)
    {
        printf("PANEL: INTERRUPTED BY THE USER\n");
    }
    printf("=================================================================\n");
    printf("TOTAL DISHES SHOWN ON THE PANEL: %d\n",shown);
    printf("=================================================================\n");
    if(finished)
    {
        return 0;
    }
    return 1;
}
