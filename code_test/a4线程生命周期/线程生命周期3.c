#include <pthread.h>
#include <stdio.h>
#include <string.h>

// 每个工作线程单独使用一份 Task。limit 是输入，done 是线程写回的结果。
typedef struct {
    int limit;
    int done;
} Task;

static void *collect(void *arg)
{
    Task *task = arg;  // arg 指向 main 的采集任务单
    for (int i = 0; i < task->limit; ++i) {
        printf("采集模拟样本 %d\n", i + 1);
        task->done += 1;  // -> 表示通过指针访问结构体成员
    }
    return NULL;
}

static void *consume(void *arg)
{
    Task *task = arg;  // 这次指向消费任务单，和采集线程写的是不同对象
    const int prepared[] = {10, 20, 30};
    for (int i = 0; i < task->limit; ++i) {
        printf("消费预置样本 %d\n", prepared[i]);
        task->done += 1;
    }
    return NULL;
}

// 调用方只把成功创建的线程交给这里。返回 0 表示已经成功等到结束。
static int wait_worker(pthread_t worker)
{
    int err = pthread_join(worker, NULL);
    if (err != 0)
        fprintf(stderr, "pthread_join: %s\n", strerror(err));
    return err;
}

int main(void)
{
    Task sampling = {.limit = 3, .done = 0};
    Task writing = {.limit = 3, .done = 0};  // 此例预置了三个值，消费上限为 3
    pthread_t producer, consumer;

    int err = pthread_create(&producer, NULL, collect, &sampling);
    if (err != 0) {
        fprintf(stderr, "创建采集线程失败: %s\n", strerror(err));
        return 1;  // 此时没有已启动的工作线程
    }

    err = pthread_create(&consumer, NULL, consume, &writing);
    if (err != 0) {
        fprintf(stderr, "创建消费线程失败: %s\n", strerror(err));
        wait_worker(producer);  // 第二个没启动；只等已经启动的第一个
        return 1;
    }

    int first = wait_worker(producer);
    int second = wait_worker(consumer);  // 两次分开调用，始终尝试等待两者
    if (first != 0 || second != 0)
        return 1;  // 等待失败，不能拿完成数当作已确认的结果

    printf("主线程汇总：采集 %d 条，消费 %d 条\n", sampling.done, writing.done);
    return 0;
}
