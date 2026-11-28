#include <pthread.h>
#include <stdio.h>
#include <string.h>

// 新线程从这里开始执行。pthread 规定入口接收一个通用指针，返回一个通用指针。
static void *change_value(void *arg)
{
    int *p = arg;  // main 传来的是 &value，所以用 int 指针接住同一个地址
    *p = 20;       // 给这个地址里的整数赋值，改的就是 main 的 value
    return NULL;   // 这个线程到此结束；本例已把结果写进 value，无需再返回结果指针
}

int main(void)
{
    int value = 10;
    pthread_t worker;  // 留位置存线程标识，稍后靠它找到要等的线程
    printf("启动前 value = %d\n", value);

    int err = pthread_create(&worker, NULL, change_value, &value);
    if (err != 0) {
        fprintf(stderr, "pthread_create: %s\n", strerror(err));
        return 1;
    }

    // 此时工作线程可能还没执行，也可能已经写完。main 先不碰 value。
    err = pthread_join(worker, NULL);
    if (err != 0) {
        fprintf(stderr, "pthread_join: %s\n", strerror(err));
        return 1;
    }
    printf("等待后 value = %d\n", value);
    return 0;
}
